#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE 259
#define ESP_ERR_NO_MEM 257
#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define pdPASS 1
#define pdMS_TO_TICKS(n) (n)
#define HTTPD_RESP_USE_STRLEN ((size_t)-1)
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
#define HTTPD_SOCK_ERR_TIMEOUT -3
#define HTTP_GET 0
#define HTTP_POST 1
typedef void *httpd_handle_t;
typedef struct {size_t content_len;void *handle;const char *origin,*host,*header,*type,*site;} httpd_req_t;
typedef struct {const char *uri;int method;esp_err_t (*handler)(httpd_req_t*);} httpd_uri_t;
typedef struct {char version[32],project_name[32];uint32_t secure_version;} esp_app_desc_t;
typedef struct {unsigned chip_id;} esp_image_header_t;
typedef struct {unsigned revision;} esp_chip_info_t;
typedef struct {unsigned type,subtype,address,size;char label[17];} esp_partition_t;
typedef struct {unsigned offset,size;} esp_partition_pos_t;
typedef struct {unsigned image_len;} esp_image_metadata_t;
typedef unsigned esp_ota_handle_t;
typedef enum {ESP_OTA_IMG_VALID=2,ESP_OTA_IMG_PENDING_VERIFY=1} esp_ota_img_states_t;
#define ESP_PARTITION_TYPE_APP 0
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_APP_OTA_0 16
#define ESP_PARTITION_SUBTYPE_APP_OTA_1 17
#define ESP_PARTITION_SUBTYPE_APP_OTA_15 31
#define ESP_PARTITION_SUBTYPE_DATA_OTA 0
#define ESP_IMAGE_VERIFY 0
typedef enum {DEVICE_MAINTENANCE_OTA=1,DEVICE_MAINTENANCE_REBOOT=2} device_maintenance_t;
static esp_partition_t factory={0,0,0x10000,0x200000,"factory"}, slot0={0,16,0x220000,0x200000,"ota_0"},slot1={0,17,0x420000,0x200000,"ota_1"},otadata={1,0,0x210000,0x2000,"otadata"};
static const esp_partition_t *run_part,*boot_part,*next_part;
static esp_app_desc_t app_desc;
static int status_code,completed,closed,begins,writes,ends,aborts,boot_sets,pauses,resumes,restarts,marks,rollbacks,read_calls;
static int recovery_mode,recoveries;
static int fail_begin,fail_write,fail_end,fail_verify,fail_boot,fail_prepare,fail_task,fail_async,fail_read,fail_routes,fail_state,fail_mark;
static bool layout_ok,web_ready,net_ready,onvif_ready,device_ready,pending_boot,gateheld;
static device_maintenance_t gateowner;
static int64_t now_us,network_ready_after;
static uint8_t image[1024];static size_t image_size,read_pos,read_limit,verified_length;
static char response[2048];
static void (*queued_task)(void*);static void *queued_arg;
static const char *header_value(httpd_req_t *r,const char *name){
 if(!strcmp(name,"X-Focus-OTA"))return r->header;if(!strcmp(name,"Origin"))return r->origin;if(!strcmp(name,"Host"))return r->host;if(!strcmp(name,"Content-Type"))return r->type;if(!strcmp(name,"Sec-Fetch-Site"))return r->site;return NULL;
}
static size_t httpd_req_get_hdr_value_len(httpd_req_t*r,const char*k){const char*v=header_value(r,k);return v?strlen(v):0;}
static esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*r,const char*k,char*out,size_t n){const char*v=header_value(r,k);if(!v||strlen(v)>=n)return ESP_FAIL;strcpy(out,v);return ESP_OK;}
static int httpd_req_recv(httpd_req_t*r,char*out,size_t n){(void)r;read_calls++;now_us+=1000;if(read_pos>=read_limit)return HTTPD_SOCK_ERR_TIMEOUT;if(n>7)n=7;if(n>read_limit-read_pos)n=read_limit-read_pos;memcpy(out,image+read_pos,n);read_pos+=n;return(int)n;}
static esp_err_t httpd_resp_set_status(httpd_req_t*r,const char*s){(void)r;status_code=atoi(s);return ESP_OK;}
static esp_err_t httpd_resp_set_type(httpd_req_t*r,const char*s){(void)r;(void)s;return ESP_OK;}
static esp_err_t httpd_resp_set_hdr(httpd_req_t*r,const char*k,const char*v){(void)r;(void)k;(void)v;return ESP_OK;}
static esp_err_t httpd_resp_send(httpd_req_t*r,const char*s,size_t n){(void)r;if(n==HTTPD_RESP_USE_STRLEN)n=strlen(s);assert(n<sizeof(response));memcpy(response,s,n);response[n]=0;return ESP_OK;}
static esp_err_t httpd_resp_send_err(httpd_req_t*r,int n,const char*s){status_code=n;return httpd_resp_send(r,s,strlen(s));}
static int httpd_req_to_sockfd(httpd_req_t*r){(void)r;return -1;}
static esp_err_t httpd_sess_trigger_close(httpd_handle_t h,int fd){(void)h;(void)fd;closed++;return ESP_OK;}
static esp_err_t httpd_req_async_handler_begin(httpd_req_t*r,httpd_req_t**a){if(fail_async)return ESP_FAIL;*a=r;return ESP_OK;}
static esp_err_t httpd_req_async_handler_complete(httpd_req_t*r){(void)r;completed++;return ESP_OK;}
static esp_err_t httpd_register_uri_handler(httpd_handle_t h,const httpd_uri_t*u){(void)h;(void)u;return fail_routes?ESP_FAIL:ESP_OK;}
static const esp_app_desc_t *esp_app_get_description(void){return &app_desc;}
static const esp_partition_t *esp_ota_get_running_partition(void){return run_part;}
static const esp_partition_t *esp_ota_get_boot_partition(void){return boot_part;}
static const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t*p){(void)p;return next_part;}
static const esp_partition_t *esp_partition_find_first(unsigned type,unsigned sub,const char*l){(void)l;if(!layout_ok)return NULL;if(type==1)return &otadata;return sub==16?&slot0:&slot1;}
static esp_err_t esp_partition_read(const esp_partition_t*p,size_t off,void*out,size_t n){assert(p==run_part&&off==0&&n==sizeof(esp_image_header_t));((esp_image_header_t*)out)->chip_id=18;return fail_read?ESP_FAIL:ESP_OK;}
static void esp_chip_info(esp_chip_info_t*c){c->revision=103;}
static esp_err_t camera_prepare_ota(unsigned n){assert(n==4000);pauses++;return fail_prepare?ESP_FAIL:ESP_OK;}
static esp_err_t camera_recover_usb(unsigned n){assert(n==10000);recoveries++;if(recovery_mode==1)fail_prepare=0;return recovery_mode?ESP_OK:ESP_FAIL;}
static void camera_resume_after_ota(void){resumes++;}
static esp_err_t esp_ota_begin(const esp_partition_t*p,size_t n,esp_ota_handle_t*h){assert(p!=run_part&&p==next_part&&n<=p->size);begins++;*h=4;return fail_begin?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_write(esp_ota_handle_t h,const void*p,size_t n){assert(h==4&&p&&n);writes++;return fail_write?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_end(esp_ota_handle_t h){assert(h==4);ends++;return fail_end?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_abort(esp_ota_handle_t h){assert(h==4);aborts++;return ESP_OK;}
static esp_err_t esp_image_verify(int mode,const esp_partition_pos_t*p,esp_image_metadata_t*m){(void)mode;assert(p->offset==next_part->address);m->image_len=(unsigned)verified_length;return fail_verify?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_set_boot_partition(const esp_partition_t*p){boot_sets++;if(fail_boot)return ESP_FAIL;boot_part=p;return ESP_OK;}
static bool device_maintenance_acquire(device_maintenance_t owner){if(gateheld)return false;gateheld=true;gateowner=owner;return true;}
static void device_maintenance_release(device_maintenance_t owner){assert(gateheld&&owner==gateowner);gateheld=false;}
static int64_t esp_timer_get_time(void){return now_us;}
static int xTaskCreate(void(*fn)(void*),const char*name,unsigned stack,void*arg,unsigned priority,void*handle){(void)name;(void)stack;(void)priority;(void)handle;if(fail_task)return 0;assert(!queued_task);queued_task=fn;queued_arg=arg;return pdPASS;}
static void vTaskDelete(void*p){(void)p;}
static void vTaskDelay(unsigned ms){now_us+=(int64_t)ms*1000;if(network_ready_after&&now_us>=network_ready_after)net_ready=true;}
static void esp_restart(void){restarts++;}
static bool web_is_ready(void){return web_ready;}
static bool network_is_ready(void){return net_ready;}
static bool onvif_is_ready(void){return onvif_ready;}
static bool device_is_ready(void){return device_ready;}
static esp_err_t esp_ota_get_state_partition(const esp_partition_t*p,esp_ota_img_states_t*s){(void)p;*s=pending_boot?ESP_OTA_IMG_PENDING_VERIFY:ESP_OTA_IMG_VALID;return fail_state?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_mark_app_valid_cancel_rollback(void){marks++;return fail_mark?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void){rollbacks++;return ESP_OK;}
static void run_queued(void){assert(queued_task);void(*fn)(void*)=queued_task;void*a=queued_arg;queued_task=NULL;queued_arg=NULL;fn(a);}
