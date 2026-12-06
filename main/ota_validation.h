#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ESP application header + first segment header + esp_app_desc_t. Explicit
 * little-endian reads keep malformed/unaligned input out of native structs. */
#define FOCUS_OTA_PREFIX_SIZE (24u + 8u + 256u)
static inline uint16_t focus_ota_u16(const uint8_t *p) { return (uint16_t)(p[0] | (unsigned)p[1] << 8); }
static inline uint32_t focus_ota_u32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline const char *focus_ota_profile(const char version[32]) {
    if (!memchr(version, 0, 32)) return NULL;
    const char *p = strchr(version, '+');
    if (!p || p == version || !p[1] || strchr(p + 1, '+')) return NULL;
    const char *const allowed[] = {"stamp_p4", "stamp_p4_rev3", "stamp_p4_usbc", "esp32s3", "stamp_s3bat", "esp32s31"};
    for (unsigned i = 0; i < sizeof(allowed)/sizeof(allowed[0]); ++i)
        if (!strcmp(p + 1, allowed[i])) return p + 1;
    return NULL;
}
static inline const char *focus_ota_validate_prefix(const uint8_t *p, size_t n,
        const char *profile, unsigned chip_id, unsigned chip_revision, uint32_t secure_version) {
    if (n < FOCUS_OTA_PREFIX_SIZE) return "Application header is incomplete";
    if (p[0] != 0xe9 || !p[1] || p[1] > 16 || p[23] != 1)
        return "A standalone ESP application with appended SHA-256 is required";
    if (focus_ota_u16(p + 12) != chip_id) return "Firmware chip does not match this device";
    unsigned min = focus_ota_u16(p + 15), max = focus_ota_u16(p + 17);
    if (chip_revision < min || (max != 0 && max != 65535 && chip_revision > max))
        return "Firmware chip revision does not match this device";
    if (focus_ota_u32(p + 28) < 256 || focus_ota_u32(p + 32) != 0xabcd5432)
        return "ESP application description is missing";
    if (focus_ota_u32(p + 36) != secure_version) return "Firmware security version differs";
    if (!memchr(p + 80, 0, 32) || strcmp((const char *)p + 80, "kandao_bridge"))
        return "Firmware application family does not match";
    const char *incoming = focus_ota_profile((const char *)p + 48);
    if (!profile || !incoming || strcmp(incoming, profile))
        return "Firmware board profile does not match this device";
    return NULL;
}
