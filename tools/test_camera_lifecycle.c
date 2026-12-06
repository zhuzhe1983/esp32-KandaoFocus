#include "test_camera_shim.h"
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "../main/camera.c"

static jmp_buf worker_exit;
static unsigned recovery_test,root_offs,root_ons,recovery_ticks;
static bool root_enabled=true;
static uvc_host_stream_hdl_t recovery_stream;
static bool deny_frame_lock;
static int lock_id, lock_hook, pump, loop_limit=1;
static int starts, stops, tracks, submits, unsafe_starts;
static bool fail_stops, stall_transfer, hardware_tracking, stop_after_start, expire_after_start;
static bool fail_standard,ignore_standard_write;
static bool fail_standard_read,epoch_injected;
static int enqueue_hook,frame_hook,stream_hook;
static unsigned standard_writes;
static int64_t standard_value=20,standard_min=0,standard_max=100,standard_step=10;
static unsigned standard_index,standard_info=3,standard_mask=15,standard_default;
static unsigned standard_requests[256];
static bool preference_loaded,preference_save_fail;
static camera_video_preference_t saved_preference;
static unsigned preference_saves,wait_hook,maintenance_hook;
static bool video_close_fail,fail_tracking_write,ignore_tracking_write;
static unsigned preference_hook;
static int video_test,video_opens,video_starts,video_closes;
static bool video_event_sent;
static uvc_host_stream_format_t test_format;
static void *test_frame_ctx;
static int64_t delayed_frame_at;
static uvc_host_stream_format_t delayed_format;
static int64_t clock_us=100000;
static uint8_t transfer_buffer[72], frame_buffer[CONFIG_KANDAO_MAX_FRAME];
static usb_transfer_t host_transfer={.data_buffer=transfer_buffer,.data_buffer_size=sizeof transfer_buffer};

static void reset(void) {
    state_lock=xSemaphoreCreateMutex();frame_lock=xSemaphoreCreateMutex();command_lock=xSemaphoreCreateMutex();
    atomic_store(&usb_installed,true);
    client=(void*)1;device=(void*)2;transfer=&host_transfer;latest=frame_buffer;parameter_probe_enabled=true;
    atomic_store(&ready,true);atomic_store(&epoch,1);atomic_store(&stream_generation,1);atomic_store(&stream_epoch,1);ai_known=true;ai_enabled=false;info.connected=true;
}
static void run_worker(void) { if(!setjmp(worker_exit))control_task(NULL); }
SemaphoreHandle_t xSemaphoreCreateMutex(void){return (void*)(intptr_t)++lock_id;}
int xSemaphoreTake(SemaphoreHandle_t s,unsigned timeout) {
    if(s==frame_lock&&timeout==0&&deny_frame_lock)return 0;
    if(s==state_lock&&stream_hook){stream_hook=0;atomic_fetch_add(&stream_generation,1);video_count=1;video_selected=0;info.streaming=true;atomic_store(&stream_lost,false);}
    if(s==state_lock&&frame_hook){frame_hook=0;invalidate();}
    if(s==command_lock&&lock_hook) {
        lock_hook=0;invalidate(); // disconnect/reopen while a caller waits for the command mutex
        ai_known=true;ai_enabled=false;info.connected=true;atomic_store(&ready,true);
    }
    return pdTRUE;
}
int xSemaphoreGive(SemaphoreHandle_t s){
    if(s==command_lock&&enqueue_hook){int hook=enqueue_hook;enqueue_hook=0;
        if(hook==1)assert(camera_select_video(1,0)==ESP_OK);else assert(camera_set_parameter(1,"zoom",30)==ESP_OK);
    }
    return pdTRUE;
}
int64_t esp_timer_get_time(void){return clock_us;}
void vTaskDelay(unsigned ms){
    clock_us+=(int64_t)ms*1000;
    if(delayed_frame_at&&clock_us>=delayed_frame_at) {
        delayed_frame_at=0;
        uint8_t bytes[]={0xff,0xd8,0xff,0xd9};
        uvc_host_frame_t frame={.data=bytes,.data_len=sizeof(bytes),.vs_format=delayed_format};
        assert(frame_cb(&frame,(void*)(uintptr_t)atomic_load(&stream_generation)));
    }
    if(recovery_test&&atomic_load(&usb_resetting)&&!root_enabled) {
        recovery_ticks++;
        if(recovery_ticks>=3&&recovery_test!=6) {
            if(!complete){host_transfer.callback=transfer_cb;transfer_cb(&host_transfer);}
            if(device&&!gone){usb_host_client_event_msg_t ev={.event=USB_HOST_CLIENT_EVENT_DEV_GONE,.dev_gone={device}};client_cb(&ev,NULL);}
            recovery_control_step();recovery_video_step(&recovery_stream);
        } else {assert(!root_ons);assert(transfer==&host_transfer);}
    } else if(recovery_test&&root_enabled&&root_ons) {
        if(++recovery_ticks>=2){atomic_store(&ready,true);info.connected=true;++video_revision;info.streaming=true;}
    }
    if(wait_hook) {
        unsigned hook=wait_hook;wait_hook=0;
        if(hook==1)apply_parameter();
        if(hook==2){apply_parameter();assert(camera_set_parameter(1,"zoom",40)==ESP_OK);apply_parameter();}
        if(hook==3)invalidate();
        if(hook==4)finish_video_request(video_request_epoch,video_request_serial,0,ESP_OK);
        if(hook==5)finish_video_request(video_request_epoch,video_request_serial,0,ESP_ERR_NOT_SUPPORTED);
    }
    if(maintenance_hook&&atomic_load(&maintenance)) {
        unsigned hook=maintenance_hook;maintenance_hook=0;
        maintenance_stop_control();
        if(hook!=2){uvc_host_stream_hdl_t stream=(void*)1;maintenance_close_video(&stream);}
    }
    if(video_test==7&&video_event_sent&&atomic_load(&epoch)==2)longjmp(worker_exit,1);
    if(video_test==5&&epoch_injected&&atomic_load(&video_pending)&&!atomic_load(&video_allowed))longjmp(worker_exit,1);
    if(video_test&&video_opens==1&&!atomic_load(&video_initializing)&&!atomic_load(&video_pending)){assert(camera_select_video(1,0)==ESP_OK);}
    if(video_test&&atomic_load(&video_pending)&&!atomic_load(&video_allowed)){assert(stop_all()==ESP_OK);atomic_store(&video_allowed,true);}
    if(video_test==4&&video_opens==2&&atomic_load(&video_pending))invalidate();
    if(video_test==5&&video_opens==2&&!epoch_injected){
        invalidate();epoch_injected=true;atomic_store(&ready,true);info.connected=true;
        video_modes[0]=(video_mode_t){1280,720,24,UVC_VS_FORMAT_MJPEG};video_count=1;
        assert(camera_select_video(2,0)==ESP_OK);
    }
    if(video_test&&video_opens>=2&&!atomic_load(&video_pending)&&(video_test!=4||video_selected==-1))longjmp(worker_exit,1);
}
esp_err_t usb_host_client_handle_events(usb_host_client_handle_t c,unsigned timeout) {
    if(stall_transfer){clock_us+=5000;return ESP_OK;}
    if(++pump>loop_limit)longjmp(worker_exit,1);
    return ESP_OK;
}
esp_err_t usb_host_transfer_submit_control(usb_host_client_handle_t c,usb_transfer_t *t) {
    ++submits;
    if(stall_transfer)return ESP_OK;
    unsigned len=t->data_buffer[6]|(unsigned)t->data_buffer[7]<<8;
    uint8_t *b=t->data_buffer+8;
    if(t->data_buffer[5]!=2) {
        const camera_parameter_spec_t *spec=&camera_parameter_specs[standard_index];
        assert(t->data_buffer[5]==(spec->terminal?1:3)&&t->data_buffer[3]==spec->selector);
        unsigned request=t->data_buffer[1];standard_requests[request]++;
        assert(len==(request==0x86?1:spec->bytes));
        assert(t->num_bytes==(int)(8+(request&0x80?64:spec->bytes)));
        if(request==1){standard_writes++;if(!ignore_standard_write)standard_value=camera_parameter_decode_bytes(b,len,spec->signed_value);}
        else {
            int64_t value=request==0x86?standard_info:request==0x82?standard_min:request==0x83?standard_max:request==0x84?(spec->kind==PARAM_AE_MODE?(int64_t)standard_mask:standard_step):request==0x87?(int64_t)standard_default:standard_value;
            for(unsigned byte=0;byte<len;byte++)b[byte]=(uint8_t)((uint64_t)value>>(byte*8));
        }
        t->status=fail_standard||(fail_standard_read&&request==0x81)?USB_TRANSFER_STATUS_ERROR:USB_TRANSFER_STATUS_COMPLETED;t->actual_num_bytes=8+len;t->callback(t);return ESP_OK;
    }
    bool is_stop=t->data_buffer[3]==3&&b[5]==2;
    if(is_stop)++stops;
    if(t->data_buffer[3]==3&&b[5]==1) {
        ++starts;
        if(!atomic_load(&ready)||hardware_tracking)++unsafe_starts;
        if(stop_after_start)assert(camera_stop()==ESP_OK);
        if(expire_after_start)clock_us+=600000;
    }
    bool is_tracking=t->data_buffer[3]==1&&b[4]==1&&b[5]==1;
    if(is_tracking) {++tracks;if(!ignore_tracking_write)hardware_tracking=b[6];}
    if(t->data_buffer[1]&0x80) {memset(b,0,len);kf_le32(b,5);b[4]=hardware_tracking;}
    t->status=(is_stop&&fail_stops)||(is_tracking&&fail_tracking_write)?USB_TRANSFER_STATUS_ERROR:USB_TRANSFER_STATUS_COMPLETED;
    t->actual_num_bytes=8+len;t->callback(t);return ESP_OK;
}
const char *esp_err_to_name(esp_err_t e){return "host-test";}
cJSON *cJSON_CreateObject(void){return NULL;}
cJSON *cJSON_CreateArray(void){return NULL;}
void cJSON_Delete(cJSON *p){}
void cJSON_AddItemToObject(cJSON *a,const char *b,cJSON *c){}
void cJSON_AddItemToArray(cJSON *a,cJSON *b){}
void cJSON_AddBoolToObject(cJSON*a,const char*b,bool c){}
void cJSON_AddNullToObject(cJSON*a,const char*b){}
void cJSON_AddNumberToObject(cJSON*a,const char*b,double c){}
void cJSON_AddStringToObject(cJSON*a,const char*b,const char*c){}
QueueHandle_t xQueueCreate(unsigned a,size_t b){return (void*)1;}
int xQueueReset(QueueHandle_t q){return pdTRUE;}
int xQueueOverwrite(QueueHandle_t a,const void*b){return pdTRUE;}
int xQueueReceive(QueueHandle_t a,void*b,unsigned c){if(video_test&&!video_event_sent){*(stream_event_t*)b=(stream_event_t){2,1};video_event_sent=true;return pdTRUE;}return 0;}
int xTaskCreate(void(*a)(void*),const char*b,unsigned c,void*d,unsigned e,void*f){return pdPASS;}
void *heap_caps_malloc(size_t n,unsigned caps){return malloc(n);}
void *heap_caps_calloc(size_t n,size_t size,unsigned caps){return calloc(n,size);}
esp_err_t gpio_config(const gpio_config_t*c){return ESP_OK;}
int gpio_set_level(int a,int b){return 0;}
esp_err_t usb_host_device_open(usb_host_client_handle_t a,uint8_t b,usb_device_handle_t*c){return ESP_ERR_INVALID_STATE;}
esp_err_t usb_host_device_close(usb_host_client_handle_t a,usb_device_handle_t b){return ESP_OK;}
esp_err_t usb_host_get_device_descriptor(usb_device_handle_t a,const usb_device_desc_t**b){return ESP_ERR_INVALID_STATE;}
esp_err_t usb_host_get_active_config_descriptor(usb_device_handle_t a,const usb_config_desc_t**b){return ESP_ERR_INVALID_STATE;}
esp_err_t usb_host_lib_handle_events(unsigned a,uint32_t*b){return ESP_OK;}
esp_err_t usb_host_device_free_all(void){return ESP_OK;}
esp_err_t usb_host_lib_info(usb_host_lib_info_t *out){out->num_devices=device?1:0;return ESP_OK;}
esp_err_t usb_host_lib_set_root_port_power(bool enable){
    if(!enable){root_offs++;root_enabled=false;return recovery_test==5?ESP_ERR_INVALID_STATE:ESP_OK;}
    assert(!device&&complete&&atomic_load(&usb_control_drained)&&atomic_load(&usb_video_drained));
    if(recovery_test==4)return ESP_ERR_INVALID_STATE;
    root_ons++;root_enabled=true;recovery_ticks=0;return ESP_OK;
}
esp_err_t usb_host_install(const usb_host_config_t*a){return ESP_OK;}
esp_err_t usb_host_transfer_alloc(size_t a,int b,usb_transfer_t**c){*c=&host_transfer;return ESP_OK;}
esp_err_t usb_host_client_register(const usb_host_client_config_t*a,usb_host_client_handle_t*b){*b=(void*)1;return ESP_OK;}
esp_err_t uvc_host_stream_stop(uvc_host_stream_hdl_t a){return ESP_OK;}
esp_err_t uvc_host_stream_close(uvc_host_stream_hdl_t a){video_closes++;return video_close_fail?ESP_ERR_INVALID_STATE:ESP_OK;}
esp_err_t uvc_host_get_frame_list(uint8_t a,unsigned b,uvc_host_frame_info_t(*c)[],size_t*d){
    if(!video_test)return ESP_ERR_INVALID_STATE;
    assert(a==2&&*d==1);(*c)[0]=(uvc_host_frame_info_t){.format=UVC_VS_FORMAT_MJPEG,.h_res=640,.v_res=480,.interval_type=2,.interval={416666,833333}};
    if(video_test==7){invalidate();atomic_store(&focus_address,3);atomic_store(&ready,true);info.connected=true;}
    return ESP_OK;
}
esp_err_t uvc_host_stream_open(const uvc_host_stream_config_t*a,unsigned b,uvc_host_stream_hdl_t*c){
    if(!video_test)return ESP_ERR_INVALID_STATE;
    assert(a->usb.dev_addr==2&&a->usb.vid==0x3283&&a->usb.pid==0x1110);++video_opens;
    if((video_test==2&&video_opens==2)||(video_test==6&&video_opens>=2))return ESP_ERR_NOT_SUPPORTED;
    *c=(void*)(intptr_t)video_opens;test_format=a->vs_format;test_frame_ctx=a->user_ctx;return ESP_OK;
}
esp_err_t uvc_host_stream_start(uvc_host_stream_hdl_t a){
    ++video_starts;
    if(video_test&&!(video_test>=3&&video_opens==2)) {
        uint8_t b[]={0xff,0xd8,(uint8_t)video_opens,0xff,0xd9};
        uvc_host_frame_t frame={.data_len=sizeof b,.data=b,.vs_format=test_format};assert(frame_cb(&frame,test_frame_ctx));
    }
    
    return ESP_OK;
}
esp_err_t uvc_host_install(const uvc_host_driver_config_t*a){return ESP_OK;}

bool camera_preferences_load(camera_video_preference_t *out){if(preference_loaded)*out=saved_preference;return preference_loaded;}
esp_err_t camera_preferences_save(const camera_video_preference_t *value){
    assert(atomic_load(&video_pending));
    if(preference_hook==1){preference_hook=0;assert(camera_select_video(1,1)==ESP_ERR_TIMEOUT);assert(camera_stop()==ESP_OK);}
    if(preference_hook==2){preference_hook=0;atomic_store(&maintenance,true);}
    if(preference_hook==3){preference_hook=0;invalidate();}
    saved_preference=*value;preference_saves++;return preference_save_fail?ESP_ERR_INVALID_STATE:ESP_OK;
}
int main(int argc,char **argv) {
    assert(argc==2);reset();const char *name=argv[1];
    if(!strcmp(name,"h264_ordered_preview")) {
        uint8_t storage[1024];focus_h264_ring_t history={.bytes=storage,.capacity=sizeof(storage)};ring_lock=xSemaphoreCreateMutex();h264_ring=&history;
        uint8_t idr[]={0,0,0,1,0x67,0x42,0,0x1e,0x80,0,0,0,1,0x68,0x80,0,0,0,1,0x65,0x88},delta[]={0,0,0,1,0x41,0x88};
        uvc_host_frame_t frame={.data=idr,.data_len=sizeof(idr),.vs_format={.format=UVC_VS_FORMAT_H264,.h_res=640,.v_res=360,.fps=24}};
        assert(frame_cb(&frame,(void*)1));frame.data=delta;frame.data_len=sizeof(delta);clock_us+=40000;assert(frame_cb(&frame,(void*)1));clock_us+=40000;deny_frame_lock=true;assert(frame_cb(&frame,(void*)1));deny_frame_lock=false;
        uint8_t *copy=NULL;size_t length;camera_info_t meta;uint64_t captured;
        assert(camera_copy_preview_frame(0,&copy,&length,&meta,&captured,0)==ESP_OK&&meta.sequence==1&&captured==100000);free(copy);
        assert(camera_copy_preview_frame(1,&copy,&length,&meta,&captured,0)==ESP_OK&&meta.sequence==2&&captured==140000);free(copy);
        assert(camera_copy_preview_frame(2,&copy,&length,&meta,&captured,0)==ESP_OK&&meta.sequence==3&&captured==180000);free(copy);
        assert(camera_copy_preview_frame(3,&copy,&length,&meta,&captured,0)==ESP_ERR_TIMEOUT);
        invalidate();assert(camera_copy_preview_frame(0,&copy,&length,&meta,&captured,0)==ESP_ERR_INVALID_STATE);
    }else if(!strcmp(name,"h264_ring_eviction")) {
        uint8_t storage[32],one[20],two[9],copy[20];memset(one,1,sizeof(one));memset(two,2,sizeof(two));
        focus_h264_ring_t ring={.bytes=storage,.capacity=sizeof(storage)};
        focus_h264_record_t frame={.length=20,.sequence=1,.epoch=1,.generation=1,.key=true};assert(focus_h264_ring_push(&ring,one,frame));
        frame.length=9;frame.sequence=2;frame.key=false;assert(focus_h264_ring_push(&ring,two,frame));frame.sequence=3;assert(focus_h264_ring_push(&ring,two,frame));
        assert(!focus_h264_ring_next(&ring,0));const focus_h264_record_t *next=focus_h264_ring_next(&ring,2);assert(next&&next->sequence==3);focus_h264_ring_copy(&ring,next,copy);assert(!memcmp(copy,two,9));
        frame.length=20;frame.sequence=4;frame.key=true;assert(focus_h264_ring_push(&ring,one,frame));next=focus_h264_ring_next(&ring,1);assert(next&&next->sequence==4);focus_h264_ring_copy(&ring,next,copy);assert(!memcmp(copy,one,20));
        frame.epoch=2;frame.sequence=5;assert(focus_h264_ring_push(&ring,one,frame));assert(ring.count==1&&focus_h264_ring_next(&ring,0)->sequence==5);
    }else if(!strcmp(name,"h264_parameter_cache")) {
        uint8_t params[]={0,0,0,1,0x67,0x42,0,0x1e,0x80,0,0,0,1,0x68,0x80,0,0,0,1,0x65,0x88};
        uvc_host_frame_t frame={.data=params,.data_len=sizeof(params),.vs_format={.format=UVC_VS_FORMAT_H264,.h_res=640,.v_res=360,.fps=24}};
        deny_frame_lock=true;assert(frame_cb(&frame,(void*)1));deny_frame_lock=false;
        assert(h264_sps_length==5&&h264_pps_length==2&&!info.streaming);
        uint8_t delta[]={0,0,0,1,0x41,0x88};frame.data=delta;frame.data_len=sizeof(delta);assert(frame_cb(&frame,(void*)1));
        uint8_t *copy=NULL;size_t length=0;camera_info_t meta;assert(camera_copy_frame(0,&copy,&length,&meta,0)==ESP_OK);
        const uint8_t *sps,*pps;size_t sn,pn;assert(rtp_h264_inspect(copy,length,&sps,&sn,&pps,&pn,NULL)==RTP_OK&&sn==5&&pn==2&&meta.length==length);free(copy);
        invalidate();assert(h264_parameter_generation!=atomic_load(&stream_generation));
    }else if(!strcmp(name,"large_video_first_frame")||!strcmp(name,"small_video_wait_bound")||!strcmp(name,"large_video_wait_bound")) {
        bool large=strcmp(name,"small_video_wait_bound")!=0;
        video_modes[0]=(video_mode_t){large?3840:640,large?2160:360,24,UVC_VS_FORMAT_MJPEG};video_count=1;
        int64_t began=clock_us;
        if(strcmp(name,"large_video_wait_bound")) {
            delayed_frame_at=clock_us+5000000;
            delayed_format=(uvc_host_stream_format_t){.h_res=3840,.v_res=2160,.fps=24,.format=UVC_VS_FORMAT_MJPEG};
        }
        esp_err_t result=wait_video_frame(1,0);
        if(!strcmp(name,"large_video_first_frame")){assert(result==ESP_OK&&clock_us-began==5000000);}
        else {assert(result==ESP_ERR_TIMEOUT&&clock_us-began==(large?10000000:3000000));}
    }else if(!strcmp(name,"video_overflow_diagnostic")||!strcmp(name,"late_video_overflow")) {
        uvc_host_stream_event_data_t ev={.type=UVC_HOST_FRAME_BUFFER_OVERFLOW};
        bool late=!strcmp(name,"late_video_overflow");
        stream_cb(&ev,(void*)(uintptr_t)(late?0:1));
        assert(frame_overflows==(late?0U:1U)&&atomic_load(&stream_overflow)==!late);
        if(!late){
            video_modes[0]=(video_mode_t){3840,2160,24,UVC_VS_FORMAT_MJPEG};video_count=1;
            assert(wait_video_frame(1,0)==ESP_ERR_INVALID_SIZE);
            ev.type=UVC_HOST_FRAME_BUFFER_UNDERFLOW;stream_cb(&ev,(void*)1);assert(frame_underflows==1&&!atomic_load(&stream_lost));
        }
    }else if(!strncmp(name,"usb_recovery_",13)) {
        if(!strcmp(name,"usb_recovery_busy")){atomic_store(&usb_recovery_busy,true);assert(camera_recover_usb(1000)==ESP_ERR_TIMEOUT);assert(!root_offs);}
        else {
            recovery_test=!strcmp(name,"usb_recovery_late_timeout")?6:!strcmp(name,"usb_recovery_enable_failure")?4:!strcmp(name,"usb_recovery_stop_failure")?5:1;
            bool absent=!strcmp(name,"usb_recovery_absent"),failed_close=!strcmp(name,"usb_recovery_drain_retry");
            bool healthy=!strcmp(name,"usb_recovery_healthy");
            atomic_store(&ready,healthy);if(healthy)maintenance_hook=1;
            atomic_store(&control_running,true);atomic_store(&video_running,true);
            usb_diagnostic.detected=!absent;device=absent?NULL:(void*)2;complete=absent||healthy;
            recovery_stream=absent?NULL:(void*)3;video_close_fail=failed_close;
            desired=(desired_t){.serial=9,.generation=1};track_pending=true;
            esp_err_t e=camera_recover_usb(800);
            assert(!desired.serial&&!track_pending&&!atomic_load(&usb_recovery_busy));
            if(failed_close||recovery_test>=4) {
                assert(e!=ESP_OK&&!root_ons&&atomic_load(&usb_resetting));
                if(recovery_test==6)assert(!complete&&transfer==&host_transfer);
                assert(camera_move(.1f,0,100)==ESP_ERR_INVALID_STATE);
                assert(camera_prepare_ota(100)==ESP_ERR_TIMEOUT);
                if(failed_close){video_close_fail=false;assert(camera_recover_usb(800)==ESP_OK&&root_ons==1);}
            } else {assert(e==ESP_OK&&root_offs==1&&root_ons==1&&!atomic_load(&usb_resetting));if(!absent)assert(info.streaming&&recovery_ticks>=2);if(healthy)assert(stops==4);}
        }
    }else if(!strcmp(name,"manual_motion")) {
        assert(camera_move(.5f,.25f,500)==ESP_OK);run_worker();assert(starts==2&&!unsafe_starts);
    }else if(!strcmp(name,"invalid_motion")) {
        assert(camera_move(NAN,0,100)==ESP_ERR_INVALID_ARG);
        assert(camera_move(1.1f,0,100)==ESP_ERR_INVALID_ARG);
        assert(camera_move(1,0,1001)==ESP_ERR_INVALID_ARG);
        ai_enabled=true;assert(camera_move(1,0,100)==ESP_ERR_INVALID_STATE);
        assert(camera_stop()==ESP_OK);
    }else if(!strcmp(name,"tracking_move")) {
        assert(camera_tracking(true)==ESP_OK);
        esp_err_t admitted=camera_move(1,0,500);run_worker();
        assert(tracks==1&&hardware_tracking&&starts==0&&!unsafe_starts);
        printf("tracking_move admission=%d; ",admitted);
    }else if(!strcmp(name,"stale_tracking")) {
        lock_hook=1;assert(camera_tracking(true)==ESP_ERR_INVALID_STATE);assert(!track_pending);
    }else if(!strcmp(name,"stale_move")) {
        lock_hook=1;assert(camera_move(1,0,500)==ESP_ERR_INVALID_STATE);assert(desired.serial==0);
    }else if(!strcmp(name,"stop_failure")) {
        assert(camera_stop()==ESP_OK);assert(camera_move(1,0,500)==ESP_OK);fail_stops=true;run_worker();
        assert(stops==4&&starts==0&&!atomic_load(&ready));
    }else if(!strcmp(name,"stop_priority")) {
        assert(camera_move(1,1,500)==ESP_OK);assert(camera_stop()==ESP_OK);run_worker();assert(stops==4&&starts==0);
    }else if(!strcmp(name,"stop_between_axes")) {
        assert(camera_move(1,1,500)==ESP_OK);stop_after_start=true;loop_limit=2;run_worker();assert(starts==1&&stops==4);
    }else if(!strcmp(name,"motion_deadline")) {
        assert(camera_move(1,1,500)==ESP_OK);expire_after_start=true;loop_limit=2;run_worker();assert(starts==1&&stops==4);
    }else if(!strcmp(name,"timeout_ownership")) {
        uint8_t data[10]={0};stall_transfer=true;assert(control(3,1,data,sizeof data)==ESP_ERR_TIMEOUT);
        assert(fault&&!complete&&!atomic_load(&ready));int previous=submits;
        assert(control(3,1,data,sizeof data)==ESP_ERR_INVALID_STATE&&submits==previous);
        // A late callback still owns valid transfer storage; no free/reuse occurred.
        transfer_cb(transfer);assert(complete);assert(control(3,1,data,sizeof data)==ESP_ERR_INVALID_STATE);
    }else if(!strcmp(name,"usb_timeout_diagnostic")) {
        uint8_t value=0;usb_diagnostic.detected=true;parameters[PARAM_BRIGHTNESS].unit=3;stall_transfer=true;
        assert(unit_control(3,2,0x86,&value,1)==ESP_ERR_TIMEOUT);
        assert(usb_diagnostic.detected&&usb_diagnostic.in_flight&&usb_diagnostic.timeouts==1);
        assert(usb_diagnostic.unit==3&&usb_diagnostic.selector==2&&usb_diagnostic.request==0x86&&usb_diagnostic.length==1);
        assert(!strcmp(usb_diagnostic.parameter,"brightness")&&!strcmp(usb_diagnostic.video_attempt,"none"));
        assert(usb_diagnostic.result==ESP_ERR_TIMEOUT&&!info.connected&&!atomic_load(&ready));
        transfer_cb(transfer);assert(!usb_diagnostic.in_flight&&usb_diagnostic.result==ESP_ERR_TIMEOUT&&fault);
    }else if(!strcmp(name,"usb_disconnect_diagnostic")) {
        usb_diagnostic.detected=true;usb_diagnostic.unit=3;usb_diagnostic.selector=2;
        usb_host_client_event_msg_t event={.event=USB_HOST_CLIENT_EVENT_DEV_GONE,.dev_gone={.dev_hdl=device}};
        client_cb(&event,NULL);assert(!usb_diagnostic.detected&&gone&&!info.connected&&usb_diagnostic.unit==3);
    }else if(!strcmp(name,"usb_stall_diagnostic")) {
        uint8_t value=0;parameters[PARAM_BRIGHTNESS].unit=3;standard_index=PARAM_BRIGHTNESS;fail_standard=true;
        assert(unit_control(3,2,0x86,&value,1)==ESP_ERR_INVALID_RESPONSE);
        assert(!usb_diagnostic.in_flight&&!usb_diagnostic.timeouts&&!fault&&atomic_load(&ready));
        assert(usb_diagnostic.result==ESP_ERR_INVALID_RESPONSE&&!strcmp(usb_diagnostic.parameter,"brightness"));
    }else if(!strcmp(name,"probe_waits_first_frame")||!strcmp(name,"probe_waits_uvc_open")||!strcmp(name,"probe_after_first_frame")) {
        parameters[PARAM_BRIGHTNESS].unit=3;probe_index=PARAM_BRIGHTNESS;standard_index=PARAM_BRIGHTNESS;
        bool live=strcmp(name,"probe_waits_first_frame")!=0;
        info.streaming=live;frame_epoch=1;frame_generation=1;frame_time=clock_us;
        atomic_store(&video_initializing,!strcmp(name,"probe_waits_uvc_open"));
        run_worker();
        assert(standard_requests[0x86]==(!strcmp(name,"probe_after_first_frame")?1U:0U));
        assert(!fault&&atomic_load(&ready));
    }else if(!strcmp(name,"probe_disabled_recovery")) {
        parameter_probe_enabled=false;parameters[PARAM_BRIGHTNESS].unit=3;probe_index=PARAM_BRIGHTNESS;standard_index=PARAM_BRIGHTNESS;
        info.streaming=true;frame_epoch=1;frame_generation=1;frame_time=clock_us;
        probe_parameter();assert(!submits&&standard_requests[0x86]==0);
        assert(camera_stop()==ESP_OK);run_worker();assert(stops==4&&standard_requests[0x86]==0);
        assert(camera_info().streaming&&atomic_load(&ready));
    }else if(!strcmp(name,"frame_ownership")) {
        uint8_t usb_bytes[]={0xff,0xd8,0xff,0xd9};
        uvc_host_frame_t frame={.data_len=sizeof usb_bytes,.data=usb_bytes,.vs_format={.h_res=640,.v_res=480,.fps=10,.format=UVC_VS_FORMAT_MJPEG}};
        assert(frame_cb(&frame,(void*)(uintptr_t)atomic_load(&epoch)));uint8_t *copy=NULL;size_t length=0;camera_info_t metadata;
        assert(camera_copy_frame(0,&copy,&length,&metadata,0)==ESP_OK&&length==sizeof usb_bytes);
        usb_bytes[0]=0;frame_cb(&frame,(void*)(uintptr_t)atomic_load(&epoch));assert(copy[0]==0xff);free(copy);
        invalidate();assert(camera_copy_frame(0,&copy,&length,&metadata,0)==ESP_ERR_TIMEOUT&&copy==NULL&&length==0);
    }else if(!strcmp(name,"frame_freshness")) {
        uint8_t usb_bytes[]={0xff,0xd8,0xff,0xd9};
        uvc_host_frame_t frame={.data_len=sizeof usb_bytes,.data=usb_bytes,.vs_format={.h_res=640,.v_res=480,.fps=10,.format=UVC_VS_FORMAT_MJPEG}};
        assert(frame_cb(&frame,(void*)(uintptr_t)atomic_load(&epoch)));assert(camera_info().streaming);
        clock_us+=1999999;assert(camera_info().streaming);
        ++clock_us;assert(!camera_info().streaming);
        uint8_t *copy=NULL;size_t length=0;camera_info_t metadata;
        assert(camera_copy_frame(0,&copy,&length,&metadata,0)==ESP_ERR_TIMEOUT&&copy==NULL);
        assert(frame_cb(&frame,(void*)(uintptr_t)atomic_load(&epoch)));assert(camera_info().streaming);
    }else if(!strcmp(name,"parameter_roundtrip")) {
        parameters[0].unit=1;probe_index=0;
        for(unsigned i=0;i<6;i++)probe_parameter();
        assert(parameters[0].ready&&parameters[0].min==0&&parameters[0].max==100&&parameters[0].step==10&&parameters[0].value==20);
        assert(camera_set_parameter(1,"zoom",25)==ESP_ERR_INVALID_ARG);
        assert(camera_set_parameter(2,"zoom",30)==ESP_ERR_INVALID_STATE);
        assert(camera_set_parameter(1,"unknown",30)==ESP_ERR_NOT_SUPPORTED);
        assert(camera_set_parameter(1,"zoom",30)==ESP_OK);
        assert(camera_move(0,-.1f,100)==ESP_ERR_TIMEOUT);
        assert(camera_tracking(true)==ESP_ERR_TIMEOUT);
        run_worker();assert(stops==8&&starts==0&&standard_writes==1&&parameters[0].value==30&&parameter_error==ESP_OK&&!atomic_load(&parameter_pending));
    }else if(!strcmp(name,"parameter_readback_mismatch")) {
        parameters[0]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=100,.step=10,.value=20};
        ignore_standard_write=true;assert(camera_set_parameter(1,"zoom",30)==ESP_OK);run_worker();
        assert(parameters[0].value==20&&parameter_error==ESP_ERR_INVALID_RESPONSE&&parameter_revision==1&&!atomic_load(&parameter_pending));
    }else if(!strcmp(name,"parameter_unsupported")) {
        parameters[0].unit=1;probe_index=0;fail_standard=true;probe_parameter();
        assert(!parameters[0].ready&&camera_set_parameter(1,"zoom",10)==ESP_ERR_NOT_SUPPORTED&&standard_writes==0);
    }else if(!strcmp(name,"video_stop_gate")) {
        video_modes[0]=(video_mode_t){640,480,24,UVC_VS_FORMAT_MJPEG};video_count=1;
        assert(camera_select_video(2,0)==ESP_ERR_INVALID_STATE);
        assert(camera_select_video(1,1)==ESP_ERR_INVALID_ARG);
        assert(camera_select_video(1,0)==ESP_OK&&!atomic_load(&video_allowed));
        assert(camera_move(1,0,100)==ESP_ERR_TIMEOUT);run_worker();assert(stops==8&&starts==0&&atomic_load(&video_allowed));
        unsigned rev=video_revision;invalidate();assert(!atomic_load(&video_pending)&&video_revision==rev+1&&video_error==ESP_ERR_INVALID_STATE);
    }else if(!strcmp(name,"video_switch")||!strcmp(name,"video_rollback_open")||!strcmp(name,"video_rollback_timeout")||!strcmp(name,"video_disconnect_pending")||!strcmp(name,"video_old_completion")||!strcmp(name,"video_rollback_failure")) {
        video_test=!strcmp(name,"video_switch")?1:!strcmp(name,"video_rollback_open")?2:!strcmp(name,"video_rollback_timeout")?3:!strcmp(name,"video_disconnect_pending")?4:!strcmp(name,"video_old_completion")?5:6;
        atomic_store(&focus_address,2);if(!setjmp(worker_exit))video_task(NULL);
        assert(stops==4);
        if(video_test!=5)assert(!atomic_load(&video_pending));
        if(video_test==1)assert(video_selected==0&&video_error==ESP_OK&&latest[2]==2&&video_complete_serial==video_request_serial&&video_complete_epoch==1&&video_complete_error==ESP_OK);
        if(video_test==2)assert(video_selected==1&&video_error==ESP_ERR_NOT_SUPPORTED&&latest[2]==3);
        if(video_test==3)assert(video_selected==1&&video_error==ESP_ERR_TIMEOUT&&latest[2]==3);
        if(video_test==4)assert(video_selected==-1&&video_error==ESP_ERR_INVALID_STATE&&!camera_info().streaming);
        if(video_test==5)assert(atomic_load(&video_pending)&&video_request_epoch==2&&video_requested==0&&video_opens==2);
        if(video_test==6)assert(video_selected==-1&&video_error==ESP_ERR_NOT_SUPPORTED&&!camera_info().streaming);
    }else if(!strcmp(name,"settings_enqueue_race")) {
        video_modes[0]=(video_mode_t){640,480,24,UVC_VS_FORMAT_MJPEG};video_count=1;enqueue_hook=1;
        run_worker();assert(atomic_load(&video_allowed)&&stops==4&&starts==0);
    }else if(!strcmp(name,"parameter_enqueue_race")) {
        parameters[0]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=100,.step=10,.value=20};enqueue_hook=2;
        run_worker();assert(stops==4&&standard_writes==1&&parameters[0].value==30);
    }else if(!strcmp(name,"settings_stop_failure")) {
        parameters[0]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=100,.step=10,.value=20};
        assert(camera_set_parameter(1,"zoom",30)==ESP_OK);fail_stops=true;run_worker();
        assert(stops==4&&standard_writes==0&&!atomic_load(&parameter_pending)&&parameter_revision==1&&parameter_error!=ESP_OK);
    }else if(!strcmp(name,"parameter_unknown_readback")) {
        parameters[0]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=100,.step=10,.value=20};
        assert(camera_set_parameter(1,"zoom",30)==ESP_OK);fail_standard_read=true;run_worker();
        assert(standard_value==30&&!parameters[0].ready&&parameter_error!=ESP_OK&&!atomic_load(&parameter_pending));
        fail_standard_read=false;for(unsigned i=0;i<6;i++)probe_parameter();assert(parameters[0].ready&&parameters[0].value==30);
    }else if(!strcmp(name,"late_frame_fence")||!strcmp(name,"frame_commit_race")) {
        uint8_t b[]={0xff,0xd8,1,0xff,0xd9};uvc_host_frame_t f={.data=b,.data_len=sizeof b,.vs_format={640,480,24,UVC_VS_FORMAT_MJPEG}};
        if(!strcmp(name,"frame_commit_race"))frame_hook=1;else invalidate();
        assert(frame_cb(&f,(void*)1));assert(!camera_info().streaming);
        uint8_t *copy=NULL;size_t size=0;camera_info_t meta;assert(camera_copy_frame(0,&copy,&size,&meta,0)==ESP_ERR_TIMEOUT&&copy==NULL);
        info.connected=true;atomic_store(&ready,true);atomic_store(&stream_epoch,atomic_load(&epoch));atomic_store(&stream_lost,false);
        unsigned token=atomic_fetch_add(&stream_generation,1)+1;assert(frame_cb(&f,(void*)(uintptr_t)token));unsigned seq=info.sequence;
        assert(frame_cb(&f,(void*)1));assert(info.sequence==seq&&camera_info().streaming);
        uvc_host_stream_event_data_t old={.type=UVC_HOST_TRANSFER_ERROR};stream_cb(&old,(void*)1);assert(!atomic_load(&stream_lost));
        atomic_fetch_add(&stream_generation,1);assert(frame_cb(&f,(void*)(uintptr_t)token));assert(info.sequence==seq);
    }else if(!strcmp(name,"stream_event_commit_race")) {
        stream_hook=1;uvc_host_stream_event_data_t old={.type=UVC_HOST_DEVICE_DISCONNECTED};stream_cb(&old,(void*)1);
        assert(atomic_load(&stream_generation)==2&&video_count==1&&video_selected==0&&info.streaming&&!atomic_load(&stream_lost));
    }else if(!strcmp(name,"initial_attach_epoch")) {
        video_test=7;atomic_store(&focus_address,2);if(!setjmp(worker_exit))video_task(NULL);
        assert(atomic_load(&epoch)==2&&atomic_load(&focus_address)==3&&video_count==0&&video_selected==-1&&video_opens==0&&!info.streaming&&!atomic_load(&video_initializing));
    }else if(!strcmp(name,"video_fps_mismatch")) {
        video_modes[0]=(video_mode_t){640,480,24,UVC_VS_FORMAT_MJPEG};video_count=1;
        uint8_t b[]={0xff,0xd8,0xff,0xd9};uvc_host_frame_t f={.data=b,.data_len=sizeof b,.vs_format={640,480,12,UVC_VS_FORMAT_MJPEG}};
        assert(frame_cb(&f,(void*)1));assert(wait_video_frame(1,0)==ESP_ERR_TIMEOUT);
        f.vs_format.fps=24.4f;assert(frame_cb(&f,(void*)1));assert(wait_video_frame(1,0)==ESP_ERR_TIMEOUT);
        f.vs_format.fps=24.00001f;assert(frame_cb(&f,(void*)1));assert(wait_video_frame(1,0)==ESP_OK);
    }else if(!strcmp(name,"video_modes_and_deadline")) {
        uvc_host_frame_info_t list={.format=UVC_VS_FORMAT_MJPEG,.h_res=640,.v_res=480,.interval_type=3,.interval={416666,833333,416666}};
        assert(cache_modes(&list,1,1)==1&&video_count==2);
        int64_t began=clock_us;assert(wait_video_frame(1,0)==ESP_ERR_TIMEOUT&&clock_us-began>=3000000&&clock_us-began<3020000);
        assert(camera_parameter_decode((const uint8_t[]){0xff,0xff},true)==-1);
        const uint8_t descriptor[]={9,4,0,0,0,14,1,0,0,18,0x24,2,1,1,2,0,0,0,0,0,0,0,0,3,0x3a,6,2,12,0x24,5,3,1,0,0,2,0xdf,0xf5,0,0};
        uint8_t units[PARAM_COUNT];camera_parameter_units(descriptor,sizeof descriptor,0,units);
        assert(units[0]==1&&units[1]==3&&units[2]==3&&units[3]==3&&units[4]==3);
    }else if(!strcmp(name,"parameter_uint32")) {
        standard_index=PARAM_EXPOSURE;standard_value=3000000000LL;standard_min=1;standard_max=4294967295LL;standard_step=1;
        parameters[PARAM_EXPOSURE].unit=1;probe_index=PARAM_EXPOSURE;
        for(unsigned i=0;i<6;i++)probe_parameter();
        assert(parameters[PARAM_EXPOSURE].ready&&parameters[PARAM_EXPOSURE].max==4294967295LL&&parameters[PARAM_EXPOSURE].value==3000000000LL);
        assert(camera_set_parameter(1,"exposure",4294967295LL)==ESP_OK);apply_parameter();
        assert(parameter_error==ESP_OK&&standard_value==4294967295LL&&parameters[PARAM_EXPOSURE].value==4294967295LL);
        assert(camera_set_parameter(1,"exposure",4294967296LL)==ESP_ERR_INVALID_ARG);
    }else if(!strcmp(name,"parameter_bool")) {
        standard_index=PARAM_AUTOFOCUS;standard_value=1;parameters[PARAM_AUTOFOCUS].unit=1;probe_index=PARAM_AUTOFOCUS;
        for(unsigned i=0;i<3;i++)probe_parameter();
        assert(parameters[PARAM_AUTOFOCUS].ready&&parameters[PARAM_AUTOFOCUS].choices==3);
        assert(!standard_requests[0x82]&&!standard_requests[0x83]&&!standard_requests[0x84]);
        assert(camera_set_parameter(1,"autofocus",2)==ESP_ERR_INVALID_ARG);
        assert(camera_set_parameter(1,"autofocus",0)==ESP_OK);apply_parameter();assert(standard_value==0&&parameter_error==ESP_OK);
    }else if(!strcmp(name,"parameter_ae_modes")) {
        standard_index=PARAM_EXPOSURE_MODE;standard_value=2;standard_mask=3;parameters[PARAM_EXPOSURE_MODE].unit=1;probe_index=PARAM_EXPOSURE_MODE;
        for(unsigned i=0;i<4;i++)probe_parameter();
        assert(parameters[PARAM_EXPOSURE_MODE].ready&&parameters[PARAM_EXPOSURE_MODE].choices==((1U<<1)|(1U<<2)));
        assert(!standard_requests[0x82]&&!standard_requests[0x83]);
        assert(camera_set_parameter(1,"exposure_mode",3)==ESP_ERR_INVALID_ARG);
        assert(camera_set_parameter(1,"exposure_mode",4)==ESP_ERR_INVALID_ARG);
        assert(camera_set_parameter(1,"exposure_mode",1)==ESP_OK);apply_parameter();assert(parameter_error==ESP_OK&&standard_value==1);
    }else if(!strcmp(name,"parameter_auto_dependency")) {
        parameters[PARAM_FOCUS]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=100,.step=1,.value=20};
        parameters[PARAM_AUTOFOCUS]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=1,.step=1,.value=1,.choices=3};
        assert(camera_set_parameter(1,"focus",30)==ESP_ERR_INVALID_STATE);
        parameters[PARAM_AUTOFOCUS].ready=false;assert(camera_set_parameter(1,"focus",30)==ESP_ERR_INVALID_STATE);
        parameters[PARAM_AUTOFOCUS].ready=true;parameters[PARAM_AUTOFOCUS].value=0;assert(camera_set_parameter(1,"focus",30)==ESP_OK);
        standard_index=PARAM_FOCUS;apply_parameter();assert(standard_value==30);
    }else if(!strcmp(name,"parameter_confirmed")||!strcmp(name,"parameter_confirmation_overtaken")||!strcmp(name,"parameter_confirmation_epoch")) {
        parameters[0]=(camera_parameter_t){.unit=1,.ready=true,.min=0,.max=100,.step=10,.value=20};
        wait_hook=!strcmp(name,"parameter_confirmed")?1:!strcmp(name,"parameter_confirmation_overtaken")?2:3;
        esp_err_t e=camera_apply_parameter_confirmed(1,"zoom",30,500);
        assert(e==(!strcmp(name,"parameter_confirmed")?ESP_OK:ESP_ERR_INVALID_STATE));
    }else if(!strcmp(name,"maintenance_success")||!strcmp(name,"maintenance_stop_failure")||!strcmp(name,"maintenance_video_timeout")||!strcmp(name,"maintenance_video_failure")) {
        atomic_store(&control_running,true);atomic_store(&video_running,true);
        assert(camera_move(1,0,100)==ESP_OK);
        fail_stops=!strcmp(name,"maintenance_stop_failure");video_close_fail=!strcmp(name,"maintenance_video_failure");
        maintenance_hook=!strcmp(name,"maintenance_video_timeout")?2:1;
        esp_err_t e=camera_prepare_ota(100);
        if(!strcmp(name,"maintenance_success")) {
            assert(e==ESP_OK&&atomic_load(&maintenance)&&stops==4&&video_closes==1);
            assert(camera_move(1,0,100)==ESP_ERR_INVALID_STATE&&camera_tracking(true)==ESP_ERR_INVALID_STATE);
            camera_resume_after_ota();assert(!atomic_load(&maintenance)&&!desired.serial&&!track_pending);
        }else if(!strcmp(name,"maintenance_video_timeout")) {
            assert(e==ESP_ERR_TIMEOUT&&atomic_load(&maintenance));
            assert(camera_move(1,0,100)==ESP_ERR_INVALID_STATE);
            uvc_host_stream_hdl_t stream=(void*)1;maintenance_close_video(&stream);
            assert(!atomic_load(&maintenance));maintenance_restore_control();
        }else assert(e!=ESP_OK&&!atomic_load(&maintenance));
        assert(!starts&&!standard_writes);
    }else if(!strcmp(name,"maintenance_no_camera")) {
        device=NULL;info.connected=false;atomic_store(&ready,false);
        assert(camera_prepare_ota(100)==ESP_OK&&atomic_load(&maintenance));assert(!submits);camera_resume_after_ota();
    }else if(!strcmp(name,"video_confirmed_save")||!strcmp(name,"video_confirmed_save_failure")||!strcmp(name,"video_confirmed_failure")) {
        video_modes[0]=(video_mode_t){1280,720,23.976f,UVC_VS_FORMAT_H264};video_count=1;
        wait_hook=!strcmp(name,"video_confirmed_failure")?5:4;preference_save_fail=!strcmp(name,"video_confirmed_save_failure");
        esp_err_t e=camera_select_video_confirmed(1,0,500);
        if(!strcmp(name,"video_confirmed_failure"))assert(e==ESP_ERR_NOT_SUPPORTED&&!preference_saves);
        else {assert(e==(preference_save_fail?ESP_ERR_INVALID_STATE:ESP_OK)&&preference_saves==1);assert(saved_preference.codec==CAM_H264&&saved_preference.width==1280&&saved_preference.height==720&&saved_preference.fps_milli==23976);}
    }else if(!strcmp(name,"video_persist_reservation")||!strcmp(name,"video_persist_maintenance")||!strcmp(name,"video_persist_disconnect")) {
        video_modes[0]=(video_mode_t){1280,720,24,UVC_VS_FORMAT_H264};video_modes[1]=(video_mode_t){640,480,10,UVC_VS_FORMAT_MJPEG};video_count=2;
        preference_hook=!strcmp(name,"video_persist_reservation")?1:!strcmp(name,"video_persist_maintenance")?2:3;wait_hook=4;
        esp_err_t e=camera_select_video_confirmed(1,0,500);
        assert(e==(!strcmp(name,"video_persist_reservation")?ESP_OK:ESP_ERR_INVALID_STATE));
        assert(preference_saves==1&&saved_preference.width==1280);
        if(!strcmp(name,"video_persist_reservation")){assert(camera_select_video(1,1)==ESP_OK);finish_video_request(1,video_request_serial,1,ESP_OK);assert(preference_saves==1);}
    }else if(!strcmp(name,"video_persist_stale_skip")) {
        video_modes[0]=(video_mode_t){1280,720,24,UVC_VS_FORMAT_H264};video_count=1;unsigned serial;
        assert(submit_video(1,0,true,&serial)==ESP_OK);atomic_store(&maintenance,true);
        finish_video_request(1,serial,0,ESP_OK);assert(!preference_saves&&video_complete_error==ESP_ERR_INVALID_STATE);
    }else if(!strcmp(name,"maintenance_tracking")||!strcmp(name,"maintenance_tracking_readback")) {
        hardware_tracking=true;ai_enabled=true;atomic_store(&control_running,true);maintenance_hook=1;
        ignore_tracking_write=!strcmp(name,"maintenance_tracking_readback");
        esp_err_t e=camera_prepare_ota(100);
        if(ignore_tracking_write)assert(e==ESP_ERR_INVALID_RESPONSE&&!atomic_load(&maintenance));
        else {assert(e==ESP_OK&&!hardware_tracking&&atomic_load(&maintenance));camera_resume_after_ota();}
        assert(stops==4&&atomic_load(&maintenance_restore_pending));
        assert(camera_move(1,0,100)==ESP_ERR_INVALID_STATE);
        maintenance_restore_control();assert(hardware_tracking&&ai_enabled&&!atomic_load(&maintenance_restore_pending)&&tracks==2);
        assert(!desired.serial);
    }else if(!strcmp(name,"maintenance_frame_fence")) {
        uint8_t b[]={0xff,0xd8,0xff,0xd9};uvc_host_frame_t f={.data=b,.data_len=sizeof b,.vs_format={640,480,24,UVC_VS_FORMAT_MJPEG}};
        assert(frame_cb(&f,(void*)1));unsigned old_sequence=info.sequence;
        atomic_store(&maintenance,true);assert(frame_cb(&f,(void*)1));assert(info.sequence==old_sequence);
        uvc_host_stream_hdl_t stream=(void*)1;maintenance_close_video(&stream);assert(!camera_info().streaming);
        atomic_store(&maintenance,false);assert(frame_cb(&f,(void*)1));assert(!camera_info().streaming&&info.sequence==old_sequence);
    }else if(!strcmp(name,"parameter_hue")||!strcmp(name,"parameter_power_line")) {
        standard_index=!strcmp(name,"parameter_hue")?PARAM_HUE:PARAM_POWER_LINE;
        standard_min=standard_index==PARAM_HUE?-180:0;standard_max=standard_index==PARAM_HUE?180:3;standard_step=1;standard_value=standard_index==PARAM_HUE?-20:2;
        parameters[standard_index].unit=3;probe_index=standard_index;for(unsigned i=0;i<6;i++)probe_parameter();
        assert(parameters[standard_index].ready);
        if(standard_index==PARAM_HUE)assert(parameters[standard_index].min==-180&&parameters[standard_index].value==-20);
        else {assert(parameters[standard_index].choices==15);assert(camera_set_parameter(1,"power_line",4)==ESP_ERR_INVALID_ARG);}
        assert(camera_set_parameter(1,camera_parameter_specs[standard_index].id,0)==ESP_OK);apply_parameter();assert(parameter_error==ESP_OK&&standard_value==0);
    }else if(!strcmp(name,"video_preference_restore")) {
        preference_loaded=true;saved_preference=(camera_video_preference_t){CAM_JPEG,640,480,24000};
        uvc_host_frame_info_t list={.format=UVC_VS_FORMAT_MJPEG,.h_res=640,.v_res=480,.interval_type=2,.interval={416666,833333}};
        assert(cache_modes(&list,1,1)==0);
        saved_preference.width=3840;assert(cache_modes(&list,1,1)==1);
    }else assert(!"unknown test");
    printf("%s PASS (starts=%d stops=%d tracks=%d)\n",name,starts,stops,tracks);return 0;
}
