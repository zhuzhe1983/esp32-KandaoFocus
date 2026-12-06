/* WebUI, REST and JPEG are directly accessible, as requested by the owner.
 * ONVIF and RTSP retain their fixed device credentials.
 * Async scan/MJPEG workers never occupy the HTTP control task while waiting. */
#include "app.h"
#include "ota.h"
#include "device.h"
#include "preview_stream.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

extern const unsigned char index_html_start[] asm("_binary_index_html_start");
extern const unsigned char index_html_end[] asm("_binary_index_html_end");
extern const unsigned char onvif_js_start[] asm("_binary_onvif_client_js_start");
extern const unsigned char onvif_js_end[] asm("_binary_onvif_client_js_end");
extern const unsigned char onvif_wasm_start[] asm("_binary_onvif_client_wasm_start");
extern const unsigned char onvif_wasm_end[] asm("_binary_onvif_client_wasm_end");
extern const unsigned char preview_js_start[] asm("_binary_focus_preview_js_start");
extern const unsigned char preview_js_end[] asm("_binary_focus_preview_js_end");
static const char *TAG = "focus_web";
static httpd_handle_t s_server;
static bool s_ready;
bool web_is_ready(void) { return s_ready; }
static portMUX_TYPE s_workers_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned s_streams, s_scans, s_snapshots, s_h264_previews;

static esp_err_t socket_open(httpd_handle_t server,int fd)
{
    (void)server;
    /* AU/chunk headers must not wait for a delayed ACK before the payload. */
    int enabled=1;
    if(setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&enabled,sizeof(enabled)))
        ESP_LOGW(TAG,"Cannot disable TCP Nagle on HTTP socket");
    return ESP_OK;
}

const char *app_password(void)
{
    // Fixed owner-requested AP/protocol password. Never generated or read from NVS.
    return "12345678";
}

static void no_cache(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
}

static esp_err_t message(httpd_req_t *req, const char *status, const char *error)
{
    no_cache(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    cJSON *json = cJSON_CreateObject();
    if (!json) return httpd_resp_send(req, "{\"ok\":false,\"error\":\"Out of memory\"}", HTTPD_RESP_USE_STRLEN);
    cJSON_AddBoolToObject(json, "ok", false);
    cJSON_AddStringToObject(json, "error", error);
    char *body = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    esp_err_t err = body ? httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN) : ESP_ERR_NO_MEM;
    free(body);
    return err;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *json)
{
    if (!json) return message(req, "503 Service Unavailable", "Out of memory");
    char *body = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!body) return message(req, "503 Service Unavailable", "Out of memory");
    no_cache(req);
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    free(body);
    return err;
}

bool web_authorize(httpd_req_t *req)
{
    (void)req;
    return true; // No login for the page, REST controls, snapshots or MJPEG.
}

bool protocol_authorize(httpd_req_t *req)
{
    const char *secret = app_password();
    char received[96] = {0}, plain[40] = {0};
    unsigned char expected[64] = {0};
    size_t encoded = 0, n = httpd_req_get_hdr_value_len(req, "Authorization");
    bool accepted = false;
    if (secret && n > 6 && n < sizeof(received) &&
        httpd_req_get_hdr_value_str(req, "Authorization", received, sizeof(received)) == ESP_OK &&
        !strncasecmp(received, "Basic ", 6)) {
        snprintf(plain, sizeof(plain), "admin:%s", secret);
        if (mbedtls_base64_encode(expected, sizeof(expected), &encoded,
                (unsigned char *)plain, strlen(plain)) == 0 && n - 6 == encoded) {
            unsigned difference = 0;
            for (size_t i = 0; i < encoded; ++i) difference |= expected[i] ^ (unsigned char)received[i + 6];
            accepted = difference == 0;
        }
    }
    memset(received, 0, sizeof(received));
    memset(plain, 0, sizeof(plain));
    memset(expected, 0, sizeof(expected));
    if (!accepted) {
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Kandao Focus\", charset=\"UTF-8\"");
        message(req, "401 Unauthorized", "Authentication required");
        if (req->content_len) httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    }
    return accepted;
}

static bool exact_fields(cJSON *object, const char *const *names, unsigned count)
{
    if (!cJSON_IsObject(object) || count > 16) return false;
    unsigned seen = 0;
    for (cJSON *field = object->child; field; field = field->next) {
        unsigned i;
        for (i = 0; i < count; ++i) if (field->string && !strcmp(field->string, names[i])) break;
        if (i == count || (seen & (1u << i))) return false;
        seen |= 1u << i;
    }
    return seen == ((1u << count) - 1);
}

static cJSON *read_object(httpd_req_t *req)
{
    char type[64] = {0};
    size_t type_len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (!type_len || type_len >= sizeof(type) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncasecmp(type, "application/json", 16) || (type[16] && type[16] != ';')) {
        message(req, "415 Unsupported Media Type", "Content-Type must be application/json");
        if (req->content_len) httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
        return NULL;
    }
    if (req->content_len < 2 || req->content_len > 384) {
        message(req, "413 Payload Too Large", "JSON body must contain 2 to 384 bytes");
        if (req->content_len) httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
        return NULL;
    }
    char body[385] = {0};
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n <= 0) {
            message(req, n == HTTPD_SOCK_ERR_TIMEOUT ? "408 Request Timeout" : "400 Bad Request", "Incomplete request body");
            httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
            memset(body, 0, sizeof(body));
            return NULL;
        }
        received += (size_t)n;
    }
    /* cJSON strings use C terminators: reject encoded NUL rather than silently
     * accepting a truncated SSID or field name. Raw NUL is also invalid JSON. */
    if (memchr(body, 0, received) || strstr(body, "\\u0000")) {
        message(req, "400 Bad Request", "NUL is not allowed");
        memset(body, 0, sizeof(body));
        return NULL;
    }
    const char *end = NULL;
    cJSON *json = cJSON_ParseWithLengthOpts(body, received + 1, &end, true);
    memset(body, 0, sizeof(body));
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        message(req, "400 Bad Request", "A complete JSON object is required");
        return NULL;
    }
    return json;
}

static esp_err_t index_handler(httpd_req_t *req)
{
    no_cache(req);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'self'; script-src 'self' 'unsafe-inline' 'wasm-unsafe-eval'; style-src 'unsafe-inline'; img-src 'self' blob:; media-src 'self' blob:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
    size_t len = index_html_end - index_html_start;
    if (len && index_html_start[len - 1] == 0) --len;
    return httpd_resp_send(req, (const char *)index_html_start, len);
}
static esp_err_t onvif_asset_handler(httpd_req_t *req)
{
    bool wasm=(uintptr_t)req->user_ctx==1;bool preview=(uintptr_t)req->user_ctx==2;
    const unsigned char *start=wasm?onvif_wasm_start:preview?preview_js_start:onvif_js_start;
    size_t len=wasm?(size_t)(onvif_wasm_end-onvif_wasm_start):preview?(size_t)(preview_js_end-preview_js_start):(size_t)(onvif_js_end-onvif_js_start);
    if(!wasm&&len&&start[len-1]==0)--len;
    no_cache(req);
    httpd_resp_set_type(req,wasm?"application/wasm":"application/javascript; charset=utf-8");
    return httpd_resp_send(req,(const char*)start,len);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    cJSON *json = cJSON_CreateObject();
    if (!json) return message(req, "503 Service Unavailable", "Out of memory");
    cJSON_AddBoolToObject(json, "ok", true);
    cJSON_AddItemToObject(json, "camera", camera_status_json());
    cJSON_AddItemToObject(json, "network", network_status_json());
    cJSON_AddItemToObject(json, "firmware", ota_status_json());
    cJSON *system=cJSON_AddObjectToObject(json,"system");
    if(system) {
        cJSON_AddNumberToObject(system,"uptime_ms",(double)(esp_timer_get_time()/1000));
        cJSON_AddNumberToObject(system,"reset_reason",esp_reset_reason());
        cJSON_AddNumberToObject(system,"internal_free_bytes",heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(system,"psram_free_bytes",heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    }
    return send_json(req, json);
}

static esp_err_t command_result(httpd_req_t *req, esp_err_t result)
{
    if (result == ESP_OK) {
        no_cache(req);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
    }
    if (result == ESP_ERR_INVALID_ARG) return message(req, "400 Bad Request", "Invalid command parameters");
    if (result == ESP_ERR_TIMEOUT) return message(req, "409 Conflict", "Device is busy; retry shortly");
    if (result == ESP_ERR_NOT_SUPPORTED) return message(req, "422 Unprocessable Content", "This device or video format does not support the command");
    if (result == ESP_ERR_INVALID_STATE) return message(req, "503 Service Unavailable", "Device is unavailable or tracking prevents manual movement");
    return message(req, "503 Service Unavailable", "Device command failed");
}

static esp_err_t camera_options_handler(httpd_req_t *req)
{
    if(!web_authorize(req))return ESP_OK;
    cJSON *options=camera_options_json();
    return options?send_json(req,options):message(req,"503 Service Unavailable","Camera settings unavailable");
}
static bool usb_recovery_guard(httpd_req_t *req)
{
    char value[160], host[136], expected[160];
    if(httpd_req_get_hdr_value_len(req,"X-Focus-USB")!=1 ||
       httpd_req_get_hdr_value_str(req,"X-Focus-USB",value,sizeof(value))!=ESP_OK || strcmp(value,"1"))return false;
    size_t n=httpd_req_get_hdr_value_len(req,"Origin");
    if(n) {
        size_t hn=httpd_req_get_hdr_value_len(req,"Host");
        if(n>=sizeof(value)||!hn||hn>=sizeof(host)||
           httpd_req_get_hdr_value_str(req,"Origin",value,sizeof(value))!=ESP_OK||
           httpd_req_get_hdr_value_str(req,"Host",host,sizeof(host))!=ESP_OK)return false;
        snprintf(expected,sizeof(expected),"http://%s",host);
        if(strcmp(value,expected))return false;
    }
    n=httpd_req_get_hdr_value_len(req,"Sec-Fetch-Site");
    if(n && (n>=sizeof(value)||httpd_req_get_hdr_value_str(req,"Sec-Fetch-Site",value,sizeof(value))!=ESP_OK||
       (strcmp(value,"same-origin")&&strcmp(value,"none"))))return false;
    return true;
}
static void usb_recovery_worker(void *arg)
{
    httpd_req_t *req=arg;
    esp_err_t e=camera_recover_usb(12000);
    cJSON *json=cJSON_CreateObject();
    if(e!=ESP_OK)httpd_resp_set_status(req,"503 Service Unavailable");
    if(json) {
        cJSON_AddBoolToObject(json,"ok",e==ESP_OK);
        if(e!=ESP_OK)cJSON_AddStringToObject(json,"error","USB 恢复尚未完成，请检查相机状态后重试");
        cJSON_AddItemToObject(json,"camera",camera_status_json());
    }
    send_json(req,json);
    httpd_req_async_handler_complete(req);
    device_maintenance_release(DEVICE_MAINTENANCE_USB);
    vTaskDelete(NULL);
}
static esp_err_t usb_recovery_handler(httpd_req_t *req)
{
    if(!usb_recovery_guard(req)) {
        esp_err_t e=message(req,"403 Forbidden","Same-origin request and X-Focus-USB: 1 are required");
        if(req->content_len)httpd_sess_trigger_close(req->handle,httpd_req_to_sockfd(req));
        return e;
    }
    if(req->content_len) {
        esp_err_t e=message(req,"400 Bad Request","USB recovery requires an empty body");
        httpd_sess_trigger_close(req->handle,httpd_req_to_sockfd(req));
        return e;
    }
    if(!device_maintenance_acquire(DEVICE_MAINTENANCE_USB))return message(req,"409 Conflict","Device maintenance is already running");
    httpd_req_t *async=NULL;
    esp_err_t e=httpd_req_async_handler_begin(req,&async);
    if(e==ESP_OK&&xTaskCreate(usb_recovery_worker,"usb_recover",6144,async,3,NULL)==pdPASS)return ESP_OK;
    device_maintenance_release(DEVICE_MAINTENANCE_USB);
    if(async){message(async,"503 Service Unavailable","No recovery worker available");httpd_req_async_handler_complete(async);return ESP_OK;}
    return message(req,"503 Service Unavailable","No recovery worker available");
}
static esp_err_t device_status_handler(httpd_req_t *req)
{
    return send_json(req,device_status_json());
}
static esp_err_t device_hostname_handler(httpd_req_t *req)
{
    cJSON *json=read_object(req);if(!json)return ESP_OK;
    const char *const fields[]={"hostname"};
    cJSON *hostname=cJSON_GetObjectItemCaseSensitive(json,"hostname");
    esp_err_t e=ESP_ERR_INVALID_ARG;
    if(exact_fields(json,fields,1)&&cJSON_IsString(hostname))e=device_set_hostname(hostname->valuestring);
    cJSON_Delete(json);return command_result(req,e);
}
static esp_err_t device_ntp_handler(httpd_req_t *req)
{
    cJSON *json=read_object(req);if(!json)return ESP_OK;
    const char *const fields[]={"enabled","server"};
    cJSON *enabled=cJSON_GetObjectItemCaseSensitive(json,"enabled"),*server=cJSON_GetObjectItemCaseSensitive(json,"server");
    esp_err_t e=ESP_ERR_INVALID_ARG;
    if(exact_fields(json,fields,2)&&cJSON_IsBool(enabled)&&cJSON_IsString(server))e=device_configure_ntp(cJSON_IsTrue(enabled),server->valuestring);
    cJSON_Delete(json);return command_result(req,e);
}
static bool json_uint(cJSON *v,unsigned *out)
{
    if(!cJSON_IsNumber(v)||!isfinite(v->valuedouble)||v->valuedouble<0||v->valuedouble>4294967295.0||v->valuedouble!=floor(v->valuedouble))return false;
    *out=(unsigned)v->valuedouble;return true;
}
static esp_err_t camera_video_handler(httpd_req_t *req)
{
    if(!web_authorize(req))return ESP_OK;
    cJSON *json=read_object(req);if(!json)return ESP_OK;
    const char *const fields[]={"epoch","mode"};unsigned epoch=0,mode=0;
    esp_err_t e=ESP_ERR_INVALID_ARG;
    if(exact_fields(json,fields,2)&&json_uint(cJSON_GetObjectItemCaseSensitive(json,"epoch"),&epoch)&&json_uint(cJSON_GetObjectItemCaseSensitive(json,"mode"),&mode))e=camera_select_video(epoch,mode);
    cJSON_Delete(json);return command_result(req,e);
}
static esp_err_t camera_control_handler(httpd_req_t *req)
{
    if(!web_authorize(req))return ESP_OK;
    cJSON *json=read_object(req);if(!json)return ESP_OK;
    const char *const fields[]={"epoch","id","value"};unsigned epoch=0;
    cJSON *id=cJSON_GetObjectItemCaseSensitive(json,"id"),*value=cJSON_GetObjectItemCaseSensitive(json,"value");
    esp_err_t e=ESP_ERR_INVALID_ARG;
    if(exact_fields(json,fields,3)&&json_uint(cJSON_GetObjectItemCaseSensitive(json,"epoch"),&epoch)&&cJSON_IsString(id)&&id->valuestring&&cJSON_IsNumber(value)&&isfinite(value->valuedouble)&&value->valuedouble>=-32768&&value->valuedouble<=4294967295.0&&value->valuedouble==floor(value->valuedouble))e=camera_set_parameter(epoch,id->valuestring,(int64_t)value->valuedouble);
    cJSON_Delete(json);return command_result(req,e);
}

static esp_err_t wifi_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    cJSON *json = read_object(req);
    if (!json) return ESP_OK;
    const char *const names[] = {"ssid", "password"};
    cJSON *ssid = cJSON_GetObjectItemCaseSensitive(json, "ssid");
    cJSON *password = cJSON_GetObjectItemCaseSensitive(json, "password");
    esp_err_t result = ESP_ERR_INVALID_ARG;
    if (exact_fields(json, names, 2) && cJSON_IsString(ssid) && cJSON_IsString(password))
        result = network_configure(ssid->valuestring, password->valuestring);
    if (cJSON_IsString(password)) memset(password->valuestring, 0, strlen(password->valuestring));
    cJSON_Delete(json);
    return command_result(req, result);
}

static esp_err_t ptz_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    cJSON *json = read_object(req);
    if (!json) return ESP_OK;
    const char *const names[] = {"pan", "tilt", "duration_ms"};
    cJSON *pan = cJSON_GetObjectItemCaseSensitive(json, "pan");
    cJSON *tilt = cJSON_GetObjectItemCaseSensitive(json, "tilt");
    cJSON *duration = cJSON_GetObjectItemCaseSensitive(json, "duration_ms");
    esp_err_t result = ESP_ERR_INVALID_ARG;
    if (exact_fields(json, names, 3) && cJSON_IsNumber(pan) && cJSON_IsNumber(tilt) && cJSON_IsNumber(duration) &&
        isfinite(pan->valuedouble) && isfinite(tilt->valuedouble) && isfinite(duration->valuedouble) &&
        fabs(pan->valuedouble) <= 1 && fabs(tilt->valuedouble) <= 1 &&
        duration->valuedouble >= 1 && duration->valuedouble <= 1000 && duration->valuedouble == (int)duration->valuedouble) {
        result = (pan->valuedouble == 0 && tilt->valuedouble == 0) ? camera_stop() :
            camera_move((float)pan->valuedouble, (float)tilt->valuedouble, (unsigned)duration->valuedouble);
    }
    cJSON_Delete(json);
    return command_result(req, result);
}

static esp_err_t stop_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    /* STOP has no parameters and cannot be delayed by a body upload. */
    if (req->content_len != 0) {
        esp_err_t err = message(req, "400 Bad Request", "STOP requires an empty body");
        httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
        return err;
    }
    return command_result(req, camera_stop());
}

static esp_err_t tracking_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    cJSON *json = read_object(req);
    if (!json) return ESP_OK;
    const char *const names[] = {"enabled"};
    cJSON *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
    esp_err_t result = ESP_ERR_INVALID_ARG;
    if (exact_fields(json, names, 1) && cJSON_IsBool(enabled)) result = camera_tracking(cJSON_IsTrue(enabled));
    cJSON_Delete(json);
    return command_result(req, result);
}

static void scan_worker(void *arg)
{
    httpd_req_t *req = arg;
    cJSON *json = network_scan_json();
    if (json && !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok")))
        httpd_resp_set_status(req, "503 Service Unavailable");
    send_json(req, json);
    httpd_req_async_handler_complete(req);
    portENTER_CRITICAL(&s_workers_lock); --s_scans; portEXIT_CRITICAL(&s_workers_lock);
    vTaskDelete(NULL);
}

static esp_err_t scan_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    portENTER_CRITICAL(&s_workers_lock);
    bool busy = s_scans != 0;
    if (!busy) ++s_scans;
    portEXIT_CRITICAL(&s_workers_lock);
    if (busy) return message(req, "409 Conflict", "A scan is already running");
    httpd_req_t *async = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &async);
    if (err == ESP_OK && xTaskCreate(scan_worker, "focus_scan", 6144, async, 3, NULL) == pdPASS) return ESP_OK;
    if (async) {
        message(async, "503 Service Unavailable", "No scan worker available");
        httpd_req_async_handler_complete(async);
    }
    portENTER_CRITICAL(&s_workers_lock); --s_scans; portEXIT_CRITICAL(&s_workers_lock);
    return async ? ESP_OK : message(req, "503 Service Unavailable", "No scan worker available");
}

static bool valid_jpeg(const uint8_t *data, size_t len, const camera_info_t *info)
{
    return info->codec == CAM_JPEG && data && len >= 4 && len <= 4 * 1024 * 1024 &&
        data[0] == 0xff && data[1] == 0xd8 && data[len - 2] == 0xff && data[len - 1] == 0xd9;
}

static const char *preview_unavailable_reason(void)
{
    camera_info_t state=camera_info();
    if(!state.connected)return "相机 USB 控制未就绪，请查看相机状态；必要时断开相机 USB 后接回原来的连接。";
    if(!state.streaming)return "相机已连接，但暂时没有可用的视频帧。";
    if(state.codec==CAM_H264)return "当前相机正在输出 H.264，请使用 RTSP 客户端查看。";
    return "暂时没有完整的 JPEG 帧，请稍后重试。";
}

static esp_err_t snapshot_send(httpd_req_t *req)
{
    uint8_t *data = NULL;
    size_t len = 0;
    camera_info_t info = {0};
    esp_err_t err = camera_copy_frame(0, &data, &len, &info, 0);
    if (err != ESP_OK || !valid_jpeg(data, len, &info)) {
        free(data);
        return message(req, "503 Service Unavailable", preview_unavailable_reason());
    }
    no_cache(req);
    httpd_resp_set_type(req, "image/jpeg");
    char sequence[24];
    snprintf(sequence, sizeof(sequence), "%lu", (unsigned long)info.sequence);
    httpd_resp_set_hdr(req, "X-Frame-Sequence", sequence);
    err = httpd_resp_send(req, (const char *)data, len);
    free(data);
    return err;
}

static void snapshot_worker(void *arg)
{
    httpd_req_t *req = arg;
    snapshot_send(req);
    httpd_req_async_handler_complete(req);
    portENTER_CRITICAL(&s_workers_lock); --s_snapshots; portEXIT_CRITICAL(&s_workers_lock);
    vTaskDelete(NULL);
}

static esp_err_t snapshot_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    portENTER_CRITICAL(&s_workers_lock);
    bool busy = s_snapshots >= 2;
    if (!busy) ++s_snapshots;
    portEXIT_CRITICAL(&s_workers_lock);
    if (busy) return message(req, "429 Too Many Requests", "Two JPEG transfers are already active");
    httpd_req_t *async = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &async);
    if (err == ESP_OK && xTaskCreate(snapshot_worker, "focus_jpeg", 4096, async, 3, NULL) == pdPASS) return ESP_OK;
    if (async) {
        message(async, "503 Service Unavailable", "No JPEG worker available");
        httpd_req_async_handler_complete(async);
    }
    portENTER_CRITICAL(&s_workers_lock); --s_snapshots; portEXIT_CRITICAL(&s_workers_lock);
    return async ? ESP_OK : message(req, "503 Service Unavailable", "No JPEG worker available");
}

static void stream_worker(void *arg)
{
    httpd_req_t *req = arg;
    uint32_t sequence = 0;
    bool began = false;
    unsigned misses = 0;
    while (true) {
        uint8_t *data = NULL;
        size_t len = 0;
        camera_info_t info = {0};
        esp_err_t err = camera_copy_frame(sequence, &data, &len, &info, 1000);
        if (err != ESP_OK || !valid_jpeg(data, len, &info)) {
            free(data);
            if (!began) { message(req, "503 Service Unavailable", preview_unavailable_reason()); break; }
            if (++misses >= 5) break;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        misses = 0;
        if (!began) {
            no_cache(req);
            httpd_resp_set_type(req, "multipart/x-mixed-replace; boundary=focusframe");
            began = true;
        }
        char header[144];
        int n = snprintf(header, sizeof(header), "--focusframe\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\nX-Frame-Sequence: %lu\r\n\r\n", (unsigned)len, (unsigned long)info.sequence);
        err = httpd_resp_send_chunk(req, header, n);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, (const char *)data, len);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, "\r\n", 2);
        sequence = info.sequence;
        free(data);
        if (err != ESP_OK) break;
        /* Limit each viewer to 10 fps and leave CPU for USB and STOP. */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (began) {
        httpd_resp_send_chunk(req, "--focusframe--\r\n", HTTPD_RESP_USE_STRLEN);
        httpd_resp_send_chunk(req, NULL, 0);
    }
    httpd_req_async_handler_complete(req);
    portENTER_CRITICAL(&s_workers_lock); --s_streams; portEXIT_CRITICAL(&s_workers_lock);
    vTaskDelete(NULL);
}

static esp_err_t stream_handler(httpd_req_t *req)
{
    if (!web_authorize(req)) return ESP_OK;
    portENTER_CRITICAL(&s_workers_lock);
    bool busy = s_streams >= 2;
    if (!busy) ++s_streams;
    portEXIT_CRITICAL(&s_workers_lock);
    if (busy) return message(req, "429 Too Many Requests", "Two MJPEG viewers are already active");
    httpd_req_t *async = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &async);
    if (err == ESP_OK && xTaskCreate(stream_worker, "focus_mjpeg", 6144, async, 3, NULL) == pdPASS) return ESP_OK;
    if (async) {
        message(async, "503 Service Unavailable", "No stream worker available");
        httpd_req_async_handler_complete(async);
    }
    portENTER_CRITICAL(&s_workers_lock); --s_streams; portEXIT_CRITICAL(&s_workers_lock);
    return async ? ESP_OK : message(req, "503 Service Unavailable", "No stream worker available");
}

/* Compressed AU transport for browser MSE; no video transcode on the MCU.
 * Async worker owns its request and one copied frame, never USB callbacks. */
static void h264_preview_worker(void *arg)
{
    httpd_req_t *req=arg;
    uint32_t sequence=0;
    bool began=false;unsigned misses=0;int64_t deadline=esp_timer_get_time()+12000000;
    while(true) {
        uint8_t *data=NULL;size_t length=0;camera_info_t info={0};
        uint64_t capture_us=0;esp_err_t e=camera_copy_preview_frame(sequence,&data,&length,&info,&capture_us,700);
        if(e!=ESP_OK) {
            free(data);
            if(++misses>=8||esp_timer_get_time()>=deadline)break;
            continue;
        }
        misses=0;
        if(info.codec!=CAM_H264||length>4*1024*1024+2048){free(data);break;}
        bool key=false;
        (void)rtp_h264_inspect(data,length,NULL,NULL,NULL,NULL,&key);
        sequence=info.sequence; // Decoder synchronization is owned by Rust/WASM.
        if(!began) {
            no_cache(req);httpd_resp_set_type(req,"application/x-focus-h264");
            httpd_resp_set_hdr(req,"X-Focus-Framing","au-v1");began=true;
        }
        uint8_t header[32];focus_preview_header(header,(uint32_t)length,info.sequence,key,capture_us,info.width,info.height,info.fps);
        /* One HTTP chunk per AU, including its framing header. Separate tiny
         * chunks impose TCP/SDIO overhead before every compressed frame. */
        uint8_t *framed=realloc(data,length+sizeof(header));
        if(!framed){free(data);break;}
        data=framed;memmove(data+sizeof(header),data,length);memcpy(data,header,sizeof(header));
        e=httpd_resp_send_chunk(req,(const char*)data,length+sizeof(header));
        free(data);
        if(e!=ESP_OK)break;
        deadline=esp_timer_get_time()+12000000;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if(began)httpd_resp_send_chunk(req,NULL,0);
    else message(req,"503 Service Unavailable","等待 H.264 关键帧，或当前相机尚未提供可播放的视频");
    httpd_req_async_handler_complete(req);
    portENTER_CRITICAL(&s_workers_lock);--s_h264_previews;portEXIT_CRITICAL(&s_workers_lock);
    vTaskDelete(NULL);
}
static esp_err_t h264_preview_handler(httpd_req_t *req)
{
    camera_info_t info=camera_info();
    if(!info.connected||info.codec!=CAM_H264)return message(req,"503 Service Unavailable","当前没有可用的 H.264 视频");
    portENTER_CRITICAL(&s_workers_lock);bool busy=s_h264_previews>=2;if(!busy)++s_h264_previews;portEXIT_CRITICAL(&s_workers_lock);
    if(busy)return message(req,"429 Too Many Requests","Two H.264 preview viewers are already active");
    httpd_req_t *async=NULL;esp_err_t e=httpd_req_async_handler_begin(req,&async);
    if(e==ESP_OK&&xTaskCreate(h264_preview_worker,"h264_preview",6144,async,3,NULL)==pdPASS)return ESP_OK;
    portENTER_CRITICAL(&s_workers_lock);--s_h264_previews;portEXIT_CRITICAL(&s_workers_lock);
    if(async){message(async,"503 Service Unavailable","No preview worker available");httpd_req_async_handler_complete(async);return ESP_OK;}
    return message(req,"503 Service Unavailable","No preview worker available");
}

void web_start(void)
{
    if (s_server) return;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 32;
    config.max_open_sockets = 7;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 2;
    config.send_wait_timeout = 2;
    config.open_fn = socket_open;
    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) { ESP_LOGE(TAG, "HTTP start failed: %s", esp_err_to_name(err)); return; }
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_handler},
        {.uri = "/focus_preview.js", .method = HTTP_GET, .handler = onvif_asset_handler, .user_ctx = (void*)2},
        {.uri = "/onvif_client.js", .method = HTTP_GET, .handler = onvif_asset_handler},
        {.uri = "/onvif_client.wasm", .method = HTTP_GET, .handler = onvif_asset_handler, .user_ctx = (void*)1},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/device", .method = HTTP_GET, .handler = device_status_handler},
        {.uri = "/api/device/hostname", .method = HTTP_POST, .handler = device_hostname_handler},
        {.uri = "/api/device/ntp", .method = HTTP_POST, .handler = device_ntp_handler},
        {.uri = "/api/camera/options", .method = HTTP_GET, .handler = camera_options_handler},
        {.uri = "/api/camera/recover", .method = HTTP_POST, .handler = usb_recovery_handler},
        {.uri = "/api/camera/video", .method = HTTP_POST, .handler = camera_video_handler},
        {.uri = "/api/camera/control", .method = HTTP_POST, .handler = camera_control_handler},
        {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = scan_handler},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_handler},
        {.uri = "/api/ptz", .method = HTTP_POST, .handler = ptz_handler},
        {.uri = "/api/stop", .method = HTTP_POST, .handler = stop_handler},
        {.uri = "/api/tracking", .method = HTTP_POST, .handler = tracking_handler},
        {.uri = "/snapshot.jpg", .method = HTTP_GET, .handler = snapshot_handler},
        {.uri = "/preview.h264", .method = HTTP_GET, .handler = h264_preview_handler},
        {.uri = "/stream.mjpg", .method = HTTP_GET, .handler = stream_handler},
    };
    bool routes_ready = true;
    for (unsigned i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        err = httpd_register_uri_handler(s_server, &routes[i]);
        if (err != ESP_OK) { routes_ready = false; ESP_LOGE(TAG, "Cannot register HTTP route %u: %s", i, esp_err_to_name(err)); }
    }
    onvif_register(s_server);
    ota_register(s_server);
    s_ready = routes_ready;
    ESP_LOGI(TAG, "HTTP controls ready; direct REST, JPEG and MJPEG access");
}
