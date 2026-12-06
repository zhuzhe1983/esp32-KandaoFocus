#!/usr/bin/env python3
"""Run production device.c against native NVS/netif/SNTP/task mocks with sanitizers.

No network, device clock or board is touched. cJSON comes from the project's
downloaded IDF component (run the normal IDF dependency resolution first).
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CJSON = ROOT / "managed_components/espressif__cjson/cJSON"
SHIM = r'''
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <sys/time.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_INVALID_ARG 2
#define ESP_ERR_INVALID_STATE 3
#define ESP_ERR_TIMEOUT 4
#define ESP_ERR_NO_MEM 5
#define ESP_ERR_INVALID_SIZE 6
#define ESP_ERR_NOT_SUPPORTED 7
#define ESP_ERR_INVALID_RESPONSE 8
#define ESP_ERR_NVS_NOT_FOUND 9
#define ESP_LOGW(tag,...) ((void)(tag))
#define ESP_LOGI(tag,...) ((void)(tag))
const char *esp_err_to_name(esp_err_t);
typedef void *httpd_handle_t;
typedef struct httpd_req httpd_req_t;
typedef unsigned TickType_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdMS_TO_TICKS(n) (n)
typedef void *SemaphoreHandle_t;
typedef void *TaskHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t,unsigned);
int xSemaphoreGive(SemaphoreHandle_t);
int xTaskCreate(void (*)(void*),const char*,unsigned,void*,unsigned,TaskHandle_t*);
void xTaskNotifyGive(TaskHandle_t);
unsigned ulTaskNotifyTake(int,unsigned);
void vTaskDelay(unsigned);
void esp_restart(void) __attribute__((noreturn));
typedef struct {char hostname[64];bool up;uint32_t address;} esp_netif_t;
typedef struct {struct {uint32_t addr;}ip,netmask,gw;} esp_netif_ip_info_t;
esp_netif_t *esp_netif_get_handle_from_ifkey(const char*);
esp_err_t esp_netif_set_hostname(esp_netif_t*,const char*);
esp_err_t esp_netif_get_hostname(esp_netif_t*,const char**);
bool esp_netif_is_netif_up(esp_netif_t*);
esp_err_t esp_netif_get_ip_info(esp_netif_t*,esp_netif_ip_info_t*);
typedef struct {bool start,wait_for_sync;void(*sync_cb)(struct timeval*);const char *servers[1];} esp_sntp_config_t;
#define ESP_NETIF_SNTP_DEFAULT_CONFIG(server) {.start=true,.wait_for_sync=true,.servers={server}}
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t*);
esp_err_t esp_netif_sntp_start(void);
void esp_netif_sntp_deinit(void);
typedef unsigned nvs_handle_t;
#define NVS_READWRITE 1
esp_err_t nvs_open(const char*,int,nvs_handle_t*);
esp_err_t nvs_get_blob(nvs_handle_t,const char*,void*,size_t*);
esp_err_t nvs_set_blob(nvs_handle_t,const char*,const void*,size_t);
esp_err_t nvs_commit(nvs_handle_t);
void nvs_close(nvs_handle_t);
time_t device_test_time(time_t*);
int device_test_gettimeofday(struct timeval*,void*);
int device_test_settimeofday(const struct timeval*,const void*);
#define time device_test_time
#define gettimeofday device_test_gettimeofday
#define settimeofday device_test_settimeofday
'''
HARNESS = r'''
#include "shim.h"
#include "device.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
static const char *nvspath;
static uint8_t staged[1024];static size_t staged_size;
static int commit_failure,open_failure,hostname_failure,init_failure,start_failure,time_failure;
static int commit_count,mutex_locked,notify_count,notify_calls,phase,restarted,prepare_error;
static int client_initialized,client_running,client_starts;
static char actual_server[254];
static esp_netif_t ap,sta;
static void (*sync_callback)(struct timeval*),(*worker_function)(void*);
static void *worker_argument;
static jmp_buf worker_exit;
static time_t clock_value;
const char *esp_err_to_name(esp_err_t error){switch(error){case ESP_OK:return "ESP_OK";case ESP_FAIL:return "ESP_FAIL";case ESP_ERR_NO_MEM:return "ESP_ERR_NO_MEM";default:return "ESP_ERROR";}}
void network_identity(char *out,size_t cap){snprintf(out,cap,"abc123");}
SemaphoreHandle_t xSemaphoreCreateMutex(void){return (void*)1;}
int xSemaphoreTake(SemaphoreHandle_t handle,unsigned wait){assert(handle==(void*)1&&wait==100);assert(!mutex_locked);mutex_locked=1;return pdTRUE;}
int xSemaphoreGive(SemaphoreHandle_t handle){assert(handle==(void*)1&&mutex_locked);mutex_locked=0;return pdTRUE;}
int xTaskCreate(void (*function)(void*),const char *name,unsigned stack,void *arg,unsigned priority,TaskHandle_t *task){
 assert(!strcmp(name,"focus_device")&&stack>=4096&&priority==3);worker_function=function;worker_argument=arg;*task=(void*)2;return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t task){assert(task==(void*)2);notify_count++;}
unsigned ulTaskNotifyTake(int clear,unsigned timeout){assert(clear==pdTRUE&&timeout==1000);if(notify_calls++)longjmp(worker_exit,1);return 1;}
void vTaskDelay(unsigned delay){assert(phase==1&&delay>=500&&delay<=10000);phase=2;}
void esp_restart(void){assert(phase==2);phase=3;restarted++;longjmp(worker_exit,2);}
esp_err_t camera_prepare_ota(unsigned timeout){assert(timeout==10000);phase=1;return prepare_error;}
void camera_resume_after_ota(void){assert(!"camera cleanup belongs to the camera maintenance backend");}
esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key){if(!strcmp(key,"WIFI_AP_DEF"))return &ap;if(!strcmp(key,"WIFI_STA_DEF"))return &sta;return NULL;}
esp_err_t esp_netif_set_hostname(esp_netif_t *netif,const char *name){assert(netif==&ap||netif==&sta);if(netif==&sta&&hostname_failure){hostname_failure=0;return ESP_FAIL;}snprintf(netif->hostname,sizeof(netif->hostname),"%s",name);return ESP_OK;}
esp_err_t esp_netif_get_hostname(esp_netif_t *netif,const char **out){*out=netif->hostname;return ESP_OK;}
bool esp_netif_is_netif_up(esp_netif_t *netif){return netif->up;}
esp_err_t esp_netif_get_ip_info(esp_netif_t *netif,esp_netif_ip_info_t *out){memset(out,0,sizeof(*out));out->ip.addr=netif->address;return ESP_OK;}
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config){
 assert(!client_initialized&&!config->start&&!config->wait_for_sync&&config->sync_cb&&config->servers[0]);
 if(init_failure){init_failure=0;return ESP_ERR_NO_MEM;}client_initialized=1;sync_callback=config->sync_cb;snprintf(actual_server,sizeof(actual_server),"%s",config->servers[0]);return ESP_OK;
}
esp_err_t esp_netif_sntp_start(void){assert(client_initialized);client_starts++;if(start_failure){start_failure=0;return ESP_FAIL;}client_running=1;return ESP_OK;}
void esp_netif_sntp_deinit(void){assert(client_initialized);client_initialized=0;client_running=0;sync_callback=NULL;}
esp_err_t nvs_open(const char *space,int mode,nvs_handle_t *handle){assert(!strcmp(space,"focus_device")&&mode==NVS_READWRITE);if(open_failure)return ESP_FAIL;*handle=3;return ESP_OK;}
esp_err_t nvs_get_blob(nvs_handle_t handle,const char *key,void *data,size_t *size){
 assert(handle==3&&!strcmp(key,"settings"));FILE *f=fopen(nvspath,"rb");if(!f)return ESP_ERR_NVS_NOT_FOUND;
 uint8_t buffer[1024];size_t n=fread(buffer,1,sizeof(buffer),f);fclose(f);if(n>*size){*size=n;return ESP_ERR_INVALID_SIZE;}memcpy(data,buffer,n);*size=n;return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle,const char *key,const void *data,size_t size){assert(handle==3&&!strcmp(key,"settings")&&size<sizeof(staged));memcpy(staged,data,size);staged_size=size;return ESP_OK;}
esp_err_t nvs_commit(nvs_handle_t handle){assert(handle==3&&staged_size);commit_count++;if(commit_failure)return ESP_FAIL;FILE *f=fopen(nvspath,"wb");assert(f);assert(fwrite(staged,1,staged_size,f)==staged_size);assert(!fclose(f));return ESP_OK;}
void nvs_close(nvs_handle_t handle){assert(handle==3);staged_size=0;}
time_t device_test_time(time_t *out){if(out)*out=clock_value;return clock_value;}
int device_test_gettimeofday(struct timeval *out,void *zone){assert(!zone);out->tv_sec=clock_value;out->tv_usec=0;return 0;}
int device_test_settimeofday(const struct timeval *value,const void *zone){assert(!zone);if(time_failure){time_failure=0;return -1;}clock_value=value->tv_sec;return 0;}
static void run_worker(void){notify_calls=0;if(!setjmp(worker_exit))worker_function(worker_argument);assert(!mutex_locked);}
static device_time_status_t clock_status(void){device_time_status_t out;assert(device_get_time(&out)==ESP_OK);return out;}
static void expect_hostname(const char *expected){char value[64];assert(device_get_hostname(value,sizeof(value))==ESP_OK);assert(!strcmp(value,expected)&&!strcmp(ap.hostname,expected)&&!strcmp(sta.hostname,expected));}
static void expect_server(const char *expected){device_ntp_config_t out;assert(device_get_ntp(&out)==ESP_OK);assert(!out.from_dhcp&&!strcmp(out.server,expected));}
static cJSON *field(cJSON *parent,const char *name){cJSON *out=cJSON_GetObjectItemCaseSensitive(parent,name);assert(out);return out;}
int main(int argc,char **argv){
 assert(argc==3);int scenario=atoi(argv[1]);nvspath=argv[2];
 if(scenario==7){sta.up=true;sta.address=0xc0a80102;}
 if(scenario==8)init_failure=1;
 if(scenario==9)open_failure=1;
 esp_err_t initial=device_init();
 assert(initial==(scenario==8?ESP_ERR_NO_MEM:scenario==9?ESP_FAIL:ESP_OK));
 assert(!mutex_locked);
 if(scenario==0){
  expect_hostname("focus-abc123");expect_server("pool.ntp.org");assert(device_is_ready());
  device_time_status_t clock=clock_status();assert(clock.mode==DEVICE_TIME_NTP&&!clock.clock_set&&!clock.ntp_running&&!clock.ntp_synced&&!strcmp(clock.timezone,"UTC0")&&!clock.daylight_savings);
  cJSON *status=device_status_json();assert(status&&cJSON_IsTrue(field(status,"ok"))&&cJSON_IsTrue(field(status,"settings_persisted")));
  assert(!cJSON_IsTrue(field(field(status,"ntp"),"running")));assert(!strcmp(field(field(status,"time"),"utc")->valuestring,"1970-01-01T00:00:00Z"));cJSON_Delete(status);
 } else if(scenario==1){
  const char *bad[]={"","-bad","bad-","bad.name","bad_name","bad name","bad/name","中文"};
  for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);i++)assert(device_set_hostname(bad[i])==ESP_ERR_INVALID_ARG);
 char longest[34];memset(longest,'a',33);longest[33]=0;assert(device_set_hostname(longest)==ESP_ERR_INVALID_ARG);longest[32]=0;assert(device_set_hostname(longest)==ESP_OK);expect_hostname(longest);
  int commits=commit_count;snprintf(sta.hostname,sizeof(sta.hostname),"mismatch");assert(!device_is_ready());assert(device_set_hostname(longest)==ESP_OK);expect_hostname(longest);assert(commit_count==commits);
  const char *invalid[]={"","http://time.example","time.example:123","::1","bad server","-bad.example","999.1.2.3","1.2.3","010.1.2.3","0.0.0.0","224.0.0.1","bad..name"};
  for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++)assert(device_set_ntp(invalid[i])==ESP_ERR_INVALID_ARG);
  assert(device_set_ntp("time.example.org.")==ESP_OK);expect_server("time.example.org.");assert(device_set_ntp("192.168.1.1")==ESP_OK);expect_server("192.168.1.1");
  char dns[255];size_t pos=0;for(int label=0;label<4;label++){int n=label==3?61:63;memset(dns+pos,'a',n);pos+=(size_t)n;if(label<3)dns[pos++]='.';}assert(pos==253);dns[pos]=0;assert(device_set_ntp(dns)==ESP_OK);dns[pos++]='a';dns[pos]=0;assert(device_set_ntp(dns)==ESP_ERR_INVALID_ARG);
 } else if(scenario==2){
  assert(device_set_hostname("camera-lab-7")==ESP_OK);assert(device_configure_ntp(false,"ntp.lab")==ESP_OK);expect_hostname("camera-lab-7");expect_server("ntp.lab");assert(clock_status().mode==DEVICE_TIME_MANUAL);
 } else if(scenario==3){
  expect_hostname("camera-lab-7");expect_server("ntp.lab");assert(clock_status().mode==DEVICE_TIME_MANUAL&&!clock_status().clock_set&&!client_initialized);assert(device_is_ready());
 } else if(scenario==4){
  hostname_failure=1;assert(device_set_hostname("never-applied")==ESP_FAIL);expect_hostname("focus-abc123");
  commit_failure=1;assert(device_set_hostname("never-saved")==ESP_FAIL);expect_hostname("focus-abc123");
  assert(device_configure_ntp(false,"never-saved.example")==ESP_FAIL);expect_server("pool.ntp.org");assert(clock_status().mode==DEVICE_TIME_NTP);
  device_datetime_t date={2024,1,1,0,0,0};assert(device_set_time(DEVICE_TIME_MANUAL,false,"UTC0",&date)==ESP_FAIL);assert(clock_value==0&&!clock_status().clock_set&&clock_status().mode==DEVICE_TIME_NTP);
  commit_failure=0;time_failure=1;assert(device_set_time(DEVICE_TIME_MANUAL,false,"UTC0",&date)==ESP_FAIL);assert(clock_value==0&&clock_status().mode==DEVICE_TIME_NTP);
 } else if(scenario==5){
  device_datetime_t date={2023,2,29,1,2,3};assert(device_set_time(DEVICE_TIME_MANUAL,false,"UTC0",&date)==ESP_ERR_INVALID_ARG);
  date=(device_datetime_t){2024,2,29,12,34,56};assert(device_set_time(DEVICE_TIME_MANUAL,true,"UTC0",&date)==ESP_ERR_NOT_SUPPORTED);
  assert(device_set_time(DEVICE_TIME_MANUAL,false,"CST-8",&date)==ESP_ERR_NOT_SUPPORTED);assert(device_set_time(DEVICE_TIME_NTP,false,"UTC0",&date)==ESP_ERR_INVALID_ARG);
  assert(device_set_time(DEVICE_TIME_MANUAL,false,"UTC",&date)==ESP_OK);device_time_status_t now=clock_status();struct tm parts;assert(gmtime_r(&now.utc,&parts));assert(parts.tm_year==124&&parts.tm_mon==1&&parts.tm_mday==29&&parts.tm_hour==12&&parts.tm_min==34&&parts.tm_sec==56);assert(now.clock_set&&now.mode==DEVICE_TIME_MANUAL&&!now.ntp_running);
  assert(device_set_time(DEVICE_TIME_NTP,false,"UTC0",NULL)==ESP_OK);assert(clock_status().mode==DEVICE_TIME_NTP&&clock_status().clock_set);
 } else if(scenario==6){
  assert(device_maintenance_acquire(DEVICE_MAINTENANCE_OTA));assert(!device_maintenance_acquire(DEVICE_MAINTENANCE_REBOOT));
  assert(device_schedule_reboot(1000)==ESP_ERR_INVALID_STATE);assert(device_set_hostname("blocked")==ESP_ERR_INVALID_STATE);assert(device_set_ntp("blocked.example")==ESP_ERR_INVALID_STATE);
  device_maintenance_release(DEVICE_MAINTENANCE_REBOOT);assert(!device_maintenance_acquire(DEVICE_MAINTENANCE_CONFIG));device_maintenance_release(DEVICE_MAINTENANCE_OTA);
  assert(device_schedule_reboot(499)==ESP_ERR_INVALID_ARG&&device_schedule_reboot(10001)==ESP_ERR_INVALID_ARG);
  assert(device_schedule_reboot(1000)==ESP_OK);bool pending;esp_err_t error;device_get_reboot_status(&pending,&error);assert(pending&&error==ESP_OK&&phase==0&&!restarted);assert(!device_maintenance_acquire(DEVICE_MAINTENANCE_OTA));run_worker();assert(restarted==1&&phase==3);
 } else if(scenario==7){
  assert(clock_status().ntp_running&&!clock_status().ntp_synced&&!clock_status().clock_set);assert(client_starts==1&&sync_callback);
  struct timeval received={.tv_sec=1796428800,.tv_usec=0};clock_value=received.tv_sec;sync_callback(&received);assert(clock_status().ntp_synced&&clock_status().clock_set&&clock_status().last_sync_utc==received.tv_sec);
  int starts=client_starts;device_network_changed(false);device_network_changed(true);run_worker();assert(client_starts==starts+1&&!clock_status().ntp_synced&&clock_status().last_sync_utc==received.tv_sec);
  device_network_changed(false);run_worker();assert(!clock_status().ntp_running&&clock_status().clock_set&&!clock_status().ntp_synced);
  device_network_changed(true);run_worker();assert(clock_status().ntp_running&&!clock_status().ntp_synced);
  start_failure=1;assert(device_set_ntp("failing.example")==ESP_FAIL);expect_server("pool.ntp.org");assert(!strcmp(actual_server,"pool.ntp.org")&&clock_status().ntp_running);
 } else if(scenario==8){
  assert(!device_is_ready()&&clock_status().last_ntp_error==ESP_ERR_NO_MEM);assert(device_init()==ESP_ERR_INVALID_STATE);run_worker();assert(device_is_ready()&&clock_status().last_ntp_error==ESP_OK&&!clock_status().clock_set);assert(device_init()==ESP_OK);
 } else if(scenario==9){
  assert(!device_is_ready());expect_hostname("focus-abc123");open_failure=0;assert(device_set_hostname("focus-abc123")==ESP_OK);assert(device_is_ready());
 } else if(scenario==10){
  prepare_error=ESP_ERR_TIMEOUT;assert(device_schedule_reboot(1000)==ESP_OK);run_worker();bool pending;esp_err_t error;device_get_reboot_status(&pending,&error);assert(!pending&&error==ESP_ERR_TIMEOUT&&!restarted);assert(device_maintenance_acquire(DEVICE_MAINTENANCE_OTA));device_maintenance_release(DEVICE_MAINTENANCE_OTA);
 }
 assert(!mutex_locked);printf("device case %d passed\n",scenario);return 0;
}
'''


def main():
    if not (CJSON / "cJSON.c").is_file():
        raise SystemExit("Resolve the project's IDF cJSON component before running native device tests")
    with tempfile.TemporaryDirectory(prefix="focus-device-native-") as directory:
        temp = Path(directory)
        (temp / "shim.h").write_text(SHIM)
        headers = ["esp_err.h", "esp_http_server.h", "esp_log.h", "esp_netif.h", "esp_netif_sntp.h",
                   "esp_system.h", "nvs.h", "freertos/FreeRTOS.h", "freertos/semphr.h", "freertos/task.h"]
        for name in headers:
            path = temp / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "shim.h"\n')
        (temp / "test.c").write_text(HARNESS)
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-deprecated-declarations",
                   "-fsanitize=address,undefined", "-g", "-I", str(temp), "-I", str(CJSON),
                   "-I", str(ROOT / "main"), "-include", str(temp / "shim.h"), str(ROOT / "main/device.c"),
                   str(CJSON / "cJSON.c"), str(temp / "test.c"), "-o", str(temp / "test")]
        subprocess.run(command, check=True)
        sentinel = temp / "wifi-credentials-sentinel"
        sentinel.write_bytes(b"unrelated station credentials must remain untouched")
        for scenario in range(11):
            store = temp / ("persisted.bin" if scenario in (2, 3) else f"case-{scenario}.bin")
            subprocess.run([str(temp / "test"), str(scenario), str(store)], check=True)
            assert sentinel.read_bytes() == b"unrelated station credentials must remain untouched"
        print("11 production device.c cases passed with ASan/UBSan; persistence reloaded in a fresh process.")


if __name__ == "__main__":
    main()
