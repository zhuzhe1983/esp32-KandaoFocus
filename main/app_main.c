#include "app.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "ota.h"
#include "device.h"
#ifdef CONFIG_KANDAO_BOARD_STAMP_S3BAT
#include "stamp_s3bat.h"
#endif
void app_main(void) {
    esp_err_t e=nvs_flash_init();
    if(e!=ESP_OK) { ESP_LOGE("main","NVS initialization failed: %s; existing data preserved",esp_err_to_name(e)); return; }
#ifdef CONFIG_KANDAO_BOARD_STAMP_S3BAT
    e=stamp_s3bat_init();
    if(e!=ESP_OK)ESP_LOGW("main","Stamp-S3Bat PMIC diagnostics: %s; external USB power required",esp_err_to_name(e));
#endif
    camera_start();
    network_start();
    e=device_init();
    if(e!=ESP_OK)ESP_LOGW("main","Device configuration initialization: %s",esp_err_to_name(e));
    web_start();
    discovery_start();
    rtsp_start();
    ota_boot_check_start();
}
