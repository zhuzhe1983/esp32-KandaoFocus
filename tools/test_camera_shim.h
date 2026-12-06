#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
typedef int esp_err_t;
enum {ESP_OK=0,ESP_ERR_INVALID_ARG=1,ESP_ERR_INVALID_STATE,ESP_ERR_NO_MEM,ESP_ERR_TIMEOUT,ESP_ERR_NOT_SUPPORTED,ESP_ERR_INVALID_RESPONSE,ESP_ERR_INVALID_SIZE};
#define ESP_ERROR_CHECK(x) assert((x)==ESP_OK)
const char *esp_err_to_name(esp_err_t);
typedef struct cJSON {int dummy;} cJSON;
cJSON *cJSON_CreateObject(void);
cJSON *cJSON_CreateArray(void);
void cJSON_Delete(cJSON*);
void cJSON_AddItemToObject(cJSON*,const char*,cJSON*);
void cJSON_AddItemToArray(cJSON*,cJSON*);
void cJSON_AddBoolToObject(cJSON*,const char*,bool);
void cJSON_AddNullToObject(cJSON*,const char*);
void cJSON_AddNumberToObject(cJSON*,const char*,double);
void cJSON_AddStringToObject(cJSON*,const char*,const char*);
typedef void *httpd_handle_t;
typedef struct httpd_req httpd_req_t;
typedef void *SemaphoreHandle_t;
typedef void *QueueHandle_t;
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
#define configASSERT(x) assert(x)
#define tskNO_AFFINITY -1
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t,unsigned);
int xSemaphoreGive(SemaphoreHandle_t);
QueueHandle_t xQueueCreate(unsigned,size_t);
int xQueueReset(QueueHandle_t);
int xQueueOverwrite(QueueHandle_t,const void*);
int xQueueReceive(QueueHandle_t,void*,unsigned);
void vTaskDelay(unsigned);
int xTaskCreate(void (*)(void*),const char*,unsigned,void*,unsigned,void*);
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_INTR_FLAG_LOWMED 1
void *heap_caps_malloc(size_t,unsigned);
void *heap_caps_calloc(size_t,size_t,unsigned);
#define ESP_LOGE(tag,...) ((void)(tag))
#define ESP_LOGI(tag,...) ((void)(tag))
int64_t esp_timer_get_time(void);
#define CONFIG_KANDAO_MAX_FRAME 4096
#define CONFIG_UVC_INTERVAL_ARRAY_SIZE 8
#define CONFIG_KANDAO_FPS 10
#define CONFIG_KANDAO_WIDTH 640
#define CONFIG_KANDAO_HEIGHT 480
#define CONFIG_KANDAO_VBUS_GPIO -1
#define CONFIG_KANDAO_VBUS_ACTIVE_HIGH 1
#define GPIO_MODE_OUTPUT 1
typedef struct {uint64_t pin_bit_mask;int mode;} gpio_config_t;
esp_err_t gpio_config(const gpio_config_t*);
int gpio_set_level(int,int);
typedef void *usb_host_client_handle_t;
typedef void *usb_device_handle_t;
typedef struct usb_transfer {uint8_t *data_buffer;size_t data_buffer_size;usb_device_handle_t device_handle;unsigned bEndpointAddress;int num_bytes;void (*callback)(struct usb_transfer*);int status,actual_num_bytes;} usb_transfer_t;
#define USB_TRANSFER_STATUS_COMPLETED 0
#define USB_TRANSFER_STATUS_ERROR 1
#define USB_HOST_CLIENT_EVENT_NEW_DEV 1
#define USB_HOST_CLIENT_EVENT_DEV_GONE 2
#define USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS 1
typedef struct {int event;struct {uint8_t address;} new_dev;struct {usb_device_handle_t dev_hdl;} dev_gone;} usb_host_client_event_msg_t;
typedef struct {uint16_t idVendor,idProduct;uint8_t bMaxPacketSize0;} usb_device_desc_t;
typedef struct {uint16_t wTotalLength;} usb_config_desc_t;
typedef struct {bool skip_phy_setup;int intr_flags;} usb_host_config_t;
typedef struct {bool is_synchronous;unsigned max_num_event_msg;struct {void (*client_event_callback)(const usb_host_client_event_msg_t*,void*);} async;} usb_host_client_config_t;
esp_err_t usb_host_transfer_submit_control(usb_host_client_handle_t,usb_transfer_t*);
esp_err_t usb_host_client_handle_events(usb_host_client_handle_t,unsigned);
esp_err_t usb_host_device_open(usb_host_client_handle_t,uint8_t,usb_device_handle_t*);
esp_err_t usb_host_device_close(usb_host_client_handle_t,usb_device_handle_t);
esp_err_t usb_host_get_device_descriptor(usb_device_handle_t,const usb_device_desc_t**);
esp_err_t usb_host_get_active_config_descriptor(usb_device_handle_t,const usb_config_desc_t**);
esp_err_t usb_host_lib_handle_events(unsigned,uint32_t*);
esp_err_t usb_host_device_free_all(void);
typedef struct {unsigned num_devices;} usb_host_lib_info_t;
esp_err_t usb_host_lib_info(usb_host_lib_info_t*);
esp_err_t usb_host_lib_set_root_port_power(bool);
esp_err_t usb_host_install(const usb_host_config_t*);
esp_err_t usb_host_transfer_alloc(size_t,int,usb_transfer_t**);
esp_err_t usb_host_client_register(const usb_host_client_config_t*,usb_host_client_handle_t*);
enum uvc_host_stream_format {UVC_VS_FORMAT_MJPEG=1,UVC_VS_FORMAT_H264=2};
typedef void *uvc_host_stream_hdl_t;
typedef struct {unsigned h_res,v_res;float fps;enum uvc_host_stream_format format;} uvc_host_stream_format_t;
typedef struct {size_t data_len;uint8_t *data;uvc_host_stream_format_t vs_format;} uvc_host_frame_t;
typedef struct {int type;} uvc_host_stream_event_data_t;
enum {UVC_HOST_DEVICE_DISCONNECTED=1,UVC_HOST_TRANSFER_ERROR,UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED,UVC_HOST_FRAME_BUFFER_OVERFLOW,UVC_HOST_FRAME_BUFFER_UNDERFLOW};
typedef struct {int type;struct {unsigned uvc_stream_index;uint8_t dev_addr;size_t frame_info_num;} device_connected;} uvc_host_driver_event_data_t;
typedef struct {unsigned interval_type;uint32_t interval[8],interval_min,interval_max,interval_step,default_interval;enum uvc_host_stream_format format;unsigned h_res,v_res;} uvc_host_frame_info_t;
typedef struct {void (*event_cb)(const uvc_host_stream_event_data_t*,void*);bool (*frame_cb)(const uvc_host_frame_t*,void*);void *user_ctx;struct {uint8_t dev_addr;uint16_t vid,pid;unsigned uvc_stream_index;} usb;uvc_host_stream_format_t vs_format;struct {unsigned number_of_frame_buffers,frame_size,frame_heap_caps,number_of_urbs,urb_size;} advanced;} uvc_host_stream_config_t;
typedef struct {unsigned driver_task_stack_size,driver_task_priority;int xCoreID;bool create_background_task;void (*event_cb)(const uvc_host_driver_event_data_t*,void*);} uvc_host_driver_config_t;
esp_err_t uvc_host_stream_stop(uvc_host_stream_hdl_t);
esp_err_t uvc_host_stream_close(uvc_host_stream_hdl_t);
esp_err_t uvc_host_get_frame_list(uint8_t,unsigned,uvc_host_frame_info_t(*)[],size_t*);
esp_err_t uvc_host_stream_open(const uvc_host_stream_config_t*,unsigned,uvc_host_stream_hdl_t*);
esp_err_t uvc_host_stream_start(uvc_host_stream_hdl_t);
esp_err_t uvc_host_install(const uvc_host_driver_config_t*);
