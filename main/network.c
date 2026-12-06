/* Startup: NVS -> network_start() -> background AP+STA init. Web/ONVIF may
 * start before the Wi-Fi companion responds; all queries tolerate that state.
 * The owner uses a fixed eight-digit AP/protocol password; the WebUI is open. */
#include "app.h"
#include "device.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "focus_net";
static SemaphoreHandle_t s_operations;
static esp_netif_t *s_ap, *s_sta;
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool started, ready, ap_up, connected, connecting, configured, busy;
    char identity[7], ap_ssid[24], sta_ssid[33], sta_ip[16];
    int last_error, disconnect_reason;
} s_state;

static void identify(void)
{
    if (s_state.identity[0]) return;
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_BASE) != ESP_OK) {
        ESP_LOGE(TAG, "Cannot read stable device MAC");
        return;
    }
    snprintf(s_state.identity, sizeof(s_state.identity), "%02x%02x%02x", mac[3], mac[4], mac[5]);
    snprintf(s_state.ap_ssid, sizeof(s_state.ap_ssid), "Focus-%s", s_state.identity);
}

void network_identity(char *out, size_t cap)
{
    if (!out || !cap) return;
    identify();
    snprintf(out, cap, "%s", s_state.identity);
}

void network_ip(char *out, size_t cap)
{
    if (!out || !cap) return;
    portENTER_CRITICAL(&s_state_lock);
    snprintf(out, cap, "%s", s_state.connected ? s_state.sta_ip : "192.168.4.1");
    portEXIT_CRITICAL(&s_state_lock);
}

bool network_is_ready(void)
{
    portENTER_CRITICAL(&s_state_lock);
    bool started = s_state.ready && s_state.ap_up;
    portEXIT_CRITICAL(&s_state_lock);
    if (!started || !s_ap || !esp_netif_is_netif_up(s_ap)) return false;
    esp_netif_ip_info_t info = {0};
    if (esp_netif_get_ip_info(s_ap, &info) != ESP_OK || !info.ip.addr || !info.netmask.addr) return false;
    /* A successful esp_wifi_start() alone is not AP readiness. */
    portENTER_CRITICAL(&s_state_lock);
    bool ready = s_state.ready && s_state.ap_up;
    portEXIT_CRITICAL(&s_state_lock);
    return ready;
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    bool got_ip = base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && data;
    portENTER_CRITICAL(&s_state_lock);
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_START) s_state.ap_up = true;
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STOP) s_state.ap_up = false;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_state.connected = false;
        s_state.connecting = false;
        s_state.sta_ip[0] = 0;
        if (data) s_state.disconnect_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && data) {
        ip_event_got_ip_t *event = data;
        snprintf(s_state.sta_ip, sizeof(s_state.sta_ip), IPSTR, IP2STR(&event->ip_info.ip));
        s_state.connected = true;
        s_state.connecting = false;
        s_state.disconnect_reason = 0;
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        s_state.connected = false;
        s_state.sta_ip[0] = 0;
    }
    portEXIT_CRITICAL(&s_state_lock);
    if (got_ip) device_network_changed(true);
    if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
        (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) device_network_changed(false);
}

static bool valid_station(const char *ssid, const char *password)
{
    if (!ssid || !password) return false;
    size_t sn = strnlen(ssid, 33), pn = strnlen(password, 64);
    return sn >= 1 && sn <= 32 && (pn == 0 || (pn >= 8 && pn <= 63));
}

static bool load_station(wifi_config_t *config)
{
    nvs_handle_t handle;
    if (nvs_open("focus_net", NVS_READONLY, &handle) != ESP_OK) return false;
    char ssid[33] = {0}, password[64] = {0};
    size_t sn = sizeof(ssid), pn = sizeof(password);
    esp_err_t a = nvs_get_str(handle, "ssid", ssid, &sn);
    esp_err_t b = nvs_get_str(handle, "password", password, &pn);
    nvs_close(handle);
    bool valid = a == ESP_OK && b == ESP_OK && valid_station(ssid, password);
    if (valid) {
        memcpy(config->sta.ssid, ssid, strlen(ssid));
        memcpy(config->sta.password, password, strlen(password));
        config->sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        snprintf(s_state.sta_ssid, sizeof(s_state.sta_ssid), "%s", ssid);
    }
    memset(password, 0, sizeof(password));
    return valid;
}

static esp_err_t save_station(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("focus_net", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_str(handle, "ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(handle, "password", password);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t network_configure(const char *ssid, const char *password)
{
    if (!valid_station(ssid, password)) return ESP_ERR_INVALID_ARG;
    if (!s_operations || xSemaphoreTake(s_operations, 0) != pdTRUE) return ESP_ERR_TIMEOUT;
    portENTER_CRITICAL(&s_state_lock);
    bool ready = s_state.ready;
    s_state.busy = ready;
    portEXIT_CRITICAL(&s_state_lock);
    esp_err_t err = ready ? ESP_OK : ESP_ERR_INVALID_STATE;
    wifi_config_t config = {0}, previous = {0};
    if (ready) {
        memcpy(config.sta.ssid, ssid, strlen(ssid));
        memcpy(config.sta.password, password, strlen(password));
        config.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        err = esp_wifi_get_config(WIFI_IF_STA, &previous);
        if (err == ESP_OK) {
            esp_wifi_disconnect();
            err = esp_wifi_set_config(WIFI_IF_STA, &config);
        }
        if (err == ESP_OK) {
            err = save_station(ssid, password);
            if (err != ESP_OK) {
                /* Restore the previous working config when persistence fails. */
                esp_wifi_set_config(WIFI_IF_STA, &previous);
                if (previous.sta.ssid[0]) esp_wifi_connect();
            }
        }
        if (err == ESP_OK) {
            portENTER_CRITICAL(&s_state_lock);
            snprintf(s_state.sta_ssid, sizeof(s_state.sta_ssid), "%s", ssid);
            s_state.configured = true;
            s_state.connected = false;
            s_state.connecting = true;
            s_state.sta_ip[0] = 0;
            s_state.disconnect_reason = 0;
            portEXIT_CRITICAL(&s_state_lock);
            /* Acceptance means saved, not that DHCP/authentication succeeded. */
            esp_err_t connect_err = esp_wifi_connect();
            if (connect_err != ESP_OK) {
                portENTER_CRITICAL(&s_state_lock);
                s_state.connecting = false;
                s_state.last_error = connect_err;
                portEXIT_CRITICAL(&s_state_lock);
            }
        }
    }
    memset(&config, 0, sizeof(config));
    memset(&previous, 0, sizeof(previous));
    portENTER_CRITICAL(&s_state_lock);
    s_state.busy = false;
    if (err != ESP_OK) s_state.last_error = err;
    portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_operations);
    return err;
}

cJSON *network_status_json(void)
{
    bool ready, ap_up, connected, connecting, configured, busy;
    int error, reason;
    char ap_ssid[24], sta_ssid[33], ip[16];
    portENTER_CRITICAL(&s_state_lock);
    ready = s_state.ready; ap_up = s_state.ap_up; connected = s_state.connected;
    connecting = s_state.connecting; configured = s_state.configured; busy = s_state.busy;
    error = s_state.last_error; reason = s_state.disconnect_reason;
    memcpy(ap_ssid, s_state.ap_ssid, sizeof(ap_ssid));
    memcpy(sta_ssid, s_state.sta_ssid, sizeof(sta_ssid));
    memcpy(ip, s_state.sta_ip, sizeof(ip));
    portEXIT_CRITICAL(&s_state_lock);
    cJSON *json = cJSON_CreateObject();
    if (!json) return NULL;
    cJSON_AddBoolToObject(json, "ready", network_is_ready());
    cJSON_AddBoolToObject(json, "driver_ready", ready);
    cJSON_AddBoolToObject(json, "ap_up", ap_up);
    cJSON_AddStringToObject(json, "ap_ssid", ap_ssid);
    cJSON_AddStringToObject(json, "ap_ip", "192.168.4.1");
    cJSON_AddBoolToObject(json, "sta_configured", configured);
    cJSON_AddBoolToObject(json, "sta_connected", connected);
    cJSON_AddBoolToObject(json, "sta_connecting", connecting);
    cJSON_AddStringToObject(json, "sta_ssid", sta_ssid);
    cJSON_AddStringToObject(json, "sta_ip", connected ? ip : "");
    cJSON_AddBoolToObject(json, "busy", busy);
    cJSON_AddNumberToObject(json, "last_error", error);
    cJSON_AddNumberToObject(json, "disconnect_reason", reason);
    return json;
}

cJSON *network_scan_json(void)
{
    cJSON *json = cJSON_CreateObject();
    if (!json) return NULL;
    if (!s_operations || xSemaphoreTake(s_operations, 0) != pdTRUE) {
        cJSON_AddBoolToObject(json, "ok", false);
        cJSON_AddStringToObject(json, "error", "Wi-Fi is busy; retry shortly");
        return json;
    }
    portENTER_CRITICAL(&s_state_lock);
    bool ready = s_state.ready;
    s_state.busy = ready;
    portEXIT_CRITICAL(&s_state_lock);
    esp_err_t err = ready ? ESP_OK : ESP_ERR_INVALID_STATE;
    wifi_scan_config_t scan = {.show_hidden = false, .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active = {.min = 40, .max = 80}};
    wifi_ap_record_t *records = NULL;
    uint16_t count = 24;
    if (err == ESP_OK) err = esp_wifi_scan_start(&scan, true);
    if (err == ESP_OK) {
        records = calloc(count, sizeof(*records));
        if (!records) {
            esp_wifi_clear_ap_list();
            err = ESP_ERR_NO_MEM;
        } else err = esp_wifi_scan_get_ap_records(&count, records);
    }
    cJSON_AddBoolToObject(json, "ok", err == ESP_OK);
    if (err == ESP_OK) {
        cJSON *networks = cJSON_AddArrayToObject(json, "networks");
        for (unsigned i = 0; networks && i < count; ++i) {
            char ssid[33];
            memcpy(ssid, records[i].ssid, 32); ssid[32] = 0;
            cJSON *ap = cJSON_CreateObject();
            if (!ap) break;
            cJSON_AddStringToObject(ap, "ssid", ssid);
            cJSON_AddNumberToObject(ap, "rssi", records[i].rssi);
            cJSON_AddNumberToObject(ap, "channel", records[i].primary);
            cJSON_AddBoolToObject(ap, "secure", records[i].authmode != WIFI_AUTH_OPEN);
            cJSON_AddItemToArray(networks, ap);
        }
    } else cJSON_AddStringToObject(json, "error", ready ? "Wi-Fi scan failed; retry after connection settles" : "Wi-Fi companion is not ready");
    free(records);
    portENTER_CRITICAL(&s_state_lock);
    s_state.busy = false;
    portEXIT_CRITICAL(&s_state_lock);
    xSemaphoreGive(s_operations);
    return json;
}

static void console_task(void *arg)
{
    (void)arg;
    char line[32];
    printf("\nFocus: type setup for fixed AP/protocol details; WebUI requires no login.\n");
    while (true) {
        if (!fgets(line, sizeof(line), stdin)) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "setup")) {
            const char *secret = app_password();
            if (!secret) { printf("Fixed AP credentials unavailable.\n"); continue; }
            printf("\nAP SSID: %s\nAP password: %s\nWeb page: no login\nONVIF / RTSP: admin / 12345678\nAP page: http://192.168.4.1/\n", s_state.ap_ssid, secret);
        } else if (!strcmp(line, "status")) {
            cJSON *o=cJSON_CreateObject();
            if(o){cJSON_AddItemToObject(o,"network",network_status_json());cJSON_AddItemToObject(o,"camera",camera_status_json());char *s=cJSON_PrintUnformatted(o);if(s){printf("%s\n",s);free(s);}cJSON_Delete(o);}
        } else if (line[0]) printf("Type setup for login details, status for JSON status.\n");
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void network_task(void *arg)
{
    (void)arg;
    esp_err_t err;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init);
    if (err != ESP_OK) goto failed;
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL);
    if (err != ESP_OK) goto failed;
    err = esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL);
    if (err != ESP_OK) goto failed;
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) goto failed;
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) goto failed;
    const char *secret = app_password();
    if (!secret || !s_state.identity[0]) { err = ESP_ERR_INVALID_STATE; goto failed; }
    wifi_config_t ap = {0}, sta = {0};
    memcpy(ap.ap.ssid, s_state.ap_ssid, strlen(s_state.ap_ssid));
    ap.ap.ssid_len = strlen(s_state.ap_ssid);
    memcpy(ap.ap.password, secret, strlen(secret));
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    ap.ap.pmf_cfg.required = false;
    err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    memset(ap.ap.password, 0, sizeof(ap.ap.password));
    if (err != ESP_OK) goto failed;
    bool configured = load_station(&sta);
    if (configured) {
        err = esp_wifi_set_config(WIFI_IF_STA, &sta);
        memset(sta.sta.password, 0, sizeof(sta.sta.password));
        if (err != ESP_OK) goto failed;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) goto failed;
    /* This is a continuously powered video bridge. Modem sleep adds bursty
     * latency and can make H264 reference frames fall behind live capture. */
    esp_err_t power_save_error=esp_wifi_set_ps(WIFI_PS_NONE);
    if(power_save_error!=ESP_OK)ESP_LOGW(TAG,"Wi-Fi low-latency mode: %s",esp_err_to_name(power_save_error));
    portENTER_CRITICAL(&s_state_lock);
    s_state.ready = true;
    s_state.configured = configured;
    portEXIT_CRITICAL(&s_state_lock);
    ESP_LOGI(TAG, "AP active: %s at 192.168.4.1; local console command: setup", s_state.ap_ssid);
    TickType_t last_attempt = xTaskGetTickCount() - pdMS_TO_TICKS(15000);
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (xSemaphoreTake(s_operations, 0) != pdTRUE) continue;
        TickType_t now = xTaskGetTickCount();
        portENTER_CRITICAL(&s_state_lock);
        bool reconnect = s_state.configured && !s_state.connected && !s_state.connecting;
        portEXIT_CRITICAL(&s_state_lock);
        if (reconnect && (now - last_attempt) >= pdMS_TO_TICKS(15000)) {
            last_attempt = now;
            err = esp_wifi_connect();
            portENTER_CRITICAL(&s_state_lock);
            s_state.connecting = err == ESP_OK;
            s_state.last_error = err;
            portEXIT_CRITICAL(&s_state_lock);
        }
        xSemaphoreGive(s_operations);
    }
failed:
    portENTER_CRITICAL(&s_state_lock);
    s_state.last_error = err;
    portEXIT_CRITICAL(&s_state_lock);
    ESP_LOGE(TAG, "Wi-Fi unavailable (%s); USB/web tasks remain alive", esp_err_to_name(err));
    vTaskDelete(NULL);
}

void network_start(void)
{
    if (s_state.started) return;
    s_state.started = true;
    identify();
    /* lwIP and its event loop must exist before main starts HTTP/RTSP/WS-D. */
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) { s_state.last_error = err; return; }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) { s_state.last_error = err; return; }
    s_ap = esp_netif_create_default_wifi_ap();
    s_sta = esp_netif_create_default_wifi_sta();
    if (!s_ap || !s_sta) { s_state.last_error = ESP_ERR_NO_MEM; return; }
    s_operations = xSemaphoreCreateMutex();
    if (!s_operations) { s_state.last_error = ESP_ERR_NO_MEM; return; }
    if (xTaskCreate(network_task, "focus_wifi", 6144, NULL, 4, NULL) != pdPASS)
        s_state.last_error = ESP_ERR_NO_MEM;
    if (xTaskCreate(console_task, "focus_setup", 3072, NULL, 2, NULL) != pdPASS)
        ESP_LOGE(TAG, "Cannot start local setup console");
}
