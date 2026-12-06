#pragma once
#include "app.h"
void ota_register(httpd_handle_t server);
void ota_boot_check_start(void);
cJSON *ota_status_json(void);
bool ota_is_ready(void);
bool ota_update_active(void);
