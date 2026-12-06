#include "app.h"
#include "esp_app_desc.h"
#include "ota_validation.h"
const char *app_firmware_version(void) { return esp_app_get_description()->version; }
const char *app_board_profile(void) {
    const char *profile=focus_ota_profile(esp_app_get_description()->version);
    return profile?profile:"unknown";
}
