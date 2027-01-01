/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Use a mock sibling rc_flash and a temporary TG_ROOT. Never open a radio. */
#include <assert.h>
#include <stdlib.h>
#define main rc_ui_main
#include "../src/ui/app.c"
#undef main
#include "../firmware/rc_commands.h"

static void check_job(app *a, rc_job_kind kind, rc_verification result, rc_fw_state state) {
    a->notice[0] = 0;
    assert(rc_job_start(&a->job, kind));
    assert(rc_job_wait(&a->job) == kind);
    assert(a->job.verification == result);
    firmware_result(a);
    assert(a->fw_state == state);
    if (result == RC_VERIFY_CONFIRMED) assert(!strcmp(a->notice_title, "Firmware verified"));
}

int main(void) {
    assert(getenv("TG_ROOT") && getenv("TG_ROOT")[0]);
    static app a;
    char boot[TGC_PATH_MAX], marker[TGC_PATH_MAX], dir[TGC_PATH_MAX];
    tgc_path(boot, sizeof boot, "/proc/sys/kernel/random/boot_id");
    tgc_path(dir, sizeof dir, "/proc/sys/kernel/random");
    tgc_join(marker, sizeof marker, TG_PATH_DATA, "rc_bridge/firmware.pending");
    assert(tgc_mkdirs(dir, 0700) == 0);
    assert(setenv("RC_TEST_DEVICE_PROP", "e3t_zv902", 1) == 0);
    assert(setenv("MOCK_REPLY", RC_PROBE_REPLY, 1) == 0);
    check_job(&a, JOB_FW_INSTALL, RC_VERIFY_UNAVAILABLE, RC_FW_UNVERIFIED);
    assert(!tgc_exists(marker));
    assert(tgc_write_str(boot, "first-boot\n") == 0);
    check_job(&a, JOB_FW_INSTALL, RC_VERIFY_REBOOT, RC_FW_REBOOT);
    assert(tgc_exists(marker));
    /* A matching reply in the same boot must not confirm a reinstall. */
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_REBOOT, RC_FW_REBOOT);
    assert(tgc_write_str(boot, "second-boot\n") == 0);
    assert(setenv("MOCK_REPLY", "", 1) == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_NO_REPLY, RC_FW_UNVERIFIED);
    assert(setenv("MOCK_REPLY", "RCBR/2.4", 1) == 0);
    check_job(&a, JOB_FW_CHECK, RC_VERIFY_MISMATCH, RC_FW_UNVERIFIED);
    assert(tgc_exists(marker));
    assert(setenv("MOCK_REPLY", RC_PROBE_REPLY, 1) == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_CONFIRMED, RC_FW_OK);
    assert(!tgc_exists(marker) && !strcmp(a.fw_version, RC_PROBE_REPLY));
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_NONE, RC_FW_OK);

    if (getenv("RC_G3_DIR") && *getenv("RC_G3_DIR")) {
        assert(rc_stock_fw_find(&a.job.stock_fw, true));
        check_job(&a, JOB_FW_RESTORE, RC_VERIFY_REBOOT, RC_FW_REBOOT);
        char raw[TGC_PATH_MAX];
        tgc_join(raw, sizeof raw, TG_PATH_RUN, "rc_bridge/stock_1403.bin");
        assert(!tgc_exists(raw));
        puts("G3 stock backup through restore worker to mock flasher OK");
    } else {
        /* No proprietary fixture required for the version-check tests. */
        char image[TGC_PATH_MAX];
        tgc_join(image, sizeof image, TG_PATH_DATA, "rc_bridge/test.bin");
        assert(tgc_write_str(image, "test") == 0);
        a.job.verification = rc_fw_transfer(image, "098f6bcd4621d373cade4e832627b4f6", "48.00.00.84");
        firmware_result(&a);
        assert(a.fw_state == RC_FW_REBOOT);
    }
    assert(tgc_write_str(boot, "third-boot\n") == 0);
    check_job(&a, JOB_FW_CHECK, RC_VERIFY_MISMATCH, RC_FW_UNVERIFIED);
    assert(setenv("MOCK_REPLY", "Stock 48.00.00.83", 1) == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_MISMATCH, RC_FW_UNVERIFIED);
    assert(setenv("MOCK_REPLY", "Stock", 1) == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_NO_REPLY, RC_FW_UNVERIFIED);
    assert(tgc_exists(marker));
    assert(setenv("MOCK_REPLY", "Stock 48.00.00.84", 1) == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_CONFIRMED, RC_FW_STOCK);
    assert(!tgc_exists(marker) && !strcmp(a.fw_version, "48.00.00.84"));
    assert(tgc_write_str(marker, "0 old-boot stock 48.00.00.84\n") == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_INCOMPLETE, RC_FW_UNVERIFIED);
    assert(tgc_write_str(marker, "incomplete") == 0);
    check_job(&a, JOB_FW_PROBE, RC_VERIFY_UNAVAILABLE, RC_FW_UNVERIFIED);
    assert(setenv("MOCK_TRANSFER_EXIT", "2", 1) == 0);
    check_job(&a, JOB_FW_INSTALL, RC_TRANSFER_FAILED, RC_FW_FAILED);
    assert(!tgc_exists(marker));
    assert(unsetenv("MOCK_TRANSFER_EXIT") == 0);
    assert(setenv("RC_TEST_DEVICE_PROP", "e3t_zv300", 1) == 0);
    check_job(&a, JOB_FW_INSTALL, RC_TRANSFER_FAILED, RC_FW_FAILED);
    assert(!tgc_exists(marker));
    puts("Transfer, reboot detection, exact custom and stock versions, and failure handling OK");
}
