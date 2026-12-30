/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Runtime goggles platform and radio hardware guard.
 *
 * Even if a Goggles 3 (zv902) mod archive is force-installed onto untested
 * hardware such as Goggles N3 (zv300), flashing must refuse to run before
 * sending any DFU or radio commands.
 */
#ifndef RC_PLATFORM_GUARD_H
#define RC_PLATFORM_GUARD_H

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

static inline bool rc_str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static inline void rc_consider_identity(const char *val, bool *saw_zv300, bool *saw_zv902,
                                        char *fallback, size_t fallback_sz) {
    if (!val || !val[0]) return;
    if (rc_str_contains_ci(val, "zv300")) *saw_zv300 = true;
    if (rc_str_contains_ci(val, "zv902")) *saw_zv902 = true;
    if (fallback && fallback_sz && !fallback[0])
        snprintf(fallback, fallback_sz, "%.31s", val);
}

static inline void rc_scan_prop_file(const char *path, bool *saw_zv300, bool *saw_zv902,
                                     char *fallback, size_t fallback_sz) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    static const char *const keys[] = {
        "ro.product.device=",
        "ro.product.vendor.device=",
        "ro.build.product=",
        "ro.product.model=",
        "ro.product.vendor.model=",
    };
    while (fgets(line, sizeof line, f)) {
        for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
            size_t klen = strlen(keys[i]);
            if (strncmp(line, keys[i], klen) == 0) {
                char *val = line + klen;
                val[strcspn(val, "\r\n")] = '\0';
                rc_consider_identity(val, saw_zv300, saw_zv902, fallback, fallback_sz);
                break;
            }
        }
    }
    fclose(f);
}

/* Normalize runtime device identity into a canonical platform tag ("zv902", "zv300", ...).
 * Scans all identity properties so an earlier generic model string cannot mask the
 * real board tag, and always prioritizes zv300 if seen anywhere. */
static inline bool rc_detect_device_platform(char *out, size_t n) {
    if (!out || n == 0) return false;
    bool saw_zv300 = false, saw_zv902 = false;
    char fallback[48] = {0};

#ifdef TG_HOST
    const char *env = getenv("RC_TEST_DEVICE_PROP");
    if (env) {
        if (!env[0]) {
            snprintf(out, n, "unknown");
            return false;
        }
        rc_consider_identity(env, &saw_zv300, &saw_zv902, fallback, sizeof fallback);
        if (saw_zv300) { snprintf(out, n, "zv300"); return true; }
        if (saw_zv902) { snprintf(out, n, "zv902"); return true; }
        snprintf(out, n, "%s", fallback);
        return true;
    }
#endif
#if defined(__ANDROID__)
    static const char *const prop_keys[] = {
        "ro.product.device",
        "ro.product.vendor.device",
        "ro.build.product",
        "ro.product.model",
        "ro.product.vendor.model",
    };
    for (unsigned i = 0; i < sizeof prop_keys / sizeof prop_keys[0]; ++i) {
        char prop[PROP_VALUE_MAX] = {0};
        if (__system_property_get(prop_keys[i], prop) > 0)
            rc_consider_identity(prop, &saw_zv300, &saw_zv902, fallback, sizeof fallback);
    }
#endif
    rc_scan_prop_file("/system/build.prop", &saw_zv300, &saw_zv902, fallback, sizeof fallback);
    rc_scan_prop_file("/vendor/build.prop", &saw_zv300, &saw_zv902, fallback, sizeof fallback);

    if (saw_zv300) { snprintf(out, n, "zv300"); return true; }
    if (saw_zv902) { snprintf(out, n, "zv902"); return true; }
    if (fallback[0]) { snprintf(out, n, "%s", fallback); return true; }
    snprintf(out, n, "unknown");
    return false;
}

/*
 * Return true ONLY on hardware explicitly approved for nRF52810 flashing.
 * Currently ONLY DJI Goggles 3 (zv902) is allowed.
 *
 * Future Goggles N3 (zv300) support: do NOT enable zv300 here until N3
 * firmware, DFU recovery, and stock restore are all verified on N3 hardware.
 */
static inline bool rc_platform_flash_allowed(char *detected, size_t detected_sz) {
    char plat[48];
    bool known = rc_detect_device_platform(plat, sizeof plat);
    if (detected && detected_sz) snprintf(detected, detected_sz, "%s", plat);
    return known && strcmp(plat, "zv902") == 0;
}

/*
 * Secondary guard against stock get_version (0x00/0x01 -> 0x0e03) responses:
 * G3 stock radio reports "zv902 gfsk v00" at resp_data[2..]; N3 reports
 * "zv300 gfsk v00". Reject any response identifying zv300 or any non-zv902
 * GFSK radio hardware. (Custom RCBR or DFU silence does not contain "gfsk"
 * and is gated by rc_platform_flash_allowed() above.)
 */
static inline bool rc_radio_hw_allowed(const uint8_t *resp_data, uint32_t resp_len) {
    if (!resp_data || resp_len < 6u) return true;
    char text[40];
    uint32_t n = resp_len < sizeof text - 1u ? resp_len : (uint32_t)(sizeof text - 1u);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t c = resp_data[i];
        text[i] = (c >= 0x20u && c < 0x7fu) ? (char)c : ' ';
    }
    text[n] = '\0';
    if (rc_str_contains_ci(text, "zv300")) return false;
    if (rc_str_contains_ci(text, "gfsk") && !rc_str_contains_ci(text, "zv902")) return false;
    return true;
}

#endif
