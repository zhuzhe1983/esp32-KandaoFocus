// Focus XU wire format is independently measured; video uses Espressif UVC 2.6.1.
#include "app.h"
#include "kandao_protocol.h"
#include "kandao_connection.h"
#include "camera_parameters.h"
#include "camera_preferences.h"
#include "rtp.h"
#include "h264_ring.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "usb/usb_host.h"
#include "usb/uvc_host.h"
#include "usb_host_port.h"

static const char *TAG="camera";
static SemaphoreHandle_t state_lock,frame_lock,command_lock,ring_lock;
static focus_h264_ring_t *h264_ring;
static camera_info_t info;
static uint8_t *latest;
static int64_t frame_time;
static unsigned frame_epoch;
static unsigned frame_generation;
static float frame_fps;
static uint8_t h264_sps[512],h264_pps[512];
static size_t h264_sps_length,h264_pps_length;
static unsigned h264_parameter_epoch,h264_parameter_generation;
static bool h264_annex_b;
static char h264_prefix[33];
static bool ai_known,ai_enabled;
static esp_err_t last_error=ESP_OK;
static atomic_bool ready,stream_lost;
static atomic_uint epoch;
static atomic_uint stream_generation,stream_epoch,capture_sequence;
static atomic_bool stream_overflow;
static unsigned frame_overflows,frame_underflows;
static usb_host_client_handle_t client;
static usb_device_handle_t device;
static usb_transfer_t *transfer;
static bool complete=true,gone,fault;
static uint8_t vc;
static kf_connection_t connection;
static QueueHandle_t stream_events;
typedef struct {uint8_t addr;size_t count;} stream_event_t;
typedef struct {float pan,tilt;int64_t deadline;unsigned generation;uint32_t serial;} desired_t;
static desired_t desired;
static bool stop_pending,track_pending,track_value;
static uint32_t command_serial;
static camera_parameter_t parameters[PARAM_COUNT];
static unsigned probe_index=PARAM_COUNT,probe_phase;
#if CONFIG_KANDAO_PROBE_PARAMETERS
static bool parameter_probe_enabled=true;
#else
static bool parameter_probe_enabled=false;
#endif
static camera_parameter_t probing;
static atomic_bool parameter_pending,video_pending,video_allowed,video_initializing;
static struct {unsigned epoch,index,serial;int64_t value;} parameter_request;
static unsigned parameter_serial,parameter_complete_serial,parameter_complete_epoch;
static esp_err_t parameter_complete_error;
static unsigned video_complete_serial,video_complete_epoch;
static esp_err_t video_complete_error;
static atomic_bool maintenance,maintenance_control_done,maintenance_video_done,control_running,video_running,maintenance_restore_pending,maintenance_resume_requested;
static bool maintenance_restore_tracking;
static atomic_int maintenance_error;
static unsigned maintenance_epoch;
static int maintenance_mode=-1;
static unsigned parameter_revision,video_revision;
static esp_err_t parameter_error=ESP_OK,video_error=ESP_OK;
enum {MAX_VIDEO_MODES=128};
typedef struct {unsigned width,height;float fps;enum uvc_host_stream_format format;} video_mode_t;
static video_mode_t video_modes[MAX_VIDEO_MODES];
static unsigned video_count,video_request_epoch,video_request_serial;
static bool video_request_persist;
static int video_selected=-1,video_requested=-1;
static atomic_uint focus_address;
static atomic_bool usb_installed,usb_resetting,usb_recovery_busy,usb_control_drained,usb_video_drained;
static const char *usb_recovery_state="idle";
static esp_err_t usb_recovery_error;
static unsigned usb_recovery_count;
static void recovery_control_step(void);
static void recovery_video_step(uvc_host_stream_hdl_t *stream);
/* Preserve the failed USB setup packet after invalidate() clears capabilities.
 * Observability only: a timeout never releases/reuses an in-flight transfer. */
static struct {
    bool detected,in_flight;
    unsigned address,unit,selector,request,length,timeouts;
    const char *operation,*parameter,*video_attempt;
    esp_err_t result;
} usb_diagnostic={.operation="idle",.parameter="",.video_attempt="none"};
static void diagnostic_result(esp_err_t result) {
    xSemaphoreTake(state_lock,portMAX_DELAY);usb_diagnostic.result=result;
    usb_diagnostic.in_flight=!complete;
    if(result==ESP_ERR_TIMEOUT)++usb_diagnostic.timeouts;
    xSemaphoreGive(state_lock);
}

static void set_error(esp_err_t err) {xSemaphoreTake(state_lock,portMAX_DELAY);last_error=err;xSemaphoreGive(state_lock);}
camera_info_t camera_info(void) {
    camera_info_t copy={0};if(!state_lock)return copy;
    xSemaphoreTake(state_lock,portMAX_DELAY);copy=info;
    if(copy.streaming&&(!copy.connected||atomic_load(&stream_lost)||frame_epoch!=atomic_load(&epoch)||frame_generation!=atomic_load(&stream_generation)||esp_timer_get_time()-frame_time>=2000000))copy.streaming=false;
    xSemaphoreGive(state_lock);return copy;
}
cJSON *camera_status_json(void) {
    camera_info_t i=camera_info();cJSON *o=cJSON_CreateObject();
    cJSON_AddBoolToObject(o,"connected",i.connected);cJSON_AddBoolToObject(o,"streaming",i.streaming);
    cJSON_AddBoolToObject(o,"control_ready",atomic_load(&ready)&&!atomic_load(&maintenance)&&!atomic_load(&maintenance_restore_pending)&&!atomic_load(&usb_recovery_busy)&&!atomic_load(&usb_resetting));
    cJSON_AddBoolToObject(o,"maintenance",atomic_load(&maintenance));
    cJSON_AddStringToObject(o,"usb_host_port",kandao_usb_host_port());
    cJSON_AddBoolToObject(o,"settings_pending",atomic_load(&parameter_pending)||atomic_load(&video_pending)||atomic_load(&video_initializing));
    cJSON_AddBoolToObject(o,"parameter_probe_enabled",parameter_probe_enabled);
    cJSON_AddStringToObject(o,"codec",i.codec==CAM_JPEG?"MJPEG":i.codec==CAM_H264?"H264":"none");
    cJSON_AddNumberToObject(o,"width",i.width);cJSON_AddNumberToObject(o,"height",i.height);
    cJSON_AddNumberToObject(o,"fps",i.fps);cJSON_AddNumberToObject(o,"sequence",i.sequence);
    xSemaphoreTake(state_lock,portMAX_DELAY);
    if(ai_known)cJSON_AddBoolToObject(o,"tracking",ai_enabled);else cJSON_AddNullToObject(o,"tracking");
    cJSON_AddStringToObject(o,"last_error",esp_err_to_name(last_error));
    cJSON_AddBoolToObject(o,"h264_annex_b",h264_annex_b);cJSON_AddStringToObject(o,"h264_prefix",h264_prefix);
    bool params_current=h264_parameter_epoch==atomic_load(&epoch)&&h264_parameter_generation==atomic_load(&stream_generation);
    cJSON_AddNumberToObject(o,"h264_sps_bytes",params_current?h264_sps_length:0);cJSON_AddNumberToObject(o,"h264_pps_bytes",params_current?h264_pps_length:0);xSemaphoreGive(state_lock);
    cJSON *usb=cJSON_CreateObject();
    xSemaphoreTake(state_lock,portMAX_DELAY);
    cJSON_AddBoolToObject(usb,"detected",usb_diagnostic.detected);
    cJSON_AddBoolToObject(usb,"in_flight",usb_diagnostic.in_flight);
    cJSON_AddNumberToObject(usb,"address",usb_diagnostic.address);
    cJSON_AddNumberToObject(usb,"unit",usb_diagnostic.unit);
    cJSON_AddNumberToObject(usb,"selector",usb_diagnostic.selector);
    cJSON_AddNumberToObject(usb,"request",usb_diagnostic.request);
    cJSON_AddNumberToObject(usb,"length",usb_diagnostic.length);
    cJSON_AddNumberToObject(usb,"timeouts",usb_diagnostic.timeouts);
    cJSON_AddStringToObject(usb,"operation",usb_diagnostic.operation);
    cJSON_AddStringToObject(usb,"parameter",usb_diagnostic.parameter);
    cJSON_AddStringToObject(usb,"result",esp_err_to_name(usb_diagnostic.result));
    cJSON_AddStringToObject(usb,"last_video_attempt",usb_diagnostic.video_attempt);
    cJSON_AddBoolToObject(usb,"recovering",atomic_load(&usb_recovery_busy));
    cJSON_AddBoolToObject(usb,"isolated",atomic_load(&usb_resetting));
    cJSON_AddStringToObject(usb,"recovery_state",usb_recovery_state);
    cJSON_AddStringToObject(usb,"recovery_error",esp_err_to_name(usb_recovery_error));
    cJSON_AddNumberToObject(usb,"recoveries",usb_recovery_count);
    cJSON_AddBoolToObject(usb,"vbus_power_switch",CONFIG_KANDAO_VBUS_GPIO>=0);
    xSemaphoreGive(state_lock);cJSON_AddItemToObject(o,"usb",usb);
    cJSON_AddBoolToObject(o,"position_feedback",false);return o;
}
esp_err_t camera_move(float pan,float tilt,unsigned ms) {
    if(!isfinite(pan)||!isfinite(tilt)||fabsf(pan)>1||fabsf(tilt)>1||ms<1||ms>1000)return ESP_ERR_INVALID_ARG;
    if(pan==0&&tilt==0)return camera_stop();
    unsigned ticket=atomic_load(&epoch);
    if(!atomic_load(&ready)||atomic_load(&usb_resetting)||atomic_load(&usb_recovery_busy)||(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)))return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(state_lock,portMAX_DELAY);bool manual=ai_known&&!ai_enabled;xSemaphoreGive(state_lock);
    if(!manual)return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(!atomic_load(&ready)||atomic_load(&usb_resetting)||atomic_load(&usb_recovery_busy)||atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)||ticket!=atomic_load(&epoch)||track_pending){xSemaphoreGive(command_lock);return ESP_ERR_INVALID_STATE;}
    if(atomic_load(&parameter_pending)||atomic_load(&video_pending)||atomic_load(&video_initializing)){xSemaphoreGive(command_lock);return ESP_ERR_TIMEOUT;}
    desired=(desired_t){pan,tilt,esp_timer_get_time()+(int64_t)ms*1000,ticket,++command_serial};
    xSemaphoreGive(command_lock);return ESP_OK;
}
esp_err_t camera_stop(void) {
    if(!command_lock)return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(command_lock,portMAX_DELAY);desired=(desired_t){0};stop_pending=true;++command_serial;xSemaphoreGive(command_lock);
    return atomic_load(&ready)?ESP_OK:ESP_ERR_INVALID_STATE;
}
esp_err_t camera_tracking(bool enabled) {
    unsigned ticket=atomic_load(&epoch);
    if(!atomic_load(&ready)||atomic_load(&usb_resetting)||atomic_load(&usb_recovery_busy)||(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)))return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(!atomic_load(&ready)||atomic_load(&usb_resetting)||atomic_load(&usb_recovery_busy)||atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)||ticket!=atomic_load(&epoch)){xSemaphoreGive(command_lock);return ESP_ERR_INVALID_STATE;}
    if(atomic_load(&parameter_pending)||atomic_load(&video_pending)||atomic_load(&video_initializing)){xSemaphoreGive(command_lock);return ESP_ERR_TIMEOUT;}
    desired=(desired_t){0};stop_pending=true;track_pending=true;track_value=enabled;++command_serial;xSemaphoreGive(command_lock);return ESP_OK;
}
/* Called under state_lock. Unknown automatic state cannot authorize a manual SET. */
static const char *parameter_blocked_by(unsigned i) {
    unsigned dependency=PARAM_COUNT;
    if(i==PARAM_FOCUS)dependency=PARAM_AUTOFOCUS;
    if(i==PARAM_WHITE_BALANCE)dependency=PARAM_WHITE_BALANCE_AUTO;
    if(i==PARAM_EXPOSURE)dependency=PARAM_EXPOSURE_MODE;
    if(dependency==PARAM_COUNT||!parameters[dependency].unit)return NULL;
    camera_parameter_t *auto_control=&parameters[dependency];
    bool manual=auto_control->ready&&(dependency==PARAM_EXPOSURE_MODE?(auto_control->value==1||auto_control->value==4):auto_control->value==0);
    return manual?NULL:camera_parameter_specs[dependency].id;
}
static const char *choice_label(unsigned index,unsigned value) {
    if(index==PARAM_EXPOSURE_MODE) {
        switch(value){case 1:return "手动";case 2:return "自动";case 4:return "快门优先";case 8:return "光圈优先";default:return "未知";}
    }
    if(index==PARAM_POWER_LINE){static const char *labels[]={"关闭","50Hz","60Hz","自动"};return value<4?labels[value]:"未知";}
    return value?"开":"关";
}
cJSON *camera_options_json(void) {
    if(!state_lock)return NULL;
    cJSON *o=cJSON_CreateObject(),*v=cJSON_CreateObject(),*m=cJSON_CreateArray(),*p=cJSON_CreateArray();
    if(!o||!v||!m||!p){cJSON_Delete(o);cJSON_Delete(v);cJSON_Delete(m);cJSON_Delete(p);return NULL;}
    cJSON_AddBoolToObject(o,"ok",true);cJSON_AddBoolToObject(o,"usb_recovering",atomic_load(&usb_recovery_busy)||atomic_load(&usb_resetting));cJSON_AddBoolToObject(o,"probe_enabled",parameter_probe_enabled);cJSON_AddNumberToObject(o,"epoch",atomic_load(&epoch));
    cJSON_AddItemToObject(o,"video",v);cJSON_AddItemToObject(v,"modes",m);cJSON_AddItemToObject(o,"controls",p);
    xSemaphoreTake(state_lock,portMAX_DELAY);
    for(unsigned i=0;i<video_count;i++) {
        cJSON *row=cJSON_CreateObject();if(!row){xSemaphoreGive(state_lock);cJSON_Delete(o);return NULL;}cJSON_AddNumberToObject(row,"id",i);
        cJSON_AddNumberToObject(row,"width",video_modes[i].width);cJSON_AddNumberToObject(row,"height",video_modes[i].height);
        cJSON_AddNumberToObject(row,"fps",video_modes[i].fps);cJSON_AddStringToObject(row,"codec",video_modes[i].format==UVC_VS_FORMAT_H264?"H264":"MJPEG");cJSON_AddItemToArray(m,row);
    }
    if(video_selected<0)cJSON_AddNullToObject(v,"selected");else cJSON_AddNumberToObject(v,"selected",video_selected);
    if(video_requested<0)cJSON_AddNullToObject(v,"requested");else cJSON_AddNumberToObject(v,"requested",video_requested);
    cJSON_AddNumberToObject(v,"revision",video_revision);cJSON_AddStringToObject(v,"error",esp_err_to_name(video_error));
    cJSON_AddNumberToObject(v,"buffer_bytes",CONFIG_KANDAO_MAX_FRAME);
    cJSON_AddNumberToObject(v,"frame_overflows",frame_overflows);
    cJSON_AddNumberToObject(v,"frame_underflows",frame_underflows);
    for(unsigned i=0;i<PARAM_COUNT;i++)if(parameters[i].unit) {
        camera_parameter_t *c=&parameters[i];cJSON *row=cJSON_CreateObject();if(!row){xSemaphoreGive(state_lock);cJSON_Delete(o);return NULL;}
        cJSON_AddStringToObject(row,"id",camera_parameter_specs[i].id);cJSON_AddStringToObject(row,"label",camera_parameter_specs[i].label);
        cJSON_AddBoolToObject(row,"ready",c->ready);cJSON_AddNumberToObject(row,"value",c->value);
        const char *blocked=parameter_blocked_by(i);cJSON_AddBoolToObject(row,"writable",c->ready&&!blocked&&!atomic_load(&maintenance)&&!atomic_load(&maintenance_restore_pending));
        if(blocked)cJSON_AddStringToObject(row,"blocked_by",blocked);
        const camera_parameter_spec_t *spec=&camera_parameter_specs[i];
        cJSON_AddStringToObject(row,"kind",spec->kind==PARAM_RANGE?"range":spec->kind==PARAM_BOOL?"bool":"enum");
        if(spec->unit)cJSON_AddStringToObject(row,"unit",spec->unit);
        if(spec->kind!=PARAM_RANGE) {
            cJSON *choices=cJSON_CreateArray();if(!choices){xSemaphoreGive(state_lock);cJSON_Delete(row);cJSON_Delete(o);return NULL;}
            for(unsigned choice=0;choice<32;choice++)if(c->choices&(1U<<choice)) {
                cJSON *item=cJSON_CreateObject();if(!item){xSemaphoreGive(state_lock);cJSON_Delete(choices);cJSON_Delete(row);cJSON_Delete(o);return NULL;}
                cJSON_AddNumberToObject(item,"value",choice);cJSON_AddStringToObject(item,"label",choice_label(i,choice));cJSON_AddItemToArray(choices,item);
            }
            cJSON_AddItemToObject(row,"choices",choices);
        }
        cJSON_AddNumberToObject(row,"min",c->min);cJSON_AddNumberToObject(row,"max",c->max);cJSON_AddNumberToObject(row,"step",c->step);
        if(c->has_default)cJSON_AddNumberToObject(row,"default",c->def);else cJSON_AddNullToObject(row,"default");cJSON_AddItemToArray(p,row);
    }
    cJSON_AddNumberToObject(o,"control_revision",parameter_revision);cJSON_AddStringToObject(o,"control_error",esp_err_to_name(parameter_error));
    xSemaphoreGive(state_lock);
    cJSON_AddBoolToObject(v,"pending",atomic_load(&video_pending)||atomic_load(&video_initializing));cJSON_AddBoolToObject(o,"control_pending",atomic_load(&parameter_pending));return o;
}
static esp_err_t submit_parameter(unsigned expected,const char *id,int64_t value,unsigned *serial) {
    if(!id||!state_lock)return ESP_ERR_INVALID_ARG;
    unsigned index=PARAM_COUNT;for(unsigned i=0;i<PARAM_COUNT;i++)if(!strcmp(id,camera_parameter_specs[i].id)){index=i;break;}
    if(index==PARAM_COUNT)return ESP_ERR_NOT_SUPPORTED;
    xSemaphoreTake(state_lock,portMAX_DELAY);camera_parameter_t p=parameters[index];bool blocked=parameter_blocked_by(index)!=NULL;xSemaphoreGive(state_lock);
    if(!p.ready)return ESP_ERR_NOT_SUPPORTED;
    if(blocked)return ESP_ERR_INVALID_STATE;
    if(!camera_parameter_valid(&p,value))return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(!atomic_load(&ready)||atomic_load(&usb_resetting)||atomic_load(&usb_recovery_busy)||atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)||expected!=atomic_load(&epoch)){xSemaphoreGive(command_lock);return ESP_ERR_INVALID_STATE;}
    if(atomic_load(&parameter_pending)||atomic_load(&video_pending)||atomic_load(&video_initializing)||track_pending){xSemaphoreGive(command_lock);return ESP_ERR_TIMEOUT;}
    xSemaphoreTake(state_lock,portMAX_DELAY);blocked=parameter_blocked_by(index)!=NULL;bool valid=camera_parameter_valid(&parameters[index],value);xSemaphoreGive(state_lock);
    if(blocked||!valid){xSemaphoreGive(command_lock);return ESP_ERR_INVALID_STATE;}
    parameter_request.epoch=expected;parameter_request.index=index;parameter_request.value=value;parameter_request.serial=++parameter_serial;
    if(serial)*serial=parameter_request.serial;
    desired=(desired_t){0};stop_pending=true;++command_serial;atomic_store(&parameter_pending,true);
    xSemaphoreGive(command_lock);return ESP_OK;
}
static esp_err_t submit_video(unsigned expected,unsigned mode,bool persist,unsigned *serial) {
    if(!state_lock)return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(state_lock,portMAX_DELAY);bool valid=mode<video_count;xSemaphoreGive(state_lock);
    if(!valid)return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(!atomic_load(&ready)||atomic_load(&usb_resetting)||atomic_load(&usb_recovery_busy)||atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)||expected!=atomic_load(&epoch)){xSemaphoreGive(command_lock);return ESP_ERR_INVALID_STATE;}
    if(atomic_load(&video_pending)||atomic_load(&parameter_pending)||atomic_load(&video_initializing)||track_pending){xSemaphoreGive(command_lock);return ESP_ERR_TIMEOUT;}
    xSemaphoreTake(state_lock,portMAX_DELAY);video_requested=(int)mode;video_request_epoch=expected;video_request_persist=persist;++video_request_serial;if(serial)*serial=video_request_serial;video_error=ESP_OK;xSemaphoreGive(state_lock);
    desired=(desired_t){0};stop_pending=true;++command_serial;atomic_store(&video_allowed,false);atomic_store(&video_pending,true);
    xSemaphoreGive(command_lock);return ESP_OK;
}
esp_err_t camera_set_parameter(unsigned expected,const char *id,int64_t value) {return submit_parameter(expected,id,value,NULL);}
esp_err_t camera_select_video(unsigned expected,unsigned mode) {return submit_video(expected,mode,false,NULL);}
static esp_err_t wait_setting(unsigned expected,unsigned serial,bool video,unsigned timeout_ms) {
    int64_t until=esp_timer_get_time()+(int64_t)timeout_ms*1000;
    do {
        xSemaphoreTake(state_lock,portMAX_DELAY);
        unsigned completed=video?video_complete_serial:parameter_complete_serial;
        unsigned completed_epoch=video?video_complete_epoch:parameter_complete_epoch;
        esp_err_t error=video?video_complete_error:parameter_complete_error;
        xSemaphoreGive(state_lock);
        if(expected!=atomic_load(&epoch)||(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)))return ESP_ERR_INVALID_STATE;
        if(completed==serial&&completed_epoch==expected)return error;
        /* A later completion cannot serve as confirmation for this request. */
        xSemaphoreTake(command_lock,portMAX_DELAY);
        unsigned submitted=video?video_request_serial:parameter_serial;
        xSemaphoreGive(command_lock);
        if(submitted!=serial)return ESP_ERR_INVALID_STATE;
        if(esp_timer_get_time()>=until)break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }while(true);
    return ESP_ERR_TIMEOUT;
}
esp_err_t camera_apply_parameter_confirmed(unsigned expected,const char *id,int64_t value,unsigned timeout_ms) {
    unsigned serial=0;esp_err_t e=submit_parameter(expected,id,value,&serial);
    return e==ESP_OK?wait_setting(expected,serial,false,timeout_ms):e;
}
esp_err_t camera_select_video_confirmed(unsigned expected,unsigned mode,unsigned timeout_ms) {
    unsigned serial=0;esp_err_t e=submit_video(expected,mode,true,&serial);
    return e==ESP_OK?wait_setting(expected,serial,true,timeout_ms):e;
}
esp_err_t camera_copy_frame(uint32_t after,uint8_t **data,size_t *len,camera_info_t *meta,unsigned wait_ms) {
    if(!data||!len||!meta||!frame_lock)return ESP_ERR_INVALID_ARG;
    *data=NULL;*len=0;int64_t until=esp_timer_get_time()+(int64_t)wait_ms*1000;
    do {
        xSemaphoreTake(frame_lock,portMAX_DELAY);
        unsigned ticket=atomic_load(&epoch),stream_ticket=atomic_load(&stream_generation);
        camera_info_t i=camera_info();
        if(i.streaming&&i.sequence!=after&&i.length&&esp_timer_get_time()-frame_time<2000000) {
            /* Cache parameters from the USB callback, not a particular viewer.
             * Late-joining HTTP/RTSP viewers otherwise miss startup SPS/PPS.
             * Snapshot them under the same generation fence as the frame. */
            uint8_t parameters[1032];size_t prefix=0;
            xSemaphoreTake(state_lock,portMAX_DELAY);
            if(i.codec==CAM_H264&&h264_sps_length&&h264_pps_length&&h264_parameter_epoch==ticket&&h264_parameter_generation==stream_ticket) {
                memcpy(parameters,"\0\0\0\1",4);memcpy(parameters+4,h264_sps,h264_sps_length);prefix=4+h264_sps_length;
                memcpy(parameters+prefix,"\0\0\0\1",4);memcpy(parameters+prefix+4,h264_pps,h264_pps_length);prefix+=4+h264_pps_length;
            }
            xSemaphoreGive(state_lock);
            uint8_t *p=malloc(i.length+prefix);
            if(p){memcpy(p,parameters,prefix);memcpy(p+prefix,latest,i.length);if(ticket!=atomic_load(&epoch)||stream_ticket!=atomic_load(&stream_generation)){free(p);xSemaphoreGive(frame_lock);return ESP_ERR_INVALID_STATE;}*data=p;*len=i.length+prefix;*meta=i;meta->length=*len;}
            xSemaphoreGive(frame_lock);return p?ESP_OK:ESP_ERR_NO_MEM;
        }
        xSemaphoreGive(frame_lock);
        if(esp_timer_get_time()>=until)break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }while(true);return ESP_ERR_TIMEOUT;
}
/* Ordered stream history is separate from the latest JPEG/RTSP snapshot.
 * Allocate outside the ring lock, then verify the record before copying.
 * A slow reader whose cursor was evicted resumes at the latest retained IDR. */
esp_err_t camera_copy_preview_frame(uint32_t after,uint8_t **data,size_t *len,camera_info_t *meta,uint64_t *capture_us,unsigned wait_ms) {
    if(!data||!len||!meta||!capture_us||!ring_lock)return ESP_ERR_INVALID_ARG;
    *data=NULL;*len=0;
    if(!h264_ring||!h264_ring->bytes)return ESP_ERR_NO_MEM;
    int64_t until=esp_timer_get_time()+(int64_t)wait_ms*1000;
    do {
        camera_info_t live=camera_info();
        if(atomic_load(&maintenance)||!atomic_load(&ready)||!live.streaming||live.codec!=CAM_H264)return ESP_ERR_INVALID_STATE;
        unsigned ticket=atomic_load(&epoch),generation=atomic_load(&stream_generation);
        xSemaphoreTake(ring_lock,portMAX_DELAY);const focus_h264_record_t *found=focus_h264_ring_next(h264_ring,after);
        focus_h264_record_t saved=found?*found:(focus_h264_record_t){0};xSemaphoreGive(ring_lock);
        if(saved.length&&saved.epoch==ticket&&saved.generation==generation) {
            uint8_t *copy=malloc(saved.length+1032);if(!copy)return ESP_ERR_NO_MEM;
            xSemaphoreTake(ring_lock,portMAX_DELAY);found=focus_h264_ring_next(h264_ring,after);
            bool same=found&&found->sequence==saved.sequence&&found->epoch==ticket&&found->generation==generation;
            size_t prefix=0;
            if(same) {
                xSemaphoreTake(state_lock,portMAX_DELAY);
                if(h264_parameter_epoch==ticket&&h264_parameter_generation==generation&&h264_sps_length&&h264_pps_length) {
                    memcpy(copy,"\0\0\0\1",4);memcpy(copy+4,h264_sps,h264_sps_length);prefix=4+h264_sps_length;
                    memcpy(copy+prefix,"\0\0\0\1",4);memcpy(copy+prefix+4,h264_pps,h264_pps_length);prefix+=4+h264_pps_length;
                }
                xSemaphoreGive(state_lock);focus_h264_ring_copy(h264_ring,found,copy+prefix);
            }
            xSemaphoreGive(ring_lock);
            if(same&&ticket==atomic_load(&epoch)&&generation==atomic_load(&stream_generation)&&!atomic_load(&maintenance)) {
                *data=copy;*len=saved.length+prefix;*capture_us=saved.time_us;
                *meta=(camera_info_t){.connected=true,.streaming=true,.codec=CAM_H264,.width=saved.width,.height=saved.height,.fps=saved.fps,.sequence=saved.sequence,.length=*len};return ESP_OK;
            }
            free(copy);
        }
        if(esp_timer_get_time()>=until)break;
        vTaskDelay(pdMS_TO_TICKS(5));
    }while(true);return ESP_ERR_TIMEOUT;
}
static bool frame_cb(const uvc_host_frame_t *f,void *arg) {
    unsigned token=(unsigned)(uintptr_t)arg,ticket=atomic_load(&stream_epoch);
    if(atomic_load(&maintenance)||token!=atomic_load(&stream_generation)||ticket!=atomic_load(&epoch)||atomic_load(&stream_lost)||!f->data_len||f->data_len>CONFIG_KANDAO_MAX_FRAME||!latest)return true;
    bool keyframe=false;
    if(f->vs_format.format==UVC_VS_FORMAT_H264) {
        const uint8_t *sps=NULL,*pps=NULL;size_t sn=0,pn=0;
        rtp_result_t inspected=rtp_h264_inspect(f->data,f->data_len,&sps,&sn,&pps,&pn,&keyframe);
        xSemaphoreTake(state_lock,portMAX_DELAY);
        if(token==atomic_load(&stream_generation)&&ticket==atomic_load(&epoch)) {
            h264_annex_b=inspected==RTP_OK;size_t prefix_len=f->data_len<16?f->data_len:16;
            for(size_t i=0;i<prefix_len;i++)snprintf(h264_prefix+i*2,3,"%02x",((const uint8_t*)f->data)[i]);
        }
        xSemaphoreGive(state_lock);
        if(inspected==RTP_OK) {
            xSemaphoreTake(state_lock,portMAX_DELAY);
            if(token==atomic_load(&stream_generation)&&ticket==atomic_load(&epoch)&&!atomic_load(&maintenance)) {
                if(h264_parameter_epoch!=ticket||h264_parameter_generation!=token){h264_sps_length=h264_pps_length=0;h264_parameter_epoch=ticket;h264_parameter_generation=token;}
                if(sn>sizeof(h264_sps)||pn>sizeof(h264_pps)){h264_sps_length=h264_pps_length=0;}
                else {
                    if(sps){if(h264_sps_length!=sn||memcmp(h264_sps,sps,sn))h264_pps_length=0;memcpy(h264_sps,sps,sn);h264_sps_length=sn;}
                    if(pps){memcpy(h264_pps,pps,pn);h264_pps_length=pn;}
                }
            }
            xSemaphoreGive(state_lock);
        }
    }
    uint32_t sequence=atomic_fetch_add(&capture_sequence,1)+1;if(!sequence)sequence=atomic_fetch_add(&capture_sequence,1)+1;
    if(f->vs_format.format==UVC_VS_FORMAT_H264&&ring_lock&&h264_ring&&h264_ring->bytes) {
        focus_h264_record_t record={.length=f->data_len,.sequence=sequence,.epoch=ticket,.generation=token,.width=f->vs_format.h_res,.height=f->vs_format.v_res,.fps=(unsigned)(f->vs_format.fps+.5f),.time_us=(uint64_t)esp_timer_get_time(),.key=keyframe};
        xSemaphoreTake(ring_lock,portMAX_DELAY);
        if(token==atomic_load(&stream_generation)&&ticket==atomic_load(&epoch)&&!atomic_load(&maintenance))focus_h264_ring_push(h264_ring,f->data,record);
        xSemaphoreGive(ring_lock);
    }
    if(xSemaphoreTake(frame_lock,0)!=pdTRUE)return true;
    xSemaphoreTake(state_lock,portMAX_DELAY);
    if(atomic_load(&maintenance)||token!=atomic_load(&stream_generation)||ticket!=atomic_load(&epoch)||atomic_load(&stream_lost)||!info.connected){xSemaphoreGive(state_lock);xSemaphoreGive(frame_lock);return true;}
    memcpy(latest,f->data,f->data_len);
    if(atomic_load(&maintenance)||token!=atomic_load(&stream_generation)||ticket!=atomic_load(&epoch)||atomic_load(&stream_lost)){xSemaphoreGive(state_lock);xSemaphoreGive(frame_lock);return true;}
    frame_time=esp_timer_get_time();frame_epoch=ticket;frame_generation=token;frame_fps=f->vs_format.fps;
    info.streaming=true;info.length=f->data_len;info.width=f->vs_format.h_res;info.height=f->vs_format.v_res;
    info.fps=(unsigned)(f->vs_format.fps+.5f);info.codec=f->vs_format.format==UVC_VS_FORMAT_H264?CAM_H264:CAM_JPEG;
    info.sequence=sequence;
    xSemaphoreGive(state_lock);xSemaphoreGive(frame_lock);return true;
}
static void stream_cb(const uvc_host_stream_event_data_t *e,void *arg) {
    if((unsigned)(uintptr_t)arg!=atomic_load(&stream_generation)||atomic_load(&stream_epoch)!=atomic_load(&epoch))return;
    if(e->type==UVC_HOST_FRAME_BUFFER_OVERFLOW||e->type==UVC_HOST_FRAME_BUFFER_UNDERFLOW) {
        xSemaphoreTake(state_lock,portMAX_DELAY);
        if((unsigned)(uintptr_t)arg==atomic_load(&stream_generation)&&atomic_load(&stream_epoch)==atomic_load(&epoch)) {
            atomic_fetch_add(&capture_sequence,1);
            if(e->type==UVC_HOST_FRAME_BUFFER_OVERFLOW){++frame_overflows;atomic_store(&stream_overflow,true);}
            else ++frame_underflows;
        }
        xSemaphoreGive(state_lock);return;
    }
    if(e->type==UVC_HOST_DEVICE_DISCONNECTED||e->type==UVC_HOST_TRANSFER_ERROR) {
        xSemaphoreTake(state_lock,portMAX_DELAY);
        if((unsigned)(uintptr_t)arg!=atomic_load(&stream_generation)||atomic_load(&stream_epoch)!=atomic_load(&epoch)){xSemaphoreGive(state_lock);return;}
        atomic_store(&stream_lost,true);info.streaming=false;
        if(e->type==UVC_HOST_DEVICE_DISCONNECTED) {
            video_count=0;video_selected=-1;video_requested=-1;
        }
        xSemaphoreGive(state_lock);
    }
}
static void uvc_cb(const uvc_host_driver_event_data_t *e,void *arg) {
    (void)arg;if(e->type==UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED&&e->device_connected.uvc_stream_index==0) {
        stream_event_t v={e->device_connected.dev_addr,e->device_connected.frame_info_num};
        xQueueOverwrite(stream_events,&v);
    }
}
static float choose_fps(const uvc_host_frame_info_t *f) {
    float best=0,lowest=1000;
    if(f->interval_type) {
        size_t n=f->interval_type;if(n>CONFIG_UVC_INTERVAL_ARRAY_SIZE)n=CONFIG_UVC_INTERVAL_ARRAY_SIZE;
        for(size_t i=0;i<n;i++)if(f->interval[i]){float fps=10000000.0f/f->interval[i];if(fps<lowest)lowest=fps;if(fps<=CONFIG_KANDAO_FPS+.01f&&fps>best)best=fps;}
        return best?best:lowest;
    }
    if(!f->interval_min||!f->interval_max)return 10000000.0f/f->default_interval;
    uint32_t interval=10000000/CONFIG_KANDAO_FPS;
    if(interval<f->interval_min)interval=f->interval_min;
    if(interval>f->interval_max)interval=f->interval_max;
    if(f->interval_step)interval=f->interval_min+((interval-f->interval_min)/f->interval_step)*f->interval_step;
    return 10000000.0f/interval;
}
static void mode_add(const uvc_host_frame_info_t *f,uint32_t interval) {
    if(!interval||video_count>=MAX_VIDEO_MODES||!f->h_res||!f->v_res)return;
    if(f->format!=UVC_VS_FORMAT_MJPEG&&f->format!=UVC_VS_FORMAT_H264)return;
    float fps=10000000.0f/interval;
    for(unsigned i=0;i<video_count;i++)if(video_modes[i].width==f->h_res&&video_modes[i].height==f->v_res&&video_modes[i].format==f->format&&fabsf(video_modes[i].fps-fps)<.001f)return;
    video_modes[video_count++]=(video_mode_t){f->h_res,f->v_res,fps,f->format};
}
static int cache_modes(const uvc_host_frame_info_t *list,size_t count,unsigned ticket) {
    xSemaphoreTake(state_lock,portMAX_DELAY);
    if(ticket!=atomic_load(&epoch)||!atomic_load(&ready)){xSemaphoreGive(state_lock);return -1;}
    video_count=0;video_selected=-1;video_requested=-1;
    for(size_t i=0;i<count;i++) {
        const uvc_host_frame_info_t *f=&list[i];
        if(f->interval_type) {
            unsigned n=f->interval_type;if(n>CONFIG_UVC_INTERVAL_ARRAY_SIZE)n=CONFIG_UVC_INTERVAL_ARRAY_SIZE;
            for(unsigned j=0;j<n;j++)mode_add(f,f->interval[j]);
        }else {
            mode_add(f,f->default_interval);mode_add(f,f->interval_min);mode_add(f,f->interval_max);
            float fps=choose_fps(f);if(isfinite(fps)&&fps>0)mode_add(f,(uint32_t)lroundf(10000000.0f/fps));
        }
    }
#ifdef CONFIG_KANDAO_H264
    enum uvc_host_stream_format preferred=UVC_VS_FORMAT_H264;
#else
    enum uvc_host_stream_format preferred=UVC_VS_FORMAT_MJPEG;
#endif
    int best=-1;float diff=1e9f;
    for(unsigned i=0;i<video_count;i++)if(video_modes[i].format==preferred&&video_modes[i].width==CONFIG_KANDAO_WIDTH&&video_modes[i].height==CONFIG_KANDAO_HEIGHT) {
        float d=fabsf(video_modes[i].fps-CONFIG_KANDAO_FPS);if(d<diff){diff=d;best=(int)i;}
    }
    camera_video_preference_t preference;
    if(camera_preferences_load(&preference))for(unsigned i=0;i<video_count;i++) {
        video_mode_t *mode=&video_modes[i];
        unsigned codec=mode->format==UVC_VS_FORMAT_H264?CAM_H264:CAM_JPEG;
        if(codec==preference.codec&&mode->width==preference.width&&mode->height==preference.height&&(uint32_t)lroundf(mode->fps*1000)==preference.fps_milli){best=(int)i;break;}
    }
    video_requested=best;xSemaphoreGive(state_lock);return best;
}
static void clear_frame(void) {
    xSemaphoreTake(frame_lock,portMAX_DELAY);xSemaphoreTake(state_lock,portMAX_DELAY);
    info.streaming=false;info.length=0;info.width=0;info.height=0;info.fps=0;info.codec=CAM_NONE;frame_time=0;frame_fps=0;
    xSemaphoreGive(state_lock);xSemaphoreGive(frame_lock);
}
static esp_err_t close_stream(uvc_host_stream_hdl_t *stream) {
    xSemaphoreTake(state_lock,portMAX_DELAY);atomic_store(&stream_lost,true);atomic_fetch_add(&stream_generation,1);info.streaming=false;xSemaphoreGive(state_lock);
    if(!*stream)return ESP_OK;
    uvc_host_stream_stop(*stream);esp_err_t e=uvc_host_stream_close(*stream);
    if(e==ESP_OK)*stream=NULL;
    return e;
}
static esp_err_t start_mode(uvc_host_stream_hdl_t *stream,uint8_t addr,int id,unsigned ticket) {
    if(ticket!=atomic_load(&epoch)||(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)))return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(state_lock,portMAX_DELAY);
    bool valid=id>=0&&(unsigned)id<video_count;video_mode_t m=valid?video_modes[id]:(video_mode_t){0};
    if(ticket!=atomic_load(&epoch)){xSemaphoreGive(state_lock);return ESP_ERR_INVALID_STATE;}
    if(!valid){xSemaphoreGive(state_lock);return ESP_ERR_NOT_SUPPORTED;}
    unsigned token=atomic_fetch_add(&stream_generation,1)+1;atomic_store(&stream_epoch,ticket);atomic_store(&stream_lost,false);atomic_store(&stream_overflow,false);
    usb_diagnostic.video_attempt=m.format==UVC_VS_FORMAT_H264?"H264":"MJPEG";
    xSemaphoreGive(state_lock);
    uvc_host_stream_config_t cfg={.event_cb=stream_cb,.frame_cb=frame_cb,.user_ctx=(void*)(uintptr_t)token,
        .usb={.dev_addr=addr,.vid=0x3283,.pid=0x1110,.uvc_stream_index=0},
        .vs_format={.h_res=m.width,.v_res=m.height,.fps=m.fps,.format=m.format},
        .advanced={.number_of_frame_buffers=3,.frame_size=CONFIG_KANDAO_MAX_FRAME,.frame_heap_caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT,.number_of_urbs=4,.urb_size=16384}};
    esp_err_t e=uvc_host_stream_open(&cfg,pdMS_TO_TICKS(3000),stream);
    if(e==ESP_OK)e=uvc_host_stream_start(*stream);
    if(e!=ESP_OK){xSemaphoreTake(state_lock,portMAX_DELAY);if(token==atomic_load(&stream_generation))atomic_store(&stream_lost,true);xSemaphoreGive(state_lock);}
    return e;
}
static esp_err_t wait_video_frame(unsigned ticket,int id) {
    xSemaphoreTake(state_lock,portMAX_DELAY);video_mode_t m=video_modes[id];xSemaphoreGive(state_lock);
    /* A compressed 4K frame can take several seconds on the FS USB-C path.
     * Bound the wait, but allow a full frame and an initial resynchronization. */
    int64_t until=esp_timer_get_time()+((m.width>2040||m.height>2040)?10000000:3000000);
    while(esp_timer_get_time()<until) {
        if(ticket!=atomic_load(&epoch)||!atomic_load(&ready)||(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)))return ESP_ERR_INVALID_STATE;
        if(atomic_load(&stream_lost))return ESP_ERR_INVALID_RESPONSE;
        camera_info_t i=camera_info();
        xSemaphoreTake(state_lock,portMAX_DELAY);float actual_fps=frame_fps;xSemaphoreGive(state_lock);
        if(i.streaming&&i.width==m.width&&i.height==m.height&&isfinite(actual_fps)&&fabsf(actual_fps-m.fps)<.01f&&i.codec==(m.format==UVC_VS_FORMAT_H264?CAM_H264:CAM_JPEG))return ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return atomic_load(&stream_overflow)?ESP_ERR_INVALID_SIZE:ESP_ERR_TIMEOUT;
}
/* A timeout may happen while UVC/EP0 is still draining. Keep new commands fenced
 * until both owners acknowledge; only then may failure recovery resume streams. */
static void maintenance_maybe_resume(void) {
    if(!atomic_load(&maintenance_resume_requested)||!atomic_load(&maintenance_control_done)||!atomic_load(&maintenance_video_done))return;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(atomic_load(&maintenance_resume_requested)&&atomic_load(&maintenance_control_done)&&atomic_load(&maintenance_video_done)) {
        atomic_store(&maintenance_restore_pending,atomic_load(&control_running));
        atomic_store(&maintenance_resume_requested,false);atomic_store(&maintenance,false);
    }
    xSemaphoreGive(command_lock);
}
static void maintenance_close_video(uvc_host_stream_hdl_t *stream) {
    esp_err_t e=close_stream(stream);clear_frame();
    if(e!=ESP_OK)atomic_store(&maintenance_error,e);
    atomic_store(&maintenance_video_done,true);maintenance_maybe_resume();
}
/* The video owner retains its pending reservation through persistence. Other
 * setting requests cannot overtake an old NVS write; STOP uses neither lock
 * during Flash. Maintenance cannot acknowledge video quiescence until this
 * owner finishes the save and subsequently closes the stream. */
static void finish_video_request(unsigned ticket,unsigned serial,int selected,esp_err_t result) {
    camera_video_preference_t preference={0};bool persist=false;
    xSemaphoreTake(command_lock,portMAX_DELAY);xSemaphoreTake(state_lock,portMAX_DELAY);
    bool current=ticket==atomic_load(&epoch)&&video_request_epoch==ticket&&video_request_serial==serial&&atomic_load(&video_pending);
    if(current&&result==ESP_OK&&video_request_persist) {
        if(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)||!atomic_load(&ready)||selected<0||(unsigned)selected>=video_count)result=ESP_ERR_INVALID_STATE;
        else {
            video_mode_t mode=video_modes[selected];
            preference=(camera_video_preference_t){.codec=mode.format==UVC_VS_FORMAT_H264?CAM_H264:CAM_JPEG,.width=mode.width,.height=mode.height,.fps_milli=(uint32_t)lroundf(mode.fps*1000)};
            persist=true;
        }
    }
    xSemaphoreGive(state_lock);xSemaphoreGive(command_lock);
    if(!current)return;
    if(persist) {
        /* Re-check after releasing locks; USB detach and maintenance publish
         * their fences independently. A detach during nvs_commit cannot undo
         * the confirmed earlier frame, but this sole owner still serializes
         * all preference writes and never confirms a stale completion. */
        if(ticket!=atomic_load(&epoch)||atomic_load(&maintenance)||!atomic_load(&ready))result=ESP_ERR_INVALID_STATE;
        else result=camera_preferences_save(&preference);
    }
    xSemaphoreTake(command_lock,portMAX_DELAY);xSemaphoreTake(state_lock,portMAX_DELAY);
    if(ticket==atomic_load(&epoch)&&video_request_epoch==ticket&&video_request_serial==serial&&atomic_load(&video_pending)) {
        if(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending))result=ESP_ERR_INVALID_STATE;
        video_selected=selected;video_error=result;video_complete_serial=serial;video_complete_epoch=ticket;video_complete_error=result;++video_revision;
        atomic_store(&video_allowed,false);atomic_store(&video_pending,false);
    }
    xSemaphoreGive(state_lock);xSemaphoreGive(command_lock);
}
static void video_task(void *arg) {
    (void)arg;atomic_store(&video_running,true);uvc_host_stream_hdl_t stream=NULL;uint8_t addr=0;bool attached=false;bool was_maintenance=false;
    while(true) {
        if(atomic_load(&usb_resetting)) {
            recovery_video_step(&stream);attached=false;was_maintenance=false;
            vTaskDelay(pdMS_TO_TICKS(20));continue;
        }
        if(atomic_load(&maintenance)) {
            was_maintenance=true;
            if(!atomic_load(&maintenance_video_done))maintenance_close_video(&stream);
            vTaskDelay(pdMS_TO_TICKS(20));continue;
        }
        if(was_maintenance) {
            if(atomic_load(&maintenance_restore_pending)){vTaskDelay(pdMS_TO_TICKS(10));continue;}
            xSemaphoreTake(command_lock,portMAX_DELAY);
            xSemaphoreTake(state_lock,portMAX_DELAY);unsigned ticket=maintenance_epoch;int target=maintenance_mode;xSemaphoreGive(state_lock);
            bool resume=attached&&ticket==atomic_load(&epoch)&&atomic_load(&ready)&&target>=0&&!atomic_load(&maintenance);
            if(resume)atomic_store(&video_initializing,true);
            xSemaphoreGive(command_lock);
            was_maintenance=false;
            if(resume) {
                esp_err_t e=close_stream(&stream);clear_frame();
                if(e==ESP_OK)e=start_mode(&stream,addr,target,ticket);
                if(e==ESP_OK)e=wait_video_frame(ticket,target);
                if(e!=ESP_OK){close_stream(&stream);clear_frame();}
                xSemaphoreTake(command_lock,portMAX_DELAY);xSemaphoreTake(state_lock,portMAX_DELAY);
                if(ticket==atomic_load(&epoch)&&atomic_load(&video_initializing)) {
                    video_selected=e==ESP_OK?target:-1;video_error=e;++video_revision;atomic_store(&video_initializing,false);
                }
                xSemaphoreGive(state_lock);xSemaphoreGive(command_lock);
            }
        }
        if(atomic_load(&video_pending)&&atomic_load(&video_allowed)) {
            xSemaphoreTake(state_lock,portMAX_DELAY);int target=video_requested,old=video_selected;unsigned ticket=video_request_epoch,serial=video_request_serial;xSemaphoreGive(state_lock);
            esp_err_t e=ticket==atomic_load(&epoch)&&attached?close_stream(&stream):ESP_ERR_INVALID_STATE;
            clear_frame();
            if(e==ESP_OK)e=start_mode(&stream,addr,target,ticket);
            if(e==ESP_OK)e=wait_video_frame(ticket,target);
            int selected=e==ESP_OK?target:-1;
            if(e!=ESP_OK&&ticket==atomic_load(&epoch)&&!atomic_load(&maintenance)) {
                esp_err_t closed=close_stream(&stream);clear_frame();
                if(closed==ESP_OK&&old>=0&&start_mode(&stream,addr,old,ticket)==ESP_OK&&wait_video_frame(ticket,old)==ESP_OK)selected=old;
            }
            if(ticket!=atomic_load(&epoch)){close_stream(&stream);clear_frame();}
            finish_video_request(ticket,serial,selected,e);continue;
        }
        if(stream&&atomic_load(&stream_lost)) {
            esp_err_t e=close_stream(&stream);clear_frame();
            if(e==ESP_OK){stream=NULL;atomic_store(&stream_lost,false);}else{vTaskDelay(pdMS_TO_TICKS(100));continue;}
        }
        stream_event_t ev;
        if(!stream&&xQueueReceive(stream_events,&ev,pdMS_TO_TICKS(100))==pdTRUE) {
            if(ev.count>128||!ev.count)continue;
            int64_t until=esp_timer_get_time()+3000000;
            while(atomic_load(&focus_address)!=ev.addr&&esp_timer_get_time()<until)vTaskDelay(pdMS_TO_TICKS(10));
            if(atomic_load(&focus_address)!=ev.addr)continue;
            unsigned ticket=atomic_load(&epoch);
            xSemaphoreTake(command_lock,portMAX_DELAY);
            if(ticket!=atomic_load(&epoch)||!atomic_load(&ready)||atomic_load(&maintenance)||atomic_load(&parameter_pending)||atomic_load(&video_pending)) {
                xSemaphoreGive(command_lock);vTaskDelay(pdMS_TO_TICKS(20));
                if(ticket==atomic_load(&epoch)&&atomic_load(&focus_address)==ev.addr)xQueueOverwrite(stream_events,&ev);
                continue;
            }
            atomic_store(&video_initializing,true);xSemaphoreGive(command_lock);
            addr=ev.addr;attached=true;
            uvc_host_frame_info_t *list=calloc(ev.count,sizeof(*list));if(!list){atomic_store(&video_initializing,false);continue;}
            size_t count=ev.count;
            esp_err_t e=uvc_host_get_frame_list(ev.addr,0,(uvc_host_frame_info_t (*)[])list,&count);
            if(ticket!=atomic_load(&epoch)||atomic_load(&focus_address)!=ev.addr)e=ESP_ERR_INVALID_STATE;
            int selected=e==ESP_OK?cache_modes(list,count,ticket):-1;
            free(list);
            if(e==ESP_OK)e=start_mode(&stream,addr,selected,ticket);
            if(e==ESP_OK)e=wait_video_frame(ticket,selected);
            if(e!=ESP_OK){close_stream(&stream);clear_frame();}
            xSemaphoreTake(command_lock,portMAX_DELAY);xSemaphoreTake(state_lock,portMAX_DELAY);
            if(ticket==atomic_load(&epoch)&&atomic_load(&focus_address)==ev.addr&&atomic_load(&video_initializing)) {
                video_selected=e==ESP_OK?selected:-1;video_error=e;++video_revision;atomic_store(&video_initializing,false);last_error=e;
            }
            xSemaphoreGive(state_lock);xSemaphoreGive(command_lock);
        }else vTaskDelay(pdMS_TO_TICKS(20));
    }
}
static void invalidate(void) {
    atomic_store(&ready,false);atomic_fetch_add(&epoch,1);
    atomic_store(&focus_address,0);atomic_store(&video_allowed,false);bool parameter_cancelled=atomic_exchange(&parameter_pending,false);
    bool cancelled=atomic_exchange(&video_pending,false);
    probe_index=PARAM_COUNT;
    xSemaphoreTake(command_lock,portMAX_DELAY);desired=(desired_t){0};track_pending=false;stop_pending=false;xSemaphoreGive(command_lock);
    xSemaphoreTake(state_lock,portMAX_DELAY);atomic_store(&stream_lost,true);atomic_fetch_add(&stream_generation,1);
    atomic_store(&video_initializing,false);ai_known=false;info.connected=false;info.streaming=false;video_count=0;video_selected=-1;video_requested=-1;
    for(unsigned i=0;i<PARAM_COUNT;i++)parameters[i]=(camera_parameter_t){0};
    if(parameter_cancelled){parameter_error=ESP_ERR_INVALID_STATE;++parameter_revision;}
    if(cancelled){video_error=ESP_ERR_INVALID_STATE;++video_revision;}
    xSemaphoreGive(state_lock);
}
static void transfer_cb(usb_transfer_t *t){(void)t;complete=true;xSemaphoreTake(state_lock,portMAX_DELAY);usb_diagnostic.in_flight=false;xSemaphoreGive(state_lock);}
static void client_cb(const usb_host_client_event_msg_t *e,void *arg) {
    (void)arg;if(e->event==USB_HOST_CLIENT_EVENT_NEW_DEV)kf_note_device(&connection,e->new_dev.address);
    if(e->event==USB_HOST_CLIENT_EVENT_DEV_GONE&&device==e->dev_gone.dev_hdl){gone=true;xSemaphoreTake(state_lock,portMAX_DELAY);usb_diagnostic.detected=false;xSemaphoreGive(state_lock);invalidate();}
}
static esp_err_t unit_control(uint8_t unit,uint8_t selector,uint8_t request,uint8_t *data,size_t len) {
    if(!device||gone||fault||!complete||len>60)return ESP_ERR_INVALID_STATE;
    memset(transfer->data_buffer,0,transfer->data_buffer_size);kf_setup(transfer->data_buffer,request,selector,unit,vc,(uint16_t)len);
    bool in=request&0x80;if(!in)memcpy(transfer->data_buffer+8,data,len);
    transfer->device_handle=device;transfer->bEndpointAddress=0;transfer->num_bytes=8+(in?64:len);transfer->callback=transfer_cb;
    xSemaphoreTake(state_lock,portMAX_DELAY);
    usb_diagnostic.unit=unit;usb_diagnostic.selector=selector;usb_diagnostic.request=request;usb_diagnostic.length=len;
    usb_diagnostic.operation=unit==2?(selector==1?"tracking":selector==3&&request==1&&len>=6&&data[5]==2?"ptz_stop":"private_control"):"standard_control";
    usb_diagnostic.parameter="";
    if(unit!=2)for(unsigned i=0;i<PARAM_COUNT;i++)if(parameters[i].unit==unit&&camera_parameter_specs[i].selector==selector){usb_diagnostic.parameter=camera_parameter_specs[i].id;break;}
    usb_diagnostic.in_flight=true;usb_diagnostic.result=ESP_OK;
    xSemaphoreGive(state_lock);
    complete=false;esp_err_t e=usb_host_transfer_submit_control(client,transfer);
    if(e!=ESP_OK){complete=true;diagnostic_result(e);return e;}
    int64_t until=esp_timer_get_time()+1500000;
    while(!complete&&esp_timer_get_time()<until)usb_host_client_handle_events(client,pdMS_TO_TICKS(5));
    if(!complete){diagnostic_result(ESP_ERR_TIMEOUT);fault=true;invalidate();set_error(ESP_ERR_TIMEOUT);ESP_LOGE(TAG,"EP0 timed out; retain in-flight memory, use USB recovery");return ESP_ERR_TIMEOUT;}
    if(transfer->status!=USB_TRANSFER_STATUS_COMPLETED||transfer->actual_num_bytes!=(int)(8+len)){diagnostic_result(ESP_ERR_INVALID_RESPONSE);return ESP_ERR_INVALID_RESPONSE;}
    diagnostic_result(ESP_OK);
    if(in)memcpy(data,transfer->data_buffer+8,len);
    return ESP_OK;
}
static esp_err_t control(uint8_t selector,uint8_t request,uint8_t *data,size_t len) {return unit_control(2,selector,request,data,len);}
static esp_err_t read_xu(uint8_t s,uint8_t cmd,uint8_t *out,size_t cap) {
    uint8_t b[60];size_t n=kf_frame(b,false,cmd,NULL,0);esp_err_t e=control(s,1,b,n);
    if(e==ESP_OK)e=control(s,0x81,b,cap+4);
    if(e==ESP_OK){n=kf_u32(b);if(n!=cap)return ESP_ERR_INVALID_RESPONSE;memcpy(out,b+4,cap);}return e;
}
static esp_err_t stop_all(void) {
    esp_err_t result=ESP_OK;
    for(unsigned d=0;d<4;d++){uint8_t b[10];size_t n=kf_stop(b,d);esp_err_t e=control(3,1,b,n);if(e!=ESP_OK)result=e;}
    if(result!=ESP_OK){set_error(result);atomic_store(&ready,false);}return result;
}
static void probe_parameter(void) {
    if(!parameter_probe_enabled)return;
    while(probe_index<PARAM_COUNT&&!parameters[probe_index].unit){++probe_index;probe_phase=0;}
    if(probe_index>=PARAM_COUNT)return;
    unsigned i=probe_index;const camera_parameter_spec_t *spec=&camera_parameter_specs[i];
    static const uint8_t range_requests[]={0x86,0x82,0x83,0x84,0x81,0x87};
    static const uint8_t bool_requests[]={0x86,0x81,0x87};
    static const uint8_t ae_requests[]={0x86,0x84,0x81,0x87};
    const uint8_t *requests=spec->kind==PARAM_BOOL?bool_requests:spec->kind==PARAM_AE_MODE?ae_requests:range_requests;
    unsigned phases=spec->kind==PARAM_BOOL?3:spec->kind==PARAM_AE_MODE?4:6;
    if(!probe_phase){probing=(camera_parameter_t){.unit=parameters[i].unit};}
    uint8_t request=requests[probe_phase],bytes=probe_phase?spec->bytes:1,b[4]={0};
    esp_err_t e=unit_control(probing.unit,spec->selector,request,b,bytes);
    if(!atomic_load(&ready)||atomic_load(&maintenance))return;
    if(e!=ESP_OK&&request!=0x87){++probe_index;probe_phase=0;return;}
    int64_t value=camera_parameter_decode_bytes(b,bytes,spec->signed_value);
    if(request==0x86&&((b[0]&3)!=3||(b[0]&4))){++probe_index;probe_phase=0;return;}
    if(spec->kind==PARAM_BOOL){probing.min=0;probing.max=1;probing.step=1;probing.choices=3;}
    if(request==0x82)probing.min=value;
    if(request==0x83)probing.max=value;
    if(request==0x84) {
        if(spec->kind==PARAM_AE_MODE) {
            if(!value||(value&~15)){++probe_index;probe_phase=0;return;}
            probing.min=1;probing.max=8;probing.step=1;
            for(unsigned mode=1;mode<=8;mode<<=1)if(value&mode)probing.choices|=1U<<mode;
        }else probing.step=value>0?value:value==0?1:0;
    }
    if(request==0x81)probing.value=value;
    if(probe_phase==phases-1) {
        probing.def=value;probing.has_default=e==ESP_OK;
        if(spec->kind==PARAM_ENUM) {
            for(unsigned choice=0;choice<=3;choice++)if(choice>=probing.min&&choice<=probing.max&&probing.step>0&&((int64_t)choice-probing.min)%probing.step==0)probing.choices|=1U<<choice;
        }
        probing.ready=probing.min<=probing.max&&probing.step>0;
        probing.ready=camera_parameter_valid(&probing,probing.value);
        if(spec->kind!=PARAM_RANGE&&!probing.choices)probing.ready=false;
        if(probing.has_default&&!camera_parameter_valid(&probing,value))probing.has_default=false;
        xSemaphoreTake(state_lock,portMAX_DELAY);parameters[i]=probing;++parameter_revision;xSemaphoreGive(state_lock);
        ++probe_index;probe_phase=0;
    }else ++probe_phase;
}
static void apply_parameter(void) {
    xSemaphoreTake(command_lock,portMAX_DELAY);unsigned ticket=parameter_request.epoch,i=parameter_request.index,serial=parameter_request.serial;int64_t value=parameter_request.value;xSemaphoreGive(command_lock);
    esp_err_t e=ESP_ERR_INVALID_STATE;uint8_t b[4]={0};
    for(unsigned byte=0;byte<sizeof b;byte++)b[byte]=(uint8_t)((uint64_t)value>>(byte*8));
    if(ticket==atomic_load(&epoch)&&i<PARAM_COUNT&&atomic_load(&ready)&&!atomic_load(&maintenance)) {
        xSemaphoreTake(state_lock,portMAX_DELAY);uint8_t unit=parameters[i].unit;bool blocked=parameter_blocked_by(i)!=NULL;xSemaphoreGive(state_lock);
        unsigned bytes=camera_parameter_specs[i].bytes;
        if(!blocked)e=unit_control(unit,camera_parameter_specs[i].selector,1,b,bytes);
        if(e==ESP_OK)e=unit_control(unit,camera_parameter_specs[i].selector,0x81,b,bytes);
        if(e==ESP_OK) {
            int64_t actual=camera_parameter_decode_bytes(b,bytes,camera_parameter_specs[i].signed_value);
            xSemaphoreTake(state_lock,portMAX_DELAY);
            if(ticket==atomic_load(&epoch))parameters[i].value=actual;else e=ESP_ERR_INVALID_STATE;
            xSemaphoreGive(state_lock);
            if(actual!=value)e=ESP_ERR_INVALID_RESPONSE;
        }
    }
    xSemaphoreTake(state_lock,portMAX_DELAY);
    if(ticket==atomic_load(&epoch)&&parameter_request.serial==serial&&atomic_load(&parameter_pending)) {
        parameter_error=e;parameter_complete_serial=serial;parameter_complete_epoch=ticket;parameter_complete_error=e;++parameter_revision;
        if(e!=ESP_OK&&i<PARAM_COUNT)parameters[i].ready=false;
        if(i==PARAM_AUTOFOCUS)parameters[PARAM_FOCUS].ready=false;
        if(i==PARAM_EXPOSURE_MODE)parameters[PARAM_EXPOSURE].ready=false;
        if(i==PARAM_WHITE_BALANCE_AUTO)parameters[PARAM_WHITE_BALANCE].ready=false;
        atomic_store(&parameter_pending,false);
    }
    xSemaphoreGive(state_lock);
    if(atomic_load(&ready)&&(e!=ESP_OK||i==PARAM_AUTOFOCUS||i==PARAM_EXPOSURE_MODE||i==PARAM_WHITE_BALANCE_AUTO)){probe_index=0;probe_phase=0;}
}
static void cancel_settings(esp_err_t error) {
    xSemaphoreTake(command_lock,portMAX_DELAY);
    bool p=atomic_exchange(&parameter_pending,false),v=atomic_exchange(&video_pending,false);atomic_store(&video_allowed,false);
    xSemaphoreTake(state_lock,portMAX_DELAY);
    if(p){parameter_error=error;parameter_complete_serial=parameter_request.serial;parameter_complete_epoch=parameter_request.epoch;parameter_complete_error=error;++parameter_revision;}
    if(v){video_error=error;video_complete_serial=video_request_serial;video_complete_epoch=video_request_epoch;video_complete_error=error;++video_revision;}
    xSemaphoreGive(state_lock);xSemaphoreGive(command_lock);
}
static void open_device(uint8_t addr) {
    usb_device_handle_t h=NULL;if(usb_host_device_open(client,addr,&h)!=ESP_OK)return;
    const usb_device_desc_t *d;const usb_config_desc_t *cfg;
    if(usb_host_get_device_descriptor(h,&d)!=ESP_OK||d->idVendor!=0x3283||d->idProduct!=0x1110||d->bMaxPacketSize0!=64||
       usb_host_get_active_config_descriptor(h,&cfg)!=ESP_OK||!kf_find_vc((const uint8_t*)cfg,cfg->wTotalLength,&vc)) {usb_host_device_close(client,h);return;}
    // UVC owns VC/VS interfaces. EP0 is shareable across open clients; no competing claim.
    device=h;gone=false;fault=false;invalidate();atomic_store(&focus_address,addr);
    xSemaphoreTake(state_lock,portMAX_DELAY);usb_diagnostic.detected=true;usb_diagnostic.address=addr;usb_diagnostic.video_attempt="none";xSemaphoreGive(state_lock);
    uint8_t units[PARAM_COUNT];camera_parameter_units((const uint8_t*)cfg,cfg->wTotalLength,vc,units);
    xSemaphoreTake(state_lock,portMAX_DELAY);
    for(unsigned i=0;i<PARAM_COUNT;i++)parameters[i]=(camera_parameter_t){.unit=units[i]};
    parameter_error=ESP_OK;++parameter_revision;xSemaphoreGive(state_lock);probe_index=0;probe_phase=0;
    uint8_t ai[5];esp_err_t e=read_xu(1,5,ai,sizeof(ai));
    if(gone||fault)return;
    xSemaphoreTake(state_lock,portMAX_DELAY);info.connected=true;ai_known=e==ESP_OK;if(ai_known)ai_enabled=ai[0]!=0;last_error=e;xSemaphoreGive(state_lock);
    // Never resume a prior motion on a newly attached device.
    if(e==ESP_OK&&stop_all()==ESP_OK)atomic_store(&ready,true);
    ESP_LOGI(TAG,"Focus control %s, VC %u",atomic_load(&ready)?"ready":"unavailable",vc);
}
static esp_err_t set_tracking_confirmed(bool enabled) {
    uint8_t packet[7],value=enabled,ai[5];size_t length=kf_frame(packet,true,1,&value,1);
    esp_err_t e=control(1,1,packet,length);
    if(e==ESP_OK)e=read_xu(1,5,ai,sizeof ai);
    if(e==ESP_OK&&(ai[0]!=0)!=enabled)e=ESP_ERR_INVALID_RESPONSE;
    xSemaphoreTake(state_lock,portMAX_DELAY);ai_known=e==ESP_OK;if(ai_known)ai_enabled=enabled;last_error=e;xSemaphoreGive(state_lock);
    return e;
}
static void maintenance_stop_control(void) {
    esp_err_t e=ESP_OK;
    if(device) {
        if(!complete||fault)e=ESP_ERR_INVALID_STATE;
        else if(!gone) {
            e=atomic_load(&ready)?ESP_OK:ESP_ERR_INVALID_STATE;
            uint8_t ai[5];
            if(e==ESP_OK)e=read_xu(1,5,ai,sizeof ai);
            if(e==ESP_OK) {
                xSemaphoreTake(state_lock,portMAX_DELAY);ai_known=true;ai_enabled=ai[0]!=0;xSemaphoreGive(state_lock);
                maintenance_restore_tracking=ai[0]!=0;
                if(maintenance_restore_tracking)e=set_tracking_confirmed(false);
            }
            esp_err_t stopped=stop_all();if(stopped!=ESP_OK)e=stopped;
        }
    }
    cancel_settings(ESP_ERR_INVALID_STATE);
    if(e!=ESP_OK)atomic_store(&maintenance_error,e);
    atomic_store(&maintenance_control_done,true);maintenance_maybe_resume();
}
static void maintenance_restore_control(void) {
    if(maintenance_restore_tracking&&maintenance_epoch==atomic_load(&epoch)&&atomic_load(&ready)&&device&&!gone&&!fault) {
        esp_err_t e=set_tracking_confirmed(true);
        if(e!=ESP_OK)set_error(e);
    }
    maintenance_restore_tracking=false;atomic_store(&maintenance_restore_pending,false);
}
static void control_task(void *arg) {
    (void)arg;atomic_store(&control_running,true);uint32_t executed=0;bool moving=false;int64_t deadline=0;
    while(true) {
        usb_host_client_handle_events(client,pdMS_TO_TICKS(5));
        if(atomic_load(&usb_resetting)){recovery_control_step();moving=false;executed=command_serial;continue;}
        if(atomic_load(&maintenance)) {
            if(!atomic_load(&maintenance_control_done)){maintenance_stop_control();moving=false;executed=command_serial;}
            continue;
        }
        if(atomic_load(&maintenance_restore_pending))maintenance_restore_control();
        if(gone) {
            if(complete&&usb_host_device_close(client,device)==ESP_OK){device=NULL;gone=false;fault=false;moving=false;}
            continue;
        }
        if(!device){uint8_t addr;while(!device&&(addr=kf_take_device(&connection)))open_device(addr);}
        if(!atomic_load(&ready)){cancel_settings(ESP_ERR_INVALID_STATE);continue;}
        desired_t cmd;bool stop,track,value;
        xSemaphoreTake(command_lock,portMAX_DELAY);cmd=desired;stop=stop_pending;stop_pending=false;track=track_pending;track_pending=false;value=track_value;xSemaphoreGive(command_lock);
        if(stop||(moving&&esp_timer_get_time()>=deadline)) {stop_all();moving=false;}
        if(!atomic_load(&ready)){cancel_settings(ESP_ERR_INVALID_STATE);continue;}
        if(track&&!atomic_load(&maintenance)) {
            uint8_t b[7],v=value;size_t n=kf_frame(b,true,1,&v,1);esp_err_t e=control(1,1,b,n);uint8_t ai[5];if(e==ESP_OK)e=read_xu(1,5,ai,5);
            xSemaphoreTake(state_lock,portMAX_DELAY);ai_known=e==ESP_OK;if(ai_known)ai_enabled=ai[0]!=0;last_error=e;xSemaphoreGive(state_lock);
        }
        if(!atomic_load(&ready)){cancel_settings(ESP_ERR_INVALID_STATE);continue;}
        if(atomic_load(&maintenance))continue;
        if(atomic_load(&video_pending)) {
            if(!atomic_load(&video_allowed)) {
                esp_err_t stopped=stop_all();moving=false;
                if(stopped==ESP_OK&&atomic_load(&ready))atomic_store(&video_allowed,true);
                else cancel_settings(stopped);
            }
            continue;
        }
        if(atomic_load(&parameter_pending)) {
            esp_err_t stopped=stop_all();moving=false;
            if(stopped==ESP_OK&&atomic_load(&ready))apply_parameter();else cancel_settings(stopped);
            continue;
        }
        if(cmd.serial&&cmd.serial!=executed) {
            executed=cmd.serial;
            if(cmd.generation!=atomic_load(&epoch)||cmd.deadline<=esp_timer_get_time())continue;
            if(moving){stop_all();moving=false;}
            if(!atomic_load(&ready))continue;
            xSemaphoreTake(state_lock,portMAX_DELAY);bool manual=ai_known&&!ai_enabled;xSemaphoreGive(state_lock);
            if(!manual)continue;
            esp_err_t e=ESP_OK;float values[2]={cmd.pan,cmd.tilt};
            for(unsigned axis=0;axis<2&&e==ESP_OK;axis++)if(values[axis]) {
                xSemaphoreTake(command_lock,portMAX_DELAY);bool current=desired.serial==cmd.serial&&!stop_pending&&!track_pending&&!atomic_load(&maintenance);xSemaphoreGive(command_lock);
                if(!current||cmd.generation!=atomic_load(&epoch)||cmd.deadline<=esp_timer_get_time())break;
                uint8_t b[18];unsigned dir=axis?(values[axis]>0?KF_UP:KF_DOWN):(values[axis]>0?KF_RIGHT:KF_LEFT);
                unsigned speed=(unsigned)ceilf(fabsf(values[axis])*20);unsigned ms=(unsigned)((cmd.deadline-esp_timer_get_time())/1000);if(ms<1)break;if(ms>1000)ms=1000;
                size_t n=kf_start(b,dir,speed,ms);e=control(3,1,b,n);moving=true;deadline=cmd.deadline;
            }
            if(e!=ESP_OK){set_error(e);stop_all();moving=false;}
        }
        /* UVC PROBE/COMMIT also uses EP0. Do not queue capability reads
         * until the first live frame, or while an open/recovery is pending. */
        if(parameter_probe_enabled&&!moving&&!atomic_load(&maintenance)&&!atomic_load(&maintenance_restore_pending)&&!atomic_load(&video_initializing)&&!atomic_load(&video_pending)&&!atomic_load(&parameter_pending)&&camera_info().streaming)probe_parameter();
    }
}
esp_err_t camera_prepare_ota(unsigned timeout_ms) {
    if(atomic_load(&usb_resetting))return ESP_ERR_TIMEOUT;
    if(!state_lock||!command_lock)return ESP_OK; // USB not started: nothing can be active.
    if(timeout_ms>30000)timeout_ms=30000;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(atomic_load(&maintenance)||atomic_load(&maintenance_restore_pending)){xSemaphoreGive(command_lock);return ESP_ERR_TIMEOUT;}
    xSemaphoreTake(state_lock,portMAX_DELAY);maintenance_epoch=atomic_load(&epoch);maintenance_mode=video_selected;xSemaphoreGive(state_lock);
    desired=(desired_t){0};track_pending=false;stop_pending=false;++command_serial;
    maintenance_restore_tracking=false;atomic_store(&maintenance_resume_requested,false);atomic_store(&maintenance_error,ESP_OK);
    atomic_store(&maintenance_control_done,!atomic_load(&control_running)&&!device);
    atomic_store(&maintenance_video_done,!atomic_load(&video_running));
    atomic_store(&maintenance,true);
    xSemaphoreGive(command_lock);
    int64_t until=esp_timer_get_time()+(int64_t)timeout_ms*1000;
    do {
        if(atomic_load(&maintenance_control_done)&&atomic_load(&maintenance_video_done)) {
            esp_err_t e=atomic_load(&maintenance_error);
            if(e==ESP_OK){clear_frame();return ESP_OK;}
            camera_resume_after_ota();return e;
        }
        if(esp_timer_get_time()>=until)break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }while(true);
    camera_resume_after_ota();return ESP_ERR_TIMEOUT;
}
void camera_resume_after_ota(void) {
    if(!command_lock)return;
    xSemaphoreTake(command_lock,portMAX_DELAY);
    if(!atomic_load(&maintenance)){xSemaphoreGive(command_lock);return;}
    desired=(desired_t){0};track_pending=false;stop_pending=false;++command_serial;
    atomic_store(&maintenance_resume_requested,true);xSemaphoreGive(command_lock);maintenance_maybe_resume();
}
/* Root-port cycling keeps the Host/client event tasks alive. They own all
 * close operations and transfer callbacks; no in-flight memory is freed here. */
static void recovery_control_step(void) {
    if(device&&gone&&complete&&usb_host_device_close(client,device)==ESP_OK) {
        device=NULL;gone=false;fault=false;
    }
    if(!device&&complete) {
        connection=(kf_connection_t){0};
        atomic_store(&usb_control_drained,true);
    }
}
static void recovery_video_step(uvc_host_stream_hdl_t *stream) {
    if(atomic_load(&usb_video_drained))return;
    if(close_stream(stream)==ESP_OK) {
        clear_frame();atomic_store(&usb_video_drained,true);
    }
}
static void recovery_state(const char *state,esp_err_t error) {
    xSemaphoreTake(state_lock,portMAX_DELAY);
    usb_recovery_state=state;usb_recovery_error=error;
    xSemaphoreGive(state_lock);
}
esp_err_t camera_recover_usb(unsigned timeout_ms) {
    if(!state_lock||!command_lock||!atomic_load(&usb_installed)||!client)return ESP_ERR_INVALID_STATE;
    if(timeout_ms<500||timeout_ms>20000)return ESP_ERR_INVALID_ARG;
    bool expected=false;
    if(!atomic_compare_exchange_strong(&usb_recovery_busy,&expected,true))return ESP_ERR_TIMEOUT;
    xSemaphoreTake(state_lock,portMAX_DELAY);
    bool had_camera=usb_diagnostic.detected;++usb_recovery_count;
    xSemaphoreGive(state_lock);
    int64_t until=esp_timer_get_time()+(int64_t)timeout_ms*1000;
    recovery_state("stopping",ESP_OK);
    /* A healthy device gets explicit AI-off/STOP first. A failed device instead
     * takes the Host's disconnect path; it is never treated as a successful STOP. */
    if(atomic_load(&ready)&&!atomic_load(&maintenance)&&!atomic_load(&usb_resetting))
        (void)camera_prepare_ota(timeout_ms>2500?2500:timeout_ms);
    xSemaphoreTake(command_lock,portMAX_DELAY);
    atomic_store(&usb_resetting,true);
    atomic_store(&usb_control_drained,!atomic_load(&control_running));
    atomic_store(&usb_video_drained,!atomic_load(&video_running));
    desired=(desired_t){0};track_pending=false;stop_pending=false;++command_serial;
    xSemaphoreGive(command_lock);
    invalidate();recovery_state("disconnecting",ESP_OK);
    esp_err_t error=usb_host_lib_set_root_port_power(false);
    if(error!=ESP_OK)goto failed;
    while(true) {
        usb_host_lib_info_t lib={0};
        if(atomic_load(&usb_control_drained)&&atomic_load(&usb_video_drained)&&
            usb_host_lib_info(&lib)==ESP_OK&&lib.num_devices==0)break;
        if(esp_timer_get_time()>=until){error=ESP_ERR_TIMEOUT;goto failed;}
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    /* Clear stale connection events before permitting a new enumeration. */
    xQueueReset(stream_events);
    xSemaphoreTake(state_lock,portMAX_DELAY);unsigned before_video=video_revision;xSemaphoreGive(state_lock);
    xSemaphoreTake(command_lock,portMAX_DELAY);
    maintenance_restore_tracking=false;
    atomic_store(&maintenance,false);atomic_store(&maintenance_restore_pending,false);
    atomic_store(&maintenance_resume_requested,false);
    atomic_store(&usb_resetting,false);
    xSemaphoreGive(command_lock);
    recovery_state("reenumerating",ESP_OK);
    do {
        error=usb_host_lib_set_root_port_power(true);
        if(error==ESP_OK)break;
        if(esp_timer_get_time()>=until){atomic_store(&usb_resetting,true);goto failed;}
        vTaskDelay(pdMS_TO_TICKS(20));
    }while(true);
    /* If a camera was present, wait for its new control handshake and stream
     * open to settle before an OTA caller attempts its normal quiesce again. */
    while(had_camera) {
        xSemaphoreTake(state_lock,portMAX_DELAY);bool settled=!atomic_load(&video_running)||video_revision!=before_video;xSemaphoreGive(state_lock);
        if(atomic_load(&ready)&&settled&&!atomic_load(&video_initializing))break;
        if(esp_timer_get_time()>=until){error=ESP_ERR_TIMEOUT;goto failed;}
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    recovery_state(camera_info().streaming?"streaming":atomic_load(&ready)?"control_ready":"waiting_for_camera",ESP_OK);
    atomic_store(&usb_recovery_busy,false);return ESP_OK;
failed:
    recovery_state(atomic_load(&usb_resetting)?"isolated":"failed",error);
    atomic_store(&usb_recovery_busy,false);return error;
}

static void lib_task(void *arg) {
    (void)arg;for(;;){uint32_t flags;usb_host_lib_handle_events(portMAX_DELAY,&flags);if(flags&USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)usb_host_device_free_all();}
}
void camera_start(void) {
    state_lock=xSemaphoreCreateMutex();frame_lock=xSemaphoreCreateMutex();command_lock=xSemaphoreCreateMutex();ring_lock=xSemaphoreCreateMutex();stream_events=xQueueCreate(1,sizeof(stream_event_t));
    configASSERT(state_lock&&frame_lock&&command_lock&&ring_lock&&stream_events);
    /* Keep history descriptors in PSRAM too: internal RAM is needed for USB,
     * C6 SDIO DMA and task stacks during startup. */
    h264_ring=heap_caps_calloc(1,sizeof(*h264_ring),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(h264_ring){h264_ring->capacity=FOCUS_H264_RING_BYTES;h264_ring->bytes=heap_caps_malloc(h264_ring->capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);}
    if(!h264_ring||!h264_ring->bytes)ESP_LOGE(TAG,"No PSRAM for ordered H264 preview history");
    latest=heap_caps_malloc(CONFIG_KANDAO_MAX_FRAME,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!latest){set_error(ESP_ERR_NO_MEM);ESP_LOGE(TAG,"Video requires configured PSRAM; USB control remains available");}
#if CONFIG_KANDAO_VBUS_GPIO >= 0
    gpio_config_t io={.pin_bit_mask=1ULL<<CONFIG_KANDAO_VBUS_GPIO,.mode=GPIO_MODE_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&io));gpio_set_level(CONFIG_KANDAO_VBUS_GPIO,CONFIG_KANDAO_VBUS_ACTIVE_HIGH);
#endif
    ESP_LOGI(TAG,"USB Host port: %s",kandao_usb_host_port());
    esp_err_t e=kandao_usb_host_install();if(e!=ESP_OK){set_error(e);ESP_LOGE(TAG,"USB install: %s",esp_err_to_name(e));return;}
    atomic_store(&usb_installed,true);
    ESP_ERROR_CHECK(usb_host_transfer_alloc(72,0,&transfer));
    usb_host_client_config_t cc={.is_synchronous=false,.max_num_event_msg=16,.async={.client_event_callback=client_cb}};
    ESP_ERROR_CHECK(usb_host_client_register(&cc,&client));
    configASSERT(xTaskCreate(lib_task,"usb_lib",4096,NULL,16,NULL)==pdPASS);
    configASSERT(xTaskCreate(control_task,"focus_ctrl",6144,NULL,12,NULL)==pdPASS);
    if(latest) {
        uvc_host_driver_config_t uc={.driver_task_stack_size=6144,.driver_task_priority=17,.xCoreID=tskNO_AFFINITY,.create_background_task=true,.event_cb=uvc_cb};
        e=uvc_host_install(&uc);if(e==ESP_OK)configASSERT(xTaskCreate(video_task,"focus_video",6144,NULL,10,NULL)==pdPASS);else set_error(e);
    }
}
