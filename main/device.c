/* Device settings use their own NVS namespace. No Wi-Fi credentials, firmware
 * partitions, factory defaults or camera calibration are modified here. */
#include "device.h"
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#define SETTINGS_VERSION 1
#define SETTINGS_WAIT_MS 100
typedef struct {
    uint32_t version;
    uint8_t time_mode, reserved[3];
    char hostname[DEVICE_HOSTNAME_MAX + 1];
    char ntp_server[DEVICE_NTP_SERVER_MAX + 1];
} settings_t;
static const char *TAG = "focus_device";
static settings_t s_settings;
static SemaphoreHandle_t s_settings_mutex;
static bool s_initialized, s_persisted, s_ntp_initialized;
static uint32_t s_applied_network_generation;
/* lwIP stores the configured server name by pointer until SNTP is deinitialized. */
static char s_runtime_server[DEVICE_NTP_SERVER_MAX + 1];
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    TaskHandle_t worker;
    device_maintenance_t maintenance;
    bool sta_online, clock_set, ntp_running, ntp_synced, ntp_mode, reboot_pending;
    time_t last_sync;
    esp_err_t ntp_error, reboot_error;
    unsigned reboot_delay_ms;
    uint32_t network_generation;
} s_state;

static bool alnum_ascii(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool valid_label(const char *text, size_t length)
{
    if (!length || length > 63 || !alnum_ascii(text[0]) || !alnum_ascii(text[length - 1])) return false;
    for (size_t i = 0; i < length; ++i) if (!alnum_ascii(text[i]) && text[i] != '-') return false;
    return true;
}

static bool valid_hostname(const char *hostname)
{
    if (!hostname) return false;
    size_t length = strnlen(hostname, DEVICE_HOSTNAME_MAX + 1);
    return length <= DEVICE_HOSTNAME_MAX && valid_label(hostname, length);
}

static bool valid_ntp_server(const char *server)
{
    if (!server) return false;
    size_t length = strnlen(server, DEVICE_NTP_SERVER_MAX + 1);
    if (!length || length > DEVICE_NTP_SERVER_MAX) return false;
    bool numeric = true;
    for (size_t i = 0; i < length; ++i) if ((server[i] < '0' || server[i] > '9') && server[i] != '.') numeric = false;
    if (numeric) {
        unsigned octets[4] = {0};
        unsigned index = 0, digits = 0;
        bool leading_zero = false;
        for (size_t i = 0; i <= length; ++i) {
            if (i == length || server[i] == '.') {
                if (!digits || index >= 4 || octets[index] > 255) return false;
                ++index; digits = 0; leading_zero = false;
            } else {
                if (digits && leading_zero) return false;
                if (!digits) leading_zero = server[i] == '0';
                if (index >= 4 || ++digits > 3) return false;
                octets[index] = octets[index] * 10 + (unsigned)(server[i] - '0');
            }
        }
        return index == 4 && octets[0] > 0 && octets[0] < 224 &&
            !(octets[0] == 255 && octets[1] == 255 && octets[2] == 255 && octets[3] == 255);
    }
    size_t limit = server[length - 1] == '.' ? length - 1 : length;
    size_t first = 0;
    for (size_t i = 0; i <= limit; ++i) {
        if (i == limit || server[i] == '.') {
            if (!valid_label(server + first, i - first)) return false;
            first = i + 1;
        }
    }
    return true;
}

bool device_maintenance_acquire(device_maintenance_t owner)
{
    if (owner < DEVICE_MAINTENANCE_OTA || owner > DEVICE_MAINTENANCE_USB) return false;
    portENTER_CRITICAL(&s_state_lock);
    bool acquired = s_state.maintenance == DEVICE_MAINTENANCE_NONE;
    if (acquired) s_state.maintenance = owner;
    portEXIT_CRITICAL(&s_state_lock);
    return acquired;
}

void device_maintenance_release(device_maintenance_t owner)
{
    portENTER_CRITICAL(&s_state_lock);
    if (owner != DEVICE_MAINTENANCE_NONE && s_state.maintenance == owner)
        s_state.maintenance = DEVICE_MAINTENANCE_NONE;
    portEXIT_CRITICAL(&s_state_lock);
}

static esp_err_t settings_lock(void)
{
    if (!s_initialized || !s_settings_mutex) return ESP_ERR_INVALID_STATE;
    return xSemaphoreTake(s_settings_mutex, pdMS_TO_TICKS(SETTINGS_WAIT_MS)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

static esp_err_t change_begin(void)
{
    if (!device_maintenance_acquire(DEVICE_MAINTENANCE_CONFIG)) return ESP_ERR_INVALID_STATE;
    esp_err_t err = settings_lock();
    if (err != ESP_OK) device_maintenance_release(DEVICE_MAINTENANCE_CONFIG);
    return err;
}

static esp_err_t change_end(esp_err_t err)
{
    xSemaphoreGive(s_settings_mutex);
    device_maintenance_release(DEVICE_MAINTENANCE_CONFIG);
    return err;
}

static esp_err_t persist(const settings_t *settings)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("focus_device", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, "settings", settings, sizeof(*settings));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static esp_err_t apply_hostname(const char *hostname)
{
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!ap || !sta) return ESP_ERR_INVALID_STATE;
    esp_err_t a = esp_netif_set_hostname(ap, hostname);
    esp_err_t b = esp_netif_set_hostname(sta, hostname);
    return a == ESP_OK ? b : a;
}

static void synchronized(struct timeval *tv)
{
    if (!tv) return;
    portENTER_CRITICAL(&s_state_lock);
    if (s_state.ntp_mode && tv->tv_sec >= (time_t)946684800) {
        s_state.clock_set = true;
        s_state.ntp_synced = true;
        s_state.last_sync = tv->tv_sec;
    }
    portEXIT_CRITICAL(&s_state_lock);
}

/* Caller holds settings mutex (or is single-threaded device_init). Never waits
 * for DNS, a response from a time server or a synchronization semaphore. */
static esp_err_t apply_ntp(const settings_t *settings)
{
    if (s_ntp_initialized) {
        esp_netif_sntp_deinit();
        s_ntp_initialized = false;
    }
    portENTER_CRITICAL(&s_state_lock);
    bool online = s_state.sta_online;
    uint32_t network_generation = s_state.network_generation;
    s_state.ntp_mode = settings->time_mode == DEVICE_TIME_NTP;
    s_state.ntp_running = false;
    s_state.ntp_synced = false;
    s_state.ntp_error = ESP_OK;
    portEXIT_CRITICAL(&s_state_lock);
    if (settings->time_mode != DEVICE_TIME_NTP) { s_applied_network_generation = network_generation; return ESP_OK; }
    snprintf(s_runtime_server, sizeof(s_runtime_server), "%s", settings->ntp_server);
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_runtime_server);
    config.start = false;
    config.wait_for_sync = false;
    config.sync_cb = synchronized;
    esp_err_t err = esp_netif_sntp_init(&config);
    if (err == ESP_OK) {
        s_ntp_initialized = true;
        if (online) err = esp_netif_sntp_start();
    }
    portENTER_CRITICAL(&s_state_lock);
    s_state.ntp_running = s_ntp_initialized && online && err == ESP_OK;
    s_state.ntp_error = err;
    portEXIT_CRITICAL(&s_state_lock);
    if (err == ESP_OK) s_applied_network_generation = network_generation;
    return err;
}

static esp_err_t apply_time_settings(const settings_t *candidate, const time_t *manual)
{
    settings_t previous = s_settings;
    struct timeval old_time = {0};
    bool old_clock_set;
    portENTER_CRITICAL(&s_state_lock); old_clock_set = s_state.clock_set; portEXIT_CRITICAL(&s_state_lock);
    if (manual && gettimeofday(&old_time, NULL) != 0) return ESP_FAIL;
    esp_err_t err = apply_ntp(candidate);
    if (err != ESP_OK) { apply_ntp(&previous); return err; }
    if (manual) {
        struct timeval requested = {.tv_sec = *manual, .tv_usec = 0};
        if (settimeofday(&requested, NULL) != 0) { apply_ntp(&previous); return ESP_FAIL; }
    }
    bool changed = !s_persisted || memcmp(candidate, &previous, sizeof(previous));
    if (changed) err = persist(candidate);
    if (err != ESP_OK) {
        if (manual && settimeofday(&old_time, NULL) != 0) {
            /* Clock rollback failed: expose the observed clock as changed. */
            portENTER_CRITICAL(&s_state_lock); s_state.clock_set = true; portEXIT_CRITICAL(&s_state_lock);
        } else {
            portENTER_CRITICAL(&s_state_lock); s_state.clock_set = old_clock_set; portEXIT_CRITICAL(&s_state_lock);
        }
        apply_ntp(&previous);
        return err;
    }
    s_settings = *candidate;
    s_persisted = true;
    if (manual) {
        portENTER_CRITICAL(&s_state_lock); s_state.clock_set = true; portEXIT_CRITICAL(&s_state_lock);
    }
    return ESP_OK;
}

static esp_err_t hostname_locked(char *out, size_t cap)
{
    esp_err_t err = ESP_OK;
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    const char *a = NULL, *b = NULL;
    if (!ap || !sta) err = ESP_ERR_INVALID_STATE;
    else if (esp_netif_get_hostname(ap, &a) != ESP_OK || esp_netif_get_hostname(sta, &b) != ESP_OK ||
             !a || !b || strcmp(a, b) || strcmp(a, s_settings.hostname)) err = ESP_ERR_INVALID_STATE;
    else if (strlen(a) >= cap) err = ESP_ERR_INVALID_SIZE;
    else snprintf(out, cap, "%s", a);
    return err;
}

esp_err_t device_get_hostname(char *out, size_t cap)
{
    if (!out || !cap) return ESP_ERR_INVALID_ARG;
    out[0] = 0;
    esp_err_t err = settings_lock();
    if (err != ESP_OK) return err;
    err = hostname_locked(out, cap);
    xSemaphoreGive(s_settings_mutex);
    return err;
}

bool device_is_ready(void)
{
    if (settings_lock() != ESP_OK) return false;
    char hostname[DEVICE_HOSTNAME_MAX + 1];
    bool ready = s_persisted && (s_settings.time_mode != DEVICE_TIME_NTP || s_ntp_initialized) &&
        hostname_locked(hostname, sizeof(hostname)) == ESP_OK;
    portENTER_CRITICAL(&s_state_lock); ready = ready && s_state.worker != NULL; portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_settings_mutex);
    return ready;
}

esp_err_t device_set_hostname(const char *hostname)
{
    if (!valid_hostname(hostname)) return ESP_ERR_INVALID_ARG;
    esp_err_t err = change_begin();
    if (err != ESP_OK) return err;
    bool changed = strcmp(hostname, s_settings.hostname) || !s_persisted;
    char current[DEVICE_HOSTNAME_MAX + 1];
    if (!changed && hostname_locked(current, sizeof(current)) == ESP_OK) return change_end(ESP_OK);
    settings_t candidate = s_settings;
    memset(candidate.hostname, 0, sizeof(candidate.hostname));
    snprintf(candidate.hostname, sizeof(candidate.hostname), "%s", hostname);
    err = apply_hostname(hostname);
    if (err == ESP_OK && changed) err = persist(&candidate);
    if (err == ESP_OK) { s_settings = candidate; s_persisted = true; }
    else apply_hostname(s_settings.hostname);
    return change_end(err);
}

esp_err_t device_get_ntp(device_ntp_config_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    esp_err_t err = settings_lock();
    if (err != ESP_OK) return err;
    memset(out, 0, sizeof(*out));
    snprintf(out->server, sizeof(out->server), "%s", s_settings.ntp_server);
    xSemaphoreGive(s_settings_mutex);
    return ESP_OK;
}

static esp_err_t configure_ntp(const char *server, int mode)
{
    if (!valid_ntp_server(server)) return ESP_ERR_INVALID_ARG;
    esp_err_t err = change_begin();
    if (err != ESP_OK) return err;
    settings_t candidate = s_settings;
    memset(candidate.ntp_server, 0, sizeof(candidate.ntp_server));
    snprintf(candidate.ntp_server, sizeof(candidate.ntp_server), "%s", server);
    if (mode >= 0) candidate.time_mode = (uint8_t)mode;
    err = apply_time_settings(&candidate, NULL);
    return change_end(err);
}

esp_err_t device_set_ntp(const char *server) { return configure_ntp(server, -1); }
esp_err_t device_configure_ntp(bool enabled, const char *server)
{
    return configure_ntp(server, enabled ? DEVICE_TIME_NTP : DEVICE_TIME_MANUAL);
}

static void time_locked(device_time_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->mode = s_settings.time_mode;
    snprintf(out->timezone, sizeof(out->timezone), "UTC0");
    out->utc = time(NULL);
    portENTER_CRITICAL(&s_state_lock);
    out->clock_set = s_state.clock_set;
    out->ntp_running = s_state.ntp_running;
    out->ntp_synced = s_state.ntp_synced;
    out->last_sync_utc = s_state.last_sync;
    out->last_ntp_error = s_state.ntp_error;
    portEXIT_CRITICAL(&s_state_lock);
}

esp_err_t device_get_time(device_time_status_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    esp_err_t err = settings_lock();
    if (err != ESP_OK) return err;
    time_locked(out);
    xSemaphoreGive(s_settings_mutex);
    return ESP_OK;
}

static bool leap(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }
static bool datetime_epoch(const device_datetime_t *date, time_t *epoch)
{
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (!date || date->year < 2000 || date->year > 2099 || date->month < 1 || date->month > 12 ||
        date->day < 1 || date->day > days[date->month - 1] + (date->month == 2 && leap(date->year)) ||
        date->hour < 0 || date->hour > 23 || date->minute < 0 || date->minute > 59 || date->second < 0 || date->second > 59) return false;
    int64_t total = 0;
    for (int year = 1970; year < date->year; ++year) total += 365 + leap(year);
    for (int month = 1; month < date->month; ++month) total += days[month - 1] + (month == 2 && leap(date->year));
    total += date->day - 1;
    int64_t seconds = total * 86400 + date->hour * 3600 + date->minute * 60 + date->second;
    *epoch = (time_t)seconds;
    return (int64_t)*epoch == seconds;
}

esp_err_t device_set_time(device_time_mode_t mode, bool daylight_savings,
                          const char *timezone, const device_datetime_t *utc)
{
    if (mode != DEVICE_TIME_MANUAL && mode != DEVICE_TIME_NTP) return ESP_ERR_INVALID_ARG;
    if (daylight_savings || (timezone && strcmp(timezone, "UTC0") && strcmp(timezone, "UTC"))) return ESP_ERR_NOT_SUPPORTED;
    time_t epoch = 0;
    if ((mode == DEVICE_TIME_MANUAL && !datetime_epoch(utc, &epoch)) || (mode == DEVICE_TIME_NTP && utc)) return ESP_ERR_INVALID_ARG;
    esp_err_t err = change_begin();
    if (err != ESP_OK) return err;
    settings_t candidate = s_settings;
    candidate.time_mode = (uint8_t)mode;
    err = apply_time_settings(&candidate, mode == DEVICE_TIME_MANUAL ? &epoch : NULL);
    return change_end(err);
}

void device_network_changed(bool sta_has_ip)
{
    portENTER_CRITICAL(&s_state_lock);
    if (s_state.sta_online != sta_has_ip) ++s_state.network_generation;
    s_state.sta_online = sta_has_ip;
    TaskHandle_t worker = s_state.worker;
    portEXIT_CRITICAL(&s_state_lock);
    if (worker) xTaskNotifyGive(worker);
}

void device_get_reboot_status(bool *pending, esp_err_t *last_error)
{
    portENTER_CRITICAL(&s_state_lock);
    if (pending) *pending = s_state.reboot_pending;
    if (last_error) *last_error = s_state.reboot_error;
    portEXIT_CRITICAL(&s_state_lock);
}

esp_err_t device_schedule_reboot(unsigned delay_ms)
{
    if (delay_ms < 500 || delay_ms > 10000) return ESP_ERR_INVALID_ARG;
    if (!s_initialized || !s_state.worker) return ESP_ERR_INVALID_STATE;
    if (!device_maintenance_acquire(DEVICE_MAINTENANCE_REBOOT)) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_state_lock);
    s_state.reboot_pending = true;
    s_state.reboot_error = ESP_OK;
    s_state.reboot_delay_ms = delay_ms;
    TaskHandle_t worker = s_state.worker;
    portEXIT_CRITICAL(&s_state_lock);
    xTaskNotifyGive(worker);
    return ESP_OK;
}

static void control_task(void *arg)
{
    (void)arg;
    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        portENTER_CRITICAL(&s_state_lock);
        bool reboot = s_state.reboot_pending;
        unsigned delay = s_state.reboot_delay_ms;
        portEXIT_CRITICAL(&s_state_lock);
        if (reboot) {
            esp_err_t err = camera_prepare_ota(10000);
            if (err == ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(delay));
                esp_restart();
            }
            /* camera_prepare_ota releases its camera gate itself on failure. */
            portENTER_CRITICAL(&s_state_lock);
            s_state.reboot_pending = false;
            s_state.reboot_error = err;
            portEXIT_CRITICAL(&s_state_lock);
            device_maintenance_release(DEVICE_MAINTENANCE_REBOOT);
            ESP_LOGW(TAG, "Scheduled reboot canceled: camera quiesce failed (%s)", esp_err_to_name(err));
        }
        if (settings_lock() != ESP_OK) continue;
        portENTER_CRITICAL(&s_state_lock);
        bool online = s_state.sta_online, running = s_state.ntp_running;
        uint32_t network_generation = s_state.network_generation;
        portEXIT_CRITICAL(&s_state_lock);
        if (s_settings.time_mode == DEVICE_TIME_NTP && (!s_ntp_initialized || online != running ||
            network_generation != s_applied_network_generation)) apply_ntp(&s_settings);
        xSemaphoreGive(s_settings_mutex);
    }
}

cJSON *device_status_json(void)
{
    char hostname[DEVICE_HOSTNAME_MAX + 1] = {0};
    device_ntp_config_t ntp = {0};
    device_time_status_t clock = {0};
    bool persisted = false;
    esp_err_t err = settings_lock();
    if (err == ESP_OK) {
        err = hostname_locked(hostname, sizeof(hostname));
        snprintf(ntp.server, sizeof(ntp.server), "%s", s_settings.ntp_server);
        time_locked(&clock);
        persisted = s_persisted;
        xSemaphoreGive(s_settings_mutex);
    }
    cJSON *json = cJSON_CreateObject();
    if (!json) return NULL;
    cJSON_AddBoolToObject(json, "ok", err == ESP_OK);
    if (err != ESP_OK) { cJSON_AddStringToObject(json, "error", esp_err_to_name(err)); return json; }
    cJSON_AddStringToObject(json, "hostname", hostname);
    cJSON_AddBoolToObject(json, "hostname_from_dhcp", false);
    cJSON_AddBoolToObject(json, "settings_persisted", persisted);
    cJSON *n = cJSON_AddObjectToObject(json, "ntp");
    cJSON *t = cJSON_AddObjectToObject(json, "time");
    cJSON *r = cJSON_AddObjectToObject(json, "reboot");
    if (!n || !t || !r) { cJSON_Delete(json); return NULL; }
    cJSON_AddBoolToObject(n, "enabled", clock.mode == DEVICE_TIME_NTP);
    cJSON_AddBoolToObject(n, "from_dhcp", false);
    cJSON_AddStringToObject(n, "server", ntp.server);
    cJSON_AddBoolToObject(n, "running", clock.ntp_running);
    cJSON_AddBoolToObject(n, "synced", clock.ntp_synced);
    cJSON_AddStringToObject(n, "last_error", esp_err_to_name(clock.last_ntp_error));
    cJSON_AddStringToObject(t, "mode", clock.mode == DEVICE_TIME_NTP ? "NTP" : "Manual");
    cJSON_AddStringToObject(t, "timezone", "UTC0");
    cJSON_AddBoolToObject(t, "daylight_savings", false);
    cJSON_AddBoolToObject(t, "clock_set", clock.clock_set);
    cJSON_AddNumberToObject(t, "utc_unix", (double)clock.utc);
    cJSON_AddNumberToObject(t, "last_sync_unix", (double)clock.last_sync_utc);
    struct tm parts;
    char utc[32] = {0};
    if (gmtime_r(&clock.utc, &parts) && !strftime(utc, sizeof(utc), "%Y-%m-%dT%H:%M:%SZ", &parts)) utc[0] = 0;
    cJSON_AddStringToObject(t, "utc", utc);
    bool pending;
    esp_err_t last;
    device_get_reboot_status(&pending, &last);
    cJSON_AddBoolToObject(r, "pending", pending);
    cJSON_AddStringToObject(r, "last_error", esp_err_to_name(last));
    return json;
}

esp_err_t device_init(void)
{
    if (s_initialized) return device_is_ready() ? ESP_OK : ESP_ERR_INVALID_STATE;
    s_settings_mutex = xSemaphoreCreateMutex();
    if (!s_settings_mutex) return ESP_ERR_NO_MEM;
    memset(&s_settings, 0, sizeof(s_settings));
    s_settings.version = SETTINGS_VERSION;
    s_settings.time_mode = DEVICE_TIME_NTP;
    char identity[7] = {0};
    network_identity(identity, sizeof(identity));
    snprintf(s_settings.hostname, sizeof(s_settings.hostname), "focus-%s", identity[0] ? identity : "device");
    snprintf(s_settings.ntp_server, sizeof(s_settings.ntp_server), "pool.ntp.org");
    nvs_handle_t handle;
    esp_err_t stored = nvs_open("focus_device", NVS_READWRITE, &handle);
    if (stored == ESP_OK) {
        settings_t loaded;
        size_t size = sizeof(loaded);
        stored = nvs_get_blob(handle, "settings", &loaded, &size);
        nvs_close(handle);
        if (stored == ESP_OK && size == sizeof(loaded) && loaded.version == SETTINGS_VERSION &&
            loaded.time_mode <= DEVICE_TIME_NTP && valid_hostname(loaded.hostname) && valid_ntp_server(loaded.ntp_server)) {
            s_settings = loaded;
            s_persisted = true;
        } else if (stored == ESP_ERR_NVS_NOT_FOUND) {
            stored = persist(&s_settings);
            s_persisted = stored == ESP_OK;
        } else if (stored == ESP_OK) stored = ESP_ERR_INVALID_RESPONSE;
    }
    esp_err_t hostname = apply_hostname(s_settings.hostname);
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info = {0};
    if (sta && esp_netif_is_netif_up(sta) && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr)
        device_network_changed(true);
    esp_err_t ntp = apply_ntp(&s_settings);
    s_initialized = true;
    TaskHandle_t worker = NULL;
    if (xTaskCreate(control_task, "focus_device", 4096, NULL, 3, &worker) != pdPASS) return ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&s_state_lock); s_state.worker = worker; portEXIT_CRITICAL(&s_state_lock);
    if (stored != ESP_OK) ESP_LOGW(TAG, "Device settings unavailable; using explicit defaults (%s)", esp_err_to_name(stored));
    if (ntp != ESP_OK) ESP_LOGW(TAG, "NTP client unavailable; AP and device services remain available (%s)", esp_err_to_name(ntp));
    if (stored != ESP_OK) return stored;
    if (hostname != ESP_OK) return hostname;
    return ntp;
}
