/* Open local-network OTA, per owner request. The custom header and strict
 * browser Origin check prevent cross-site form uploads without a login. They
 * are not authentication against other devices on the owner's LAN. */
#ifndef OTA_HOST_TEST
#include "ota.h"
#include "device.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif
#include "ota_validation.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#if defined(CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK) && CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
#error "Focus OTA must not enable eFuse anti-rollback writes"
#endif

static const char *TAG = "focus_ota";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool busy, reboot_required, boot_pending, boot_checked, routes_ready;
    const char *state;
    size_t received, total;
    char error[160];
    char candidate_version[32];
} s_ota = {.state = "idle"};

bool ota_is_ready(void) {
    portENTER_CRITICAL(&s_lock); bool ready = s_ota.routes_ready; portEXIT_CRITICAL(&s_lock);
    return ready;
}
bool ota_update_active(void) {
    portENTER_CRITICAL(&s_lock); bool busy = s_ota.busy; portEXIT_CRITICAL(&s_lock);
    return busy;
}
static bool layout_available(void) {
    const esp_partition_t *a = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *b = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    const esp_partition_t *data = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    return a && b && data && a->address == 0x220000 && b->address == 0x420000 &&
        a->size == 0x200000 && b->size == 0x200000 && data->address == 0x210000 && data->size == 0x2000;
}
static bool rollback_enabled(void) {
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    return true;
#else
    return false;
#endif
}
cJSON *ota_status_json(void) {
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition(), *boot = esp_ota_get_boot_partition();
    const char *profile = focus_ota_profile(app->version);
    bool busy, reboot, pending, checked; size_t received, total; const char *state; char error[160], candidate[32];
    portENTER_CRITICAL(&s_lock);
    busy = s_ota.busy; reboot = s_ota.reboot_required; pending = s_ota.boot_pending;
    checked = s_ota.boot_checked;
    received = s_ota.received; total = s_ota.total; state = s_ota.state;
    memcpy(error, s_ota.error, sizeof(error));
    memcpy(candidate, s_ota.candidate_version, sizeof(candidate));
    portEXIT_CRITICAL(&s_lock);
    cJSON_AddBoolToObject(j, "ok", true);
    cJSON_AddStringToObject(j, "version", app->version);
    cJSON_AddStringToObject(j, "profile", profile ? profile : "unknown");
    cJSON_AddStringToObject(j, "running_partition", running ? running->label : "unknown");
    cJSON_AddStringToObject(j, "boot_partition", boot ? boot->label : "unknown");
    cJSON_AddBoolToObject(j, "available", profile && rollback_enabled() && layout_available());
    cJSON_AddBoolToObject(j, "rollback_enabled", rollback_enabled());
    cJSON_AddBoolToObject(j, "boot_pending_verify", pending);
    cJSON_AddBoolToObject(j, "boot_checked", checked);
    cJSON_AddBoolToObject(j, "busy", busy);
    cJSON_AddStringToObject(j, "state", state);
    cJSON_AddNumberToObject(j, "received", received);
    cJSON_AddNumberToObject(j, "total", total);
    cJSON_AddNumberToObject(j, "progress", total ? (received * 100 / total) : 0);
    cJSON_AddStringToObject(j, "error", error);
    cJSON_AddStringToObject(j, "candidate_version", candidate);
    cJSON_AddNumberToObject(j, "max_image_bytes", 0x200000);
    cJSON_AddBoolToObject(j, "reboot_required", reboot);
    return j;
}
static esp_err_t json_response(httpd_req_t *req, const char *status, const char *error) {
    cJSON *j = ota_status_json();
    if (!j) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    if (error) {
        cJSON_ReplaceItemInObjectCaseSensitive(j, "ok", cJSON_CreateBool(false));
        cJSON_ReplaceItemInObjectCaseSensitive(j, "error", cJSON_CreateString(error));
    }
    char *body = cJSON_PrintUnformatted(j); cJSON_Delete(j);
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    esp_err_t e = httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    free(body); return e;
}
static esp_err_t reject(httpd_req_t *req, const char *status, const char *error) {
    esp_err_t e = json_response(req, status, error);
    if (req->content_len) httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    return e;
}
static bool guarded_request(httpd_req_t *req) {
    char header[8];
    if (httpd_req_get_hdr_value_len(req, "X-Focus-OTA") != 1 ||
        httpd_req_get_hdr_value_str(req, "X-Focus-OTA", header, sizeof(header)) != ESP_OK || strcmp(header, "1")) return false;
    size_t n = httpd_req_get_hdr_value_len(req, "Origin");
    if (n) {
        char origin[160], host[136], expected[160];
        size_t hn = httpd_req_get_hdr_value_len(req, "Host");
        if (n >= sizeof(origin) || !hn || hn >= sizeof(host) ||
            httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
            httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
        /* Do not normalize or accept suffix matches: http://host.evil differs. */
        snprintf(expected, sizeof(expected), "http://%s", host);
        if (strcmp(origin, expected)) return false;
    }
    n = httpd_req_get_hdr_value_len(req, "Sec-Fetch-Site");
    if (n) {
        char site[24];
        if (n >= sizeof(site) || httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", site, sizeof(site)) != ESP_OK ||
            (strcmp(site, "same-origin") && strcmp(site, "none"))) return false;
    }
    return true;
}
static void state(const char *phase, size_t received) {
    portENTER_CRITICAL(&s_lock); s_ota.state = phase; s_ota.received = received; portEXIT_CRITICAL(&s_lock);
}
static void fail_upload(const char *error) {
    portENTER_CRITICAL(&s_lock);
    snprintf(s_ota.error, sizeof(s_ota.error), "%s", error);
    s_ota.state = "failed"; s_ota.busy = false; s_ota.reboot_required = false;
    s_ota.candidate_version[0] = 0;
    portEXIT_CRITICAL(&s_lock);
}
static int receive(httpd_req_t *req, uint8_t *out, size_t count, int64_t deadline) {
    if (esp_timer_get_time() >= deadline) return HTTPD_SOCK_ERR_TIMEOUT;
    return httpd_req_recv(req, (char *)out, count);
}
static void upload_worker(void *arg) {
    httpd_req_t *req = arg;
    const char *error = NULL, *http_status = "400 Bad Request";
    uint8_t *buffer = malloc(4096);
    esp_ota_handle_t handle = 0;
    bool begun = false, camera_paused = false;
    size_t got = 0;
    int64_t deadline = esp_timer_get_time() + 180000000;
    const esp_partition_t *running = esp_ota_get_running_partition(), *boot = esp_ota_get_boot_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!buffer) { error = "No upload buffer available"; http_status = "503 Service Unavailable"; goto done; }
    if (!running || !boot || !next || next->type != ESP_PARTITION_TYPE_APP ||
        next->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_0 || next->subtype > ESP_PARTITION_SUBTYPE_APP_OTA_15 ||
        next->address == running->address || (boot->address != running->address && next->address == boot->address) || req->content_len > next->size) {
        error = "No inactive application partition available"; http_status = "409 Conflict"; goto done;
    }
    /* Read/validate descriptor before erasing anything or pausing the camera. */
    while (got < FOCUS_OTA_PREFIX_SIZE) {
        int n = receive(req, buffer + got, FOCUS_OTA_PREFIX_SIZE - got, deadline);
        if (n <= 0) { error = "Upload header was interrupted or timed out"; http_status = "408 Request Timeout"; goto done; }
        got += (size_t)n; state("preparing", got);
    }
    esp_image_header_t current_header;
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    if (esp_partition_read(running, 0, &current_header, sizeof(current_header)) != ESP_OK) {
        error = "Cannot read running application header"; http_status = "503 Service Unavailable"; goto done;
    }
    const esp_app_desc_t *app = esp_app_get_description();
    error = focus_ota_validate_prefix(buffer, got, focus_ota_profile(app->version), current_header.chip_id, chip.revision, app->secure_version);
    if (error) goto done;
    char candidate_version[32]; memcpy(candidate_version, buffer + 48, sizeof(candidate_version));
    camera_paused = true; /* prepare may partially pause before returning failure */
    if (camera_prepare_ota(4000) != ESP_OK) {
        /* One bounded software re-enumeration, then retry the same safety gate.
         * A reset alone never authorizes Flash writes. */
        if (camera_recover_usb(10000) != ESP_OK || camera_prepare_ota(4000) != ESP_OK) {
            error = "USB recovery could not establish a safely stopped camera";
            http_status = "503 Service Unavailable"; goto done;
        }
    }
    if (esp_ota_begin(next, req->content_len, &handle) != ESP_OK) {
        error = "Cannot begin writing inactive firmware slot"; http_status = "503 Service Unavailable"; goto done;
    }
    begun = true;
    if (esp_ota_write(handle, buffer, got) != ESP_OK) { error = "Firmware write failed"; http_status = "503 Service Unavailable"; goto done; }
    state("receiving", got);
    while (got < req->content_len) {
        size_t want = req->content_len - got; if (want > 4096) want = 4096;
        int n = receive(req, buffer, want, deadline);
        if (n <= 0) { error = "Upload was interrupted or timed out; previous firmware retained"; http_status = "408 Request Timeout"; goto done; }
        if (esp_ota_write(handle, buffer, (size_t)n) != ESP_OK) { error = "Firmware write failed"; http_status = "503 Service Unavailable"; goto done; }
        got += (size_t)n; state("receiving", got);
    }
    state("verifying", got);
    esp_err_t e = esp_ota_end(handle); begun = false; /* end consumes even on error */
    if (e != ESP_OK) { error = "ESP application integrity verification failed"; goto done; }
    /* esp_ota_end validates checksums/hash/chip/revision; explicit image length
     * additionally rejects appended junk, concatenated or merged flash files. */
    esp_image_metadata_t meta = {0};
    esp_partition_pos_t pos = {.offset = next->address, .size = next->size};
    if (esp_image_verify(ESP_IMAGE_VERIFY, &pos, &meta) != ESP_OK || meta.image_len != got) {
        error = "Application length or SHA-256 verification failed"; goto done;
    }
    if (esp_ota_set_boot_partition(next) != ESP_OK) { error = "Cannot select verified application for next boot"; http_status = "503 Service Unavailable"; goto done; }
    portENTER_CRITICAL(&s_lock);
    s_ota.state = "ready"; s_ota.reboot_required = true;
    memcpy(s_ota.candidate_version, candidate_version, sizeof(candidate_version));
    portEXIT_CRITICAL(&s_lock);
done:
    if (begun) esp_ota_abort(handle);
    free(buffer);
    if (error) {
        if (camera_paused) camera_resume_after_ota();
        fail_upload(error);
        device_maintenance_release(DEVICE_MAINTENANCE_OTA);
        ESP_LOGW(TAG, "OTA failed: %s", error);
        reject(req, http_status, error);
    } else json_response(req, "200 OK", NULL);
    httpd_req_async_handler_complete(req);
    vTaskDelete(NULL);
}
static esp_err_t upload_handler(httpd_req_t *req) {
    if (!guarded_request(req)) return reject(req, "403 Forbidden", "Same-origin request and X-Focus-OTA: 1 are required");
    char type[64]; size_t n = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (!n || n >= sizeof(type) || httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcasecmp(type, "application/octet-stream")) return reject(req, "415 Unsupported Media Type", "Upload a raw application/octet-stream binary");
    if (req->content_len < FOCUS_OTA_PREFIX_SIZE + 32) return reject(req, "400 Bad Request", "Application binary is too short");
    if (req->content_len > 0x200000) return reject(req, "413 Payload Too Large", "Application exceeds the 2 MiB firmware slot");
    if (!rollback_enabled() || !layout_available() || !focus_ota_profile(esp_app_get_description()->version))
        return reject(req, "503 Service Unavailable", "This firmware lacks the required OTA layout, rollback or board profile");
    portENTER_CRITICAL(&s_lock);
    bool busy = s_ota.busy || s_ota.boot_pending || !s_ota.boot_checked;
    if (!busy) {
        s_ota.busy = true; s_ota.state = "preparing"; s_ota.received = 0;
        s_ota.total = req->content_len; s_ota.error[0] = 0; s_ota.candidate_version[0] = 0; s_ota.reboot_required = false;
    }
    portEXIT_CRITICAL(&s_lock);
    if (busy) return reject(req, "409 Conflict", "An update or first-boot verification is active; reboot a ready update before retrying");
    if (!device_maintenance_acquire(DEVICE_MAINTENANCE_OTA)) {
        fail_upload("Another device maintenance operation is active");
        return reject(req, "409 Conflict", "Another device maintenance operation is active");
    }
    httpd_req_t *async = NULL;
    if (httpd_req_async_handler_begin(req, &async) == ESP_OK &&
        xTaskCreate(upload_worker, "focus_ota", 8192, async, 3, NULL) == pdPASS) return ESP_OK;
    fail_upload("No firmware upload worker available");
    device_maintenance_release(DEVICE_MAINTENANCE_OTA);
    if (async) {
        reject(async, "503 Service Unavailable", "No firmware upload worker available");
        httpd_req_async_handler_complete(async); return ESP_OK;
    }
    return reject(req, "503 Service Unavailable", "No firmware upload worker available");
}
static void reboot_failed(bool was_ready, const char *error) {
    if (!was_ready) device_maintenance_release(DEVICE_MAINTENANCE_REBOOT);
    portENTER_CRITICAL(&s_lock);
    s_ota.busy = was_ready; s_ota.state = was_ready ? "ready" : "failed";
    snprintf(s_ota.error, sizeof(s_ota.error), "%s", error);
    portEXIT_CRITICAL(&s_lock);
}
static void reboot_worker(void *arg) {
    httpd_req_t *req = arg;
    portENTER_CRITICAL(&s_lock); bool was_ready = s_ota.reboot_required; portEXIT_CRITICAL(&s_lock);
    /* Waiting for the USB tasks must never occupy the HTTP control task. */
    if (!was_ready && camera_prepare_ota(4000) != ESP_OK) {
        camera_resume_after_ota();
        reboot_failed(false, "Camera could not stop safely for reboot");
        reject(req, "503 Service Unavailable", "Camera could not stop safely for reboot");
        httpd_req_async_handler_complete(req);
        vTaskDelete(NULL); return;
    }
    json_response(req, "200 OK", NULL);
    httpd_req_async_handler_complete(req);
    vTaskDelay(pdMS_TO_TICKS(750));
    esp_restart(); vTaskDelete(NULL);
}
static esp_err_t reboot_handler(httpd_req_t *req) {
    if (!guarded_request(req)) return reject(req, "403 Forbidden", "Same-origin request and X-Focus-OTA: 1 are required");
    if (req->content_len) return reject(req, "400 Bad Request", "Reboot request must have an empty body");
    portENTER_CRITICAL(&s_lock);
    bool busy = s_ota.busy && (!s_ota.reboot_required || strcmp(s_ota.state, "ready"));
    bool pending = s_ota.boot_pending || !s_ota.boot_checked;
    bool was_ready = s_ota.reboot_required;
    if (!busy && !pending) { s_ota.busy = true; s_ota.state = "rebooting"; s_ota.error[0] = 0; }
    portEXIT_CRITICAL(&s_lock);
    if (busy || pending) return reject(req, "409 Conflict", "Firmware writing or first-boot verification is active");
    if (!was_ready && !device_maintenance_acquire(DEVICE_MAINTENANCE_REBOOT)) {
        portENTER_CRITICAL(&s_lock); s_ota.busy = false; s_ota.state = "failed"; portEXIT_CRITICAL(&s_lock);
        return reject(req, "409 Conflict", "Another device maintenance operation is active");
    }
    httpd_req_t *async = NULL;
    if (httpd_req_async_handler_begin(req, &async) == ESP_OK &&
        xTaskCreate(reboot_worker, "focus_restart", 4096, async, 3, NULL) == pdPASS) return ESP_OK;
    reboot_failed(was_ready, "No reboot worker available");
    if (async) {
        reject(async, "503 Service Unavailable", "No reboot worker available");
        httpd_req_async_handler_complete(async); return ESP_OK;
    }
    return reject(req, "503 Service Unavailable", "No reboot worker available");
}
static esp_err_t status_handler(httpd_req_t *req) { return json_response(req, "200 OK", NULL); }
void ota_register(httpd_handle_t server) {
    const httpd_uri_t routes[] = {
        {.uri = "/api/ota", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = upload_handler},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = reboot_handler}
    };
    bool ready = true;
    for (unsigned i = 0; i < sizeof(routes)/sizeof(routes[0]); ++i)
        if (httpd_register_uri_handler(server, &routes[i]) != ESP_OK) ready = false;
    portENTER_CRITICAL(&s_lock); s_ota.routes_ready = ready; portEXIT_CRITICAL(&s_lock);
    if (!ready) ESP_LOGE(TAG, "OTA routes could not be registered");
}
static void boot_check_worker(void *arg) {
    (void)arg;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t boot_state;
    esp_err_t state_error = running ? esp_ota_get_state_partition(running, &boot_state) : ESP_ERR_INVALID_STATE;
    bool ota_app = running && running->type == ESP_PARTITION_TYPE_APP &&
        running->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_0 && running->subtype <= ESP_PARTITION_SUBTYPE_APP_OTA_15;
    bool state_known = running && (!ota_app || state_error == ESP_OK);
    bool pending = state_error == ESP_OK && boot_state == ESP_OTA_IMG_PENDING_VERIFY;
    portENTER_CRITICAL(&s_lock); s_ota.boot_pending = pending; portEXIT_CRITICAL(&s_lock);
    unsigned stable = 0;
    /* Pending OTA must prove readiness promptly or roll back. A factory/valid
     * image has no previous trial to roll back; allow a slow C6/AP cold start
     * to become ready later instead of permanently disabling future uploads. */
    for (unsigned elapsed = 0; !pending || elapsed < 30; ++elapsed) {
        if (web_is_ready() && network_is_ready() && ota_is_ready() && onvif_is_ready() && device_is_ready()) ++stable; else stable = 0;
        if (stable == 3) break;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    bool healthy = stable >= 3 && state_known;
    if (pending && healthy) healthy = esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
    portENTER_CRITICAL(&s_lock);
    s_ota.boot_checked = healthy;
    if (healthy) s_ota.boot_pending = false;
    else snprintf(s_ota.error, sizeof(s_ota.error), "First-boot service or OTA-state verification failed");
    portEXIT_CRITICAL(&s_lock);
    if (pending && !healthy) {
        ESP_LOGE(TAG, "OTA first boot failed AP/Web/ONVIF/OTA readiness; rolling back");
        if (esp_ota_mark_app_invalid_rollback_and_reboot() != ESP_OK) esp_restart();
    } else if (!healthy) ESP_LOGE(TAG, "AP/Web/ONVIF/OTA readiness failed; uploads disabled");
    vTaskDelete(NULL);
}
void ota_boot_check_start(void) {
    if (xTaskCreate(boot_check_worker, "focus_ota_boot", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "No OTA boot verification worker; image remains unconfirmed");
        /* An OTA image must not remain indefinitely pending without diagnostics. */
        const esp_partition_t *running = esp_ota_get_running_partition();
        esp_ota_img_states_t status;
        if (running && esp_ota_get_state_partition(running, &status) == ESP_OK && status == ESP_OTA_IMG_PENDING_VERIFY)
            if (esp_ota_mark_app_invalid_rollback_and_reboot() != ESP_OK) esp_restart();
    }
}
