/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "channels.h"
#include "tgc.h"

/* Keys of earlier versions, which stored only the four sticks. */
static const char *const legacy_keys[RC_STICK_COUNT] = {"roll_ch", "pitch_ch", "throttle_ch", "yaw_ch"};
static const char *const inv_keys[RC_STICK_COUNT] = {"roll_inv", "pitch_inv", "throttle_inv", "yaw_inv"};

static void format_mac(const uint8_t addr[6], char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
}

static bool parse_mac(const char *s, uint8_t addr[6]) {
    unsigned v[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6)
        return false;
    for (int i = 0; i < 6; ++i) addr[i] = (uint8_t)v[i];
    return true;
}

void rc_config_defaults(rc_config *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->saved_type = 1;
    cfg->tx_rate_hz = 100;
    rc_mapping_reset(cfg);
}

static void config_dir(char *out, size_t n, bool make_dir) {
    tgc_join(out, n, TG_PATH_DATA, "rc_bridge");
    if (make_dir) (void)tgc_mkdirs(out, 0755);
}

static void config_path(char *out, size_t n, bool make_dir) {
    char dir[TGC_PATH_MAX];
    config_dir(dir, sizeof dir, make_dir);
    snprintf(out, n, "%s/config.txt", dir);
}

static void profile_path(char *out, size_t n, const char *key, bool make_dir) {
    char dir[TGC_PATH_MAX], pdir[TGC_PATH_MAX];
    config_dir(dir, sizeof dir, make_dir);
    snprintf(pdir, sizeof pdir, "%s/profiles", dir);
    if (make_dir) (void)tgc_mkdirs(pdir, 0755);
    snprintf(out, n, "%s/%s.txt", pdir, key);
}

static bool valid_profile_key(const char *s) {
    if (!s || !s[0]) return false;
    size_t len = 0;
    for (const char *p = s; *p; ++p, ++len) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return len < RC_PROFILE_MAX;
}

void rc_profile_key(rc_transport transport, const char *mac, const char *name,
                    char *out, size_t size) {
    if (!out || size == 0) return;
    if (transport == RC_TRANSPORT_BLE) {
        char hex[24];
        size_t n = 0;
        if (mac) {
            for (const char *p = mac; *p && n + 1 < sizeof hex; ++p) {
                unsigned char c = (unsigned char)*p;
                if (isxdigit(c)) hex[n++] = (char)tolower(c);
            }
        }
        hex[n] = '\0';
        snprintf(out, size, "ble_%s", n ? hex : "default");
        return;
    }

    /* USB: combine VID:PID (from mac "USB:VVVV:PPPP") and sanitized product name so
     * different EdgeTX radios sharing the same VID:PID (1209:4F54) get distinct profiles. */
    char id[16];
    size_t id_n = 0;
    if (mac) {
        const char *p = mac;
        if (strncasecmp(p, "USB:", 4) == 0) p += 4;
        else if (strcasecmp(p, "USB") == 0) p += 3;
        for (; *p && id_n + 1 < sizeof id; ++p) {
            unsigned char c = (unsigned char)*p;
            if (isxdigit(c)) id[id_n++] = (char)tolower(c);
        }
    }
    id[id_n] = '\0';

    char slug[25];
    size_t sl_n = 0;
    bool prev_sep = true;
    if (name) {
        for (const char *p = name; *p && sl_n + 1 < sizeof slug; ++p) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c)) {
                slug[sl_n++] = (char)tolower(c);
                prev_sep = false;
            } else if (!prev_sep) {
                slug[sl_n++] = '_';
                prev_sep = true;
            }
        }
    }
    while (sl_n > 0 && slug[sl_n - 1] == '_') --sl_n;
    slug[sl_n] = '\0';

    if (id_n && sl_n) snprintf(out, size, "usb_%s_%s", id, slug);
    else if (id_n) snprintf(out, size, "usb_%s", id);
    else if (sl_n) snprintf(out, size, "usb_%s", slug);
    else snprintf(out, size, "usb_default");
}

static bool save_profile_file(const rc_config *cfg) {
    if (!valid_profile_key(cfg->active_profile)) return true;
    char path[TGC_PATH_MAX], buf[1024];
    profile_path(path, sizeof path, cfg->active_profile, true);
    int n = 0;
    for (int o = 0; o < RC_OUT_CHANNELS && n >= 0 && (size_t)n < sizeof buf; ++o)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "ch%d=%d\nch%d_rev=%d\n",
                      o + 1, cfg->source[o], o + 1, cfg->reversed[o] ? 1 : 0);
    return n > 0 && (size_t)n < sizeof buf && tgc_write_str(path, buf) == 0;
}

static bool load_profile_file(rc_config *cfg, const char *key) {
    if (!valid_profile_key(key)) return false;
    char path[TGC_PATH_MAX], buf[1024];
    profile_path(path, sizeof path, key, false);
    if (tgc_read(path, buf, sizeof buf) <= 0) return false;
    rc_mapping_reset(cfg);
    char *save = NULL;
    for (char *line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        int ch;
        if (sscanf(k, "ch%d_rev", &ch) == 1 && strstr(k, "_rev") && ch >= 1 && ch <= RC_OUT_CHANNELS) {
            cfg->reversed[ch - 1] = atoi(v) != 0;
        } else if (sscanf(k, "ch%d", &ch) == 1 && ch >= 1 && ch <= RC_OUT_CHANNELS) {
            int src = atoi(v);
            cfg->source[ch - 1] = src >= 0 && src < RC_MAX_CHANNELS ? src : -1;
        }
    }
    rc_mapping_normalize(cfg);
    return true;
}

bool rc_config_select_profile(rc_config *cfg, rc_transport transport,
                              const char *mac, const char *name) {
    char key[RC_PROFILE_MAX];
    rc_profile_key(transport, mac, name, key, sizeof key);
    if (strcmp(cfg->active_profile, key) == 0) return false;

    if (load_profile_file(cfg, key)) {
        snprintf(cfg->active_profile, sizeof cfg->active_profile, "%s", key);
        tgc_log('I', "rc_bridge", "Loaded channel profile: %s", key);
        return true;
    }

    if (!cfg->active_profile[0]) {
        /* First run after upgrading from legacy config.txt: preserve existing mapping. */
        snprintf(cfg->active_profile, sizeof cfg->active_profile, "%s", key);
        (void)save_profile_file(cfg);
        tgc_log('I', "rc_bridge", "Migrated channel profile: %s", key);
        return true;
    }

    rc_mapping_reset(cfg);
    snprintf(cfg->active_profile, sizeof cfg->active_profile, "%s", key);
    tgc_log('I', "rc_bridge", "New controller profile (defaults): %s", key);
    return true;
}

bool rc_config_load(rc_config *cfg) {
    rc_config_defaults(cfg);
    char path[TGC_PATH_MAX], buf[2048];
    config_path(path, sizeof path, false);
    if (tgc_read(path, buf, sizeof buf) <= 0) return false;

    bool has_channels = false, has_legacy = false;
    int legacy[RC_STICK_COUNT] = {0, 1, 2, 3};
    char *save = NULL;
    for (char *line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        int ch;
        if (strcmp(k, "bound_mac") == 0 && parse_mac(v, cfg->saved_addr)) {
            cfg->has_saved = true;
            format_mac(cfg->saved_addr, cfg->saved_mac);
        } else if (strcmp(k, "bound_type") == 0) {
            cfg->saved_type = atoi(v) == 2 ? 2 : 1;
        } else if (strcmp(k, "bound_name") == 0) {
            snprintf(cfg->saved_name, sizeof cfg->saved_name, "%s", v);
        } else if (strcmp(k, "input_mode") == 0) {
            cfg->input_mode = strcmp(v, "usb") == 0 ? RC_TRANSPORT_USB : RC_TRANSPORT_BLE;
        } else if (strcmp(k, "active_profile") == 0 && valid_profile_key(v)) {
            snprintf(cfg->active_profile, sizeof cfg->active_profile, "%s", v);
        } else if (strcmp(k, "rate_hz") == 0) {
            cfg->tx_rate_hz = atoi(v) == 200 ? 200 : 100;
        } else if (sscanf(k, "ch%d_rev", &ch) == 1 && strstr(k, "_rev") && ch >= 1 && ch <= RC_OUT_CHANNELS) {
            cfg->reversed[ch - 1] = atoi(v) != 0;
        } else if (sscanf(k, "ch%d", &ch) == 1 && ch >= 1 && ch <= RC_OUT_CHANNELS) {
            int src = atoi(v);
            cfg->source[ch - 1] = src >= 0 && src < RC_MAX_CHANNELS ? src : -1;
            has_channels = true;
        }
        for (int s = 0; s < RC_STICK_COUNT; ++s) {
            if (strcmp(k, legacy_keys[s]) == 0) {
                legacy[s] = atoi(v);
                has_legacy = true;
            } else if (strcmp(k, inv_keys[s]) == 0) {
                cfg->reversed[s] = atoi(v) != 0;       /* older files */
            }
        }
    }
    /* Old files: sticks as stored, AUX from the remaining inputs in order. */
    if (!has_channels && has_legacy)
        for (int s = 0; s < RC_STICK_COUNT; ++s)
            if (legacy[s] >= 0 && legacy[s] < RC_MAX_CHANNELS) rc_mapping_assign(cfg, s, legacy[s]);
    rc_mapping_normalize(cfg);
    /* Seamless upgrade: if config.txt predates profiles/ and has a bound BLE controller
     * with BLE mode active, snapshot its channels into profiles/ble_<mac>.txt now so
     * switching straight to USB never overwrites the user's existing BLE setup. */
    if (!cfg->active_profile[0] && cfg->input_mode == RC_TRANSPORT_BLE && cfg->has_saved) {
        rc_profile_key(RC_TRANSPORT_BLE, cfg->saved_mac, cfg->saved_name,
                       cfg->active_profile, sizeof cfg->active_profile);
        char ppath[TGC_PATH_MAX], probe[16];
        profile_path(ppath, sizeof ppath, cfg->active_profile, false);
        if (tgc_read(ppath, probe, sizeof probe) <= 0) (void)save_profile_file(cfg);
    }
    return true;
}

bool rc_config_save(const rc_config *cfg) {
    char path[TGC_PATH_MAX], buf[2048];
    config_path(path, sizeof path, true);
    int n = snprintf(buf, sizeof buf,
                     "input_mode=%s\nbound_mac=%s\nbound_type=%u\nbound_name=%s\nactive_profile=%s\nrate_hz=%d\n",
                     cfg->input_mode == RC_TRANSPORT_USB ? "usb" : "ble",
                     cfg->has_saved ? cfg->saved_mac : "", (unsigned)cfg->saved_type,
                     cfg->has_saved ? cfg->saved_name : "",
                     cfg->active_profile, cfg->tx_rate_hz);
    for (int o = 0; o < RC_OUT_CHANNELS && n > 0 && (size_t)n < sizeof buf; ++o)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "ch%d=%d\nch%d_rev=%d\n",
                      o + 1, cfg->source[o], o + 1, cfg->reversed[o] ? 1 : 0);
    if (n <= 0 || (size_t)n >= sizeof buf || tgc_write_str(path, buf) != 0) return false;
    return save_profile_file(cfg);
}
