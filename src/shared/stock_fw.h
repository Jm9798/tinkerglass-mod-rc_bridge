/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Local stock nRF52810 (module 1403 / GFSK) firmware discovery, IM*H v2
 * verification, strict verified-MD5 allowlisting, persistent caching, and
 * raw payload extraction.
 *
 * DJI goggles keep the active signed firmware modules in /blackbox/upgrade/
 * under alternating A/B slots (part_a / part_b, with the "backup" symlink
 * pointing to the active slot). Reading and verifying the user's own stock
 * package on-device enables one-click stock radio restoration without
 * bundling proprietary DJI binaries or requiring DJI Assistant 2.
 *
 * Safety policy: only extracted raw binaries matching a hardware-verified
 * allowlist entry (platform + version + exact raw size + raw MD5) are ever
 * accepted for in-app flashing.
 */
#ifndef RC_STOCK_FW_H
#define RC_STOCK_FW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tgc.h"

enum {
    RC_STOCK_MAX_RAW = 0x22000u, /* Flash 0x1000..0x23000 (stop before settings page) */
    RC_STOCK_MIN_RAW = 192u,     /* At least the 48-entry Cortex-M4 vector table */
    RC_STOCK_MAX_PKG = 0x24000u, /* Signed IM*H package upper bound */
};

typedef struct {
    char source_path[TGC_PATH_MAX]; /* Real path to verified .fw.sig */
    char version[20];               /* Parsed version, e.g. "48.00.00.84" */
    char platform[16];              /* Platform prefix, e.g. "zv902" */
    char raw_md5[33];               /* Lowercase 32-char hex MD5 of extracted raw .bin */
    uint32_t raw_size;              /* Unpadded nRF app image size (e.g. 67652) */
    uint32_t payload_off;           /* Payload offset inside .fw.sig (0x260) */
    bool from_cache;                /* True when loaded from mod data cache */
} rc_stock_fw_info;

/* Parse and structurally validate an in-memory IM*H v2 1403/GFSK package:
 * magic, version, size, unencrypted flag, module IDs, payload SHA-256, exact
 * unpadded size, zero padding, and Cortex-M4 vector table bounds. Populates
 * version, raw_size, payload_off, and raw_md5. Does NOT check the allowlist. */
bool rc_stock_fw_parse_imah(const uint8_t *buf, size_t size, rc_stock_fw_info *info);

/* Return true only if (platform, info->version, info->raw_size, info->raw_md5)
 * matches a hardware-verified entry in the stock firmware allowlist. */
bool rc_stock_fw_is_allowlisted(const char *platform, const rc_stock_fw_info *info);

/* Full validation required before caching or flashing: IM*H structural/SHA-256
 * verification PLUS strict verified-MD5 allowlist match for `platform`
 * (NULL uses the current platform). */
bool rc_stock_fw_validate(const uint8_t *buf, size_t size, const char *platform,
                          rc_stock_fw_info *info);

/* Compute lowercase 32-char hexadecimal MD5 digest (for rc_flash). */
void rc_stock_fw_md5_hex(const uint8_t *data, size_t len, char out[33]);

/* Scan /blackbox/upgrade/{backup,part_a,part_b} and the mod's data cache for
 * an allowlisted stock 1403 package matching the current platform (TG_PLATFORM,
 * or $RC_STOCK_PLATFORM in host tests). When cache_backup is true and a valid
 * package is found in /blackbox/upgrade, stores a verified copy under
 * TG_PATH_DATA/rc_bridge/. */
bool rc_stock_fw_find(rc_stock_fw_info *out, bool cache_backup);

/* Re-read and re-validate (including strict allowlist MD5 check) the package at
 * info->source_path, write the exact unpadded raw nRF .bin to a scratch file
 * under TG_PATH_RUN/rc_bridge/, and write its path and 32-char hex MD5.
 * Caller should unlink(raw_path_out) when done. */
bool rc_stock_fw_extract(const rc_stock_fw_info *info, char *raw_path_out,
                         size_t raw_path_sz, char md5_out[33]);

#endif
