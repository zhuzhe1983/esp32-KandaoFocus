#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
/* Persist stable mode facts, never USB-session mode IDs or stale epochs. */
typedef struct { uint32_t codec,width,height,fps_milli; } camera_video_preference_t;
bool camera_preferences_load(camera_video_preference_t *out);
esp_err_t camera_preferences_save(const camera_video_preference_t *value);
