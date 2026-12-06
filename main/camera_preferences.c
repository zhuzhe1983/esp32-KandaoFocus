#include "camera_preferences.h"
#include "nvs.h"
static bool valid(const camera_video_preference_t *p) {
    return p&&(p->codec==1||p->codec==2)&&p->width&&p->width<=8192&&
        p->height&&p->height<=8192&&p->fps_milli>=1000&&p->fps_milli<=240000;
}
bool camera_preferences_load(camera_video_preference_t *out) {
    if(!out)return false;
    nvs_handle_t handle;
    if(nvs_open("focus_camera",NVS_READONLY,&handle)!=ESP_OK)return false;
    camera_video_preference_t p={0};size_t length=sizeof(p);
    esp_err_t e=nvs_get_blob(handle,"video_v1",&p,&length);
    nvs_close(handle);
    if(e!=ESP_OK||length!=sizeof(p)||!valid(&p))return false;
    *out=p;return true;
}
esp_err_t camera_preferences_save(const camera_video_preference_t *p) {
    if(!valid(p))return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t e=nvs_open("focus_camera",NVS_READWRITE,&handle);
    if(e!=ESP_OK)return e;
    e=nvs_set_blob(handle,"video_v1",p,sizeof(*p));
    if(e==ESP_OK)e=nvs_commit(handle);
    nvs_close(handle);return e;
}
