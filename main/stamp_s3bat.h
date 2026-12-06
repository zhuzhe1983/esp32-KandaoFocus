#pragma once
#include "esp_err.h"
// Read-only board identification. Leaves PMIC power rails and buttons unchanged.
esp_err_t stamp_s3bat_init(void);
