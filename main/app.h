#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"
#include "esp_http_server.h"
/* Shared contract. All strings returned by *_json are newly allocated cJSON objects.
   Frame copy returns malloc/heap_caps compatible owned data; caller frees().
   PTZ uses normalized velocities, Y positive up, timeout 1..1000ms. zero=STOP.
   Unsupported/no-camera commands return errors, never fake successful state.
   Camera frame storage is bounded; no network I/O in USB callbacks. */
typedef enum { CAM_NONE=0, CAM_JPEG=1, CAM_H264=2 } cam_codec_t;
typedef struct { bool connected, streaming; cam_codec_t codec; unsigned width,height,fps; uint32_t sequence; size_t length; } camera_info_t;
void camera_start(void);
camera_info_t camera_info(void);
cJSON *camera_status_json(void);
cJSON *camera_options_json(void);
esp_err_t camera_select_video(unsigned epoch,unsigned mode);
esp_err_t camera_set_parameter(unsigned epoch,const char *id,int64_t value);
esp_err_t camera_apply_parameter_confirmed(unsigned epoch,const char *id,int64_t value,unsigned timeout_ms);
esp_err_t camera_select_video_confirmed(unsigned epoch,unsigned mode,unsigned timeout_ms);
esp_err_t camera_prepare_ota(unsigned timeout_ms);
void camera_resume_after_ota(void);
esp_err_t camera_recover_usb(unsigned timeout_ms);
esp_err_t camera_move(float pan, float tilt, unsigned duration_ms);
esp_err_t camera_stop(void);
esp_err_t camera_tracking(bool enabled);
esp_err_t camera_copy_frame(uint32_t after_sequence, uint8_t **data, size_t *len, camera_info_t *info, unsigned wait_ms);
esp_err_t camera_copy_preview_frame(uint32_t after_sequence,uint8_t **data,size_t *len,camera_info_t *info,uint64_t *capture_us,unsigned wait_ms);
void network_start(void);
bool network_is_ready(void);
cJSON *network_status_json(void);
cJSON *network_scan_json(void);
esp_err_t network_configure(const char *ssid,const char *password);
void network_ip(char *out,size_t cap); /* current STA IP or AP fallback */
void network_identity(char *out,size_t cap); /* stable lowercase MAC suffix */
void web_start(void);
bool web_is_ready(void);
void onvif_register(httpd_handle_t server);
bool onvif_is_ready(void);
void discovery_start(void);
void rtsp_start(void);
/* Web access is open; protocol clients use fixed device credentials. */
bool web_authorize(httpd_req_t *req);
bool protocol_authorize(httpd_req_t *req);
const char *app_password(void); /* fixed 8-digit AP + ONVIF/RTSP password */
const char *app_firmware_version(void);
const char *app_board_profile(void);
