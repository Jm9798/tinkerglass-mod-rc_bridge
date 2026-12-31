/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "fw_verify.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../../firmware/rc_commands.h"
#include "platform_guard.h"
#include "tgc.h"

/* The radio needs a full power cycle. A new UI process alone is insufficient,
 * especially when reinstalling the same version. */
static bool boot_id(char id[64]) {
    char path[TGC_PATH_MAX];
    tgc_path(path, sizeof path, "/proc/sys/kernel/random/boot_id");
    long len = tgc_read(path, id, 64);
    if (len <= 0 || len >= 63) return false;
    id[strcspn(id, "\r\n")] = '\0';
    return id[0] && !strpbrk(id, " \t");
}

static void record_path(char path[TGC_PATH_MAX]) {
    tgc_join(path, TGC_PATH_MAX, TG_PATH_DATA, "rc_bridge/firmware.pending");
}

rc_verification rc_fw_transfer(const char *path, const char *md5, const char *stock_version) {
    const char *target = stock_version ? stock_version : RC_PROBE_REPLY;
    if (!rc_platform_flash_allowed(NULL, 0) || !*target || strlen(target) >= 24 ||
        (stock_version ? (!path || !md5) : (path || md5))) return RC_TRANSFER_FAILED;

    char boot[64], dir[TGC_PATH_MAX], file[TGC_PATH_MAX], record[112];
    tgc_join(dir, sizeof dir, TG_PATH_DATA, "rc_bridge");
    record_path(file);
    if (!boot_id(boot) || tgc_mkdirs(dir, 0755) != 0) return RC_VERIFY_UNAVAILABLE;

    /* Preflight persistent storage before calling the flasher. Never confirm a
     * transfer interrupted before its final acknowledgement. */
    int n = snprintf(record, sizeof record, "0 %s %s %s\n", boot,
                     stock_version ? "stock" : "custom", target);
    if (n <= 0 || (size_t)n >= sizeof record || tgc_write_atomic(file, record, n, 0600) != 0)
        return RC_VERIFY_UNAVAILABLE;
    tgc_log('I', "rc_bridge", "Target radio version %s. Verification requires a new boot.", target);
    if (rc_nrf_install_firmware(path, md5) != 0) {
        (void)unlink(file);
        return RC_TRANSFER_FAILED;
    }
    record[0] = '1';
    if (tgc_write_atomic(file, record, n, 0600) != 0) return RC_VERIFY_INCOMPLETE;
    return RC_VERIFY_REBOOT;
}

rc_verification rc_fw_verify(rc_nrf_probe_status actual, const char *version, char expected[24]) {
    char file[TGC_PATH_MAX], record[112], boot[64], saved[64], kind[8], accepted, extra;
    expected[0] = '\0';
    record_path(file);
    long n = tgc_read(file, record, sizeof record);
    if (n < 0) return errno == ENOENT ? RC_VERIFY_NONE : RC_VERIFY_UNAVAILABLE;
    if (n == 0 || n >= (long)sizeof record - 1 || record[n - 1] != '\n' ||
        strlen(record) != (size_t)n ||
        sscanf(record, "%c %63s %7s %23s %c", &accepted, saved, kind, expected, &extra) != 4 ||
        (strcmp(kind, "stock") && strcmp(kind, "custom")) || !boot_id(boot))
        return RC_VERIFY_UNAVAILABLE;
    if (accepted != '1') return RC_VERIFY_INCOMPLETE;
    if (!strcmp(boot, saved)) return RC_VERIFY_REBOOT;
    if (actual == RC_PROBE_NONE || !version || !*version) {
        tgc_log('W', "rc_bridge", "No radio version after reboot. Expected %s.", expected);
        return RC_VERIFY_NO_REPLY;
    }
    rc_nrf_probe_status wanted = !strcmp(kind, "stock") ? RC_PROBE_STOCK : RC_PROBE_CUSTOM;
    if (actual != wanted || strcmp(version, expected)) {
        tgc_log('E', "rc_bridge", "Expected %s %s after reboot, got %s.", kind, expected, version);
        return RC_VERIFY_MISMATCH;
    }
    if (unlink(file) != 0) return RC_VERIFY_UNAVAILABLE;
    tgc_log('I', "rc_bridge", "Verified %s radio version %s after reboot.", kind, version);
    return RC_VERIFY_CONFIRMED;
}
