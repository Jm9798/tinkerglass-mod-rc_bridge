/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Exercise the N3 confirmation flow with a host canvas and the mock
 * sibling rc_flash from n3_custom.c. Never connect to a real device. */
#if !defined(TG_HOST) || !defined(RC_N3_CUSTOM) || defined(NDEBUG)
#error "This test needs host mode, N3 and assertions"
#endif
#include <assert.h>
#include <string.h>
#include "tg_ui.h"

static unsigned prompts;
static int approvals;
static const char *action;

static int answer(tg_ui *ui, const char *title, const char *text, const char *ok,
                  const char *cancel, int danger) {
    assert(ui && *title && *text && danger == 1 && !strcmp(cancel, "Cancel"));
    assert(prompts < 2 && !strcmp(ok, prompts == 0 ? "Verify" : action));
    return (int)++prompts <= approvals;
}

#define tg_ui_dialog answer
#define tg_ui_present(ui) (0)
#define main app_main
#include "../src/ui/app.c"
#undef main
#undef tg_ui_dialog
#undef tg_ui_present

static void finish(app *a, rc_job_kind kind, rc_fw_state state) {
    assert(rc_job_wait(&a->job) == kind);
    job_finished(a, kind);
    assert(a->fw_state == state);
}

int main(void) {
    static app a;
    assert(getenv("TG_ROOT") && getenv("TG_ROOT")[0]);
    assert(!setenv("RC_TEST_DEVICE_PROP", "e3t_zv300", 1));
    assert(!setenv("MOCK_N3", "stock", 1));
    char dir[TGC_PATH_MAX], boot[TGC_PATH_MAX], cache[TGC_PATH_MAX];
    tgc_path(dir, sizeof dir, "/proc/sys/kernel/random");
    tgc_path(boot, sizeof boot, "/proc/sys/kernel/random/boot_id");
    tgc_join(cache, sizeof cache, TG_PATH_DATA, "rc_bridge/stock_1403_zv300.fw.sig");
    assert(!tgc_mkdirs(dir, 0700) && !tgc_write_str(boot, "a\n"));
    a.ui = tg_ui_open_canvas("rc_bridge");
    assert(a.ui);
    rc_config_defaults(&a.cfg);
    a.input.fd = a.input.hci_fd = a.learning = a.flash = -1;
    a.job.input = &a.input;
    start_job(&a, JOB_FW_PROBE);
    finish(&a, JOB_FW_PROBE, RC_FW_STOCK);
    assert(!tgc_exists(cache));
    a.takeover_on = true;
    install_firmware(&a);
    assert(!prompts && a.job.kind == JOB_NONE);
    a.takeover_on = false;
    a.notice[0] = 0;
    action = "Install";
    install_firmware(&a);
    assert(prompts == 1 && !tgc_exists(cache) && a.job.kind == JOB_NONE);
    prompts = 0;
    approvals = 1;
    install_firmware(&a);
    assert(prompts == 2 && tgc_exists(cache) && a.job.kind == JOB_NONE);
    prompts = 0;
    approvals = 2;
    install_firmware(&a);
    finish(&a, JOB_FW_INSTALL, RC_FW_REBOOT);
    prompts = 0;
    install_firmware(&a);
    assert(!prompts && a.job.kind == JOB_NONE);
    assert(!tgc_write_str(boot, "b\n") && !setenv("MOCK_N3", "custom", 1));
    start_job(&a, JOB_FW_PROBE);
    finish(&a, JOB_FW_PROBE, RC_FW_OK);
    assert(!strcmp(a.fw_version, RC_PROBE_REPLY));
    a.notice[0] = 0;
    action = "Restore";
    install_firmware(&a);
    assert(prompts == 2);
    finish(&a, JOB_FW_RESTORE, RC_FW_REBOOT);
    assert(!tgc_write_str(boot, "c\n") && !setenv("MOCK_N3", "stock", 1));
    start_job(&a, JOB_FW_PROBE);
    finish(&a, JOB_FW_PROBE, RC_FW_STOCK);
    assert(!strcmp(a.fw_version, N3_TARGET));
    tg_ui_close(a.ui);
    puts("N3 UI confirmations, takeover lock, install and restore with simulated boots OK");
}
