#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include "esp_err.h"
#include "cJSON.h"

#define DEVICE_HOSTNAME_MAX 32
#define DEVICE_NTP_SERVER_MAX 253
typedef enum { DEVICE_TIME_MANUAL = 0, DEVICE_TIME_NTP = 1 } device_time_mode_t;
typedef struct { int year, month, day, hour, minute, second; } device_datetime_t;
typedef struct { bool from_dhcp; char server[DEVICE_NTP_SERVER_MAX + 1]; } device_ntp_config_t;
typedef struct {
    device_time_mode_t mode;
    bool clock_set, ntp_running, ntp_synced, daylight_savings;
    char timezone[5]; /* Always UTC0; no DST or arbitrary timezone support. */
    time_t utc, last_sync_utc;
    esp_err_t last_ntp_error;
} device_time_status_t;

/* Called once after NVS initialization and synchronous network_start setup.
 * NTP DNS/timeouts never block initialization or AP availability. */
esp_err_t device_init(void);
bool device_is_ready(void); /* Core settings applied/persisted; NTP sync is NOT required. */
esp_err_t device_get_hostname(char *out, size_t cap);
esp_err_t device_set_hostname(const char *hostname);
esp_err_t device_get_ntp(device_ntp_config_t *out);
esp_err_t device_set_ntp(const char *server); /* Save server; keep current time mode. */
esp_err_t device_configure_ntp(bool enabled, const char *server); /* WebUI: save both atomically. */
esp_err_t device_get_time(device_time_status_t *out);
/* UTC0/UTC only; daylight_savings=true is unsupported. Manual needs a valid
 * 2000..2099 UTC date; NTP requires utc=NULL. The wall clock is not persisted. */
esp_err_t device_set_time(device_time_mode_t mode, bool daylight_savings,
                          const char *timezone, const device_datetime_t *utc);
cJSON *device_status_json(void); /* Owned JSON; contains no Wi-Fi credentials. */

/* Called from Wi-Fi events: signal only, no waiting for DNS, SNTP or a mutex. */
void device_network_changed(bool sta_has_ip);

/* Shared atomic gate prevents a restart racing an OTA flash write. OTA retains
 * its gate through ready/reboot and releases on every canceled/failed upload. */
typedef enum {
    DEVICE_MAINTENANCE_NONE = 0, DEVICE_MAINTENANCE_OTA = 1,
    DEVICE_MAINTENANCE_REBOOT = 2, DEVICE_MAINTENANCE_CONFIG = 3, DEVICE_MAINTENANCE_USB = 4
} device_maintenance_t;
bool device_maintenance_acquire(device_maintenance_t owner);
void device_maintenance_release(device_maintenance_t owner);
/* Accept background reboot only; worker quiesces camera, waits delay, restarts.
 * Quiesce failure cancels reboot and is exposed by status. Delay:500..10000ms. */
esp_err_t device_schedule_reboot(unsigned delay_ms);
void device_get_reboot_status(bool *pending, esp_err_t *last_error);
