/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "jobs.h"

#include <string.h>
#include <unistd.h>

#include "ble_radio.h"
#include "nrf_link.h"
#include "platform_guard.h"
#include "../../firmware/rc_commands.h"
#include "tgc.h"

enum { SCAN_MS = 1800 };

#ifndef RC_N3_CUSTOM
struct image_args { const char *path, *md5; rc_diag_status *diag; };

static rc_verification install_image(void *context) {
    const struct image_args *image = context;
    int result = rc_nrf_install_firmware(image->path, image->md5);
    if (result == RC_DIAG_BUSY || result == RC_DIAG_ERROR) {
        if (image->diag) *image->diag = result;
        return RC_TRANSFER_FAILED;
    }
    return result == 0 ? RC_VERIFY_REBOOT : RC_TRANSFER_FAILED;
}

static rc_verification fw_transfer_with_diag(const char *path, const char *md5,
                                             const char *stock_version,
                                             rc_diag_status *diag_out) {
    if (diag_out) *diag_out = RC_DIAG_OK;
    if (!rc_platform_flash_allowed(NULL, 0) ||
        (stock_version ? (!path || !md5) : (path || md5))) return RC_TRANSFER_FAILED;
    struct image_args image = {path, md5, diag_out};
    return rc_fw_record_transfer(stock_version ? stock_version : RC_PROBE_REPLY,
                                 stock_version != NULL, install_image, &image);
}

rc_verification rc_fw_transfer(const char *path, const char *md5, const char *stock_version) {
    return fw_transfer_with_diag(path, md5, stock_version, NULL);
}
#endif

static void *run(void *arg) {
    rc_job *job = arg;
    switch (job->kind) {
    case JOB_NONE:
        break;
    case JOB_BT_START:
        job->ok = rc_ble_radio_prepare();
        if (!job->ok) rc_ble_radio_stop();
        break;
    case JOB_BT_STOP:
        rc_close(job->input);
        rc_ble_radio_stop();
        job->ok = true;
        break;
    case JOB_SCAN:
        job->count = rc_ble_discover(job->devices, RC_MAX_DEVICES, SCAN_MS, NULL);
        job->ok = job->count >= 0;
        if (job->count < 0) job->count = 0;
        break;
    case JOB_CONNECT:
        job->ok = rc_connect_device(job->input, job->target.addr, job->target.addr_type,
                                    job->target.name);
        break;
    case JOB_FW_PROBE:
    case JOB_FW_CHECK: {
        job->fw_version[0] = '\0';
        job->fw_stock = false;
        rc_nrf_probe_status st = rc_nrf_probe_isolated(job->fw_version, sizeof job->fw_version);
        if (st == RC_PROBE_BUSY || st == RC_PROBE_DIAG_ERROR) {
            job->diag = st == RC_PROBE_BUSY ? RC_DIAG_BUSY : RC_DIAG_ERROR;
            tgc_log('W', "rc_bridge", "RC firmware probe blocked: %s", rc_diag_problem(job->diag));
            break;
        }
        job->verification = rc_fw_verify(st, job->fw_version, job->expected_version);
        job->ok = st == RC_PROBE_CUSTOM;
        job->fw_stock = st == RC_PROBE_STOCK;
        tgc_log('I', "rc_bridge", "RC firmware probe: %s%s%s",
                st == RC_PROBE_CUSTOM ? "custom" : (st == RC_PROBE_STOCK ? "stock" : "none/dfu"),
                job->fw_version[0] ? " " : "",
                job->fw_version[0] ? job->fw_version : "");
        break;
    }
    case JOB_FW_INSTALL:
    case JOB_FW_RESTORE: {
        int64_t t0 = tgc_mono_ms();
#ifdef RC_N3_CUSTOM
        int result = rc_n3_transfer(job->kind == JOB_FW_RESTORE);
        if (result == RC_DIAG_BUSY || result == RC_DIAG_ERROR) job->diag = result;
        job->verification = result == 0 ? RC_VERIFY_REBOOT :
                            result == 2 ? RC_VERIFY_INCOMPLETE : RC_TRANSFER_FAILED;
#else
        char raw_path[TGC_PATH_MAX];
        char md5[33];
        if (job->kind == JOB_FW_INSTALL) {
            job->verification = fw_transfer_with_diag(NULL, NULL, NULL, &job->diag);
        } else if (rc_stock_fw_extract(&job->stock_fw, raw_path, sizeof raw_path, md5)) {
            job->verification = fw_transfer_with_diag(raw_path, md5, job->stock_fw.version, &job->diag);
            (void)unlink(raw_path);
        } else {
            job->verification = RC_TRANSFER_FAILED;
        }
#endif
        if (job->diag != RC_DIAG_OK) {
            tgc_log('W', "rc_bridge", "%s transfer blocked: %s",
                    job->kind == JOB_FW_INSTALL ? "RC Bridge" : "Stock",
                    rc_diag_problem(job->diag));
            break;
        }
        bool pending = job->verification == RC_VERIFY_REBOOT;
        tgc_log(pending ? 'I' : 'E', "rc_bridge", "%s transfer %s after %lld ms",
                job->kind == JOB_FW_INSTALL ? "RC Bridge" : "Stock",
                pending ? "accepted, awaiting reboot" : "failed or unconfirmed",
                (long long)(tgc_mono_ms() - t0));
        break;
    }
    }
    atomic_store(&job->done, true);
    return NULL;
}

bool rc_job_start(rc_job *job, rc_job_kind kind) {
    if (job->kind != JOB_NONE || kind == JOB_NONE) return false;
    job->kind = kind;
    job->ok = false;
    job->diag = RC_DIAG_OK;
    job->count = 0;
    atomic_store(&job->done, false);
    if (pthread_create(&job->thread, NULL, run, job) == 0) return true;
    job->kind = JOB_NONE;
    return false;
}

rc_job_kind rc_job_poll(rc_job *job) {
    if (job->kind == JOB_NONE || !atomic_load(&job->done)) return JOB_NONE;
    return rc_job_wait(job);
}

rc_job_kind rc_job_wait(rc_job *job) {
    rc_job_kind kind = job->kind;
    if (kind == JOB_NONE) return JOB_NONE;
    pthread_join(job->thread, NULL);
    job->kind = JOB_NONE;
    return kind;
}

bool rc_job_owns_input(const rc_job *job) {
    return job->kind == JOB_BT_STOP || job->kind == JOB_CONNECT;
}

const char *rc_job_title(rc_job_kind kind) {
    if (kind == JOB_FW_INSTALL) return "Installing RC firmware";
    if (kind == JOB_FW_RESTORE) return "Restoring stock firmware";
    if (kind == JOB_FW_PROBE) return "RC firmware";
    return kind == JOB_FW_CHECK ? "RC takeover" : "Bluetooth";
}

const char *rc_job_text(rc_job_kind kind) {
    switch (kind) {
    case JOB_BT_START:   return "Starting Bluetooth...";
    case JOB_BT_STOP:    return "Stopping Bluetooth...";
    case JOB_SCAN:       return "Scanning for controllers...";
    case JOB_CONNECT:    return "Connecting to controller...";
    case JOB_FW_PROBE:
    case JOB_FW_CHECK:   return "Checking the RC firmware...";
    case JOB_FW_INSTALL: return "Flashing nRF52810 (~15-30s). Do not power off; reboot goggles when done.";
    case JOB_FW_RESTORE: return "Flashing stock nRF52810 firmware (~40-60s). Do not power off; reboot goggles when done.";
    case JOB_NONE:       break;
    }
    return "";
}
