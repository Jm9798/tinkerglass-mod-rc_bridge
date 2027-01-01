/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_JOBS_H
#define RC_JOBS_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>

#include "fw_verify.h"
#include "input.h"
#include "duss_diag.h"
#include "stock_fw.h"

/* Slow operations run off the UI thread, one at a time. */
typedef enum {
    JOB_NONE,
    JOB_BT_START,
    JOB_BT_STOP,
    JOB_SCAN,
    JOB_CONNECT,
    JOB_FW_PROBE,     /* Startup probe or explicit recheck after a conflict. */
    JOB_FW_CHECK,     /* Is our nRF firmware reachable over the host link? */
    JOB_FW_INSTALL,   /* Flash the custom nRF firmware image. */
    JOB_FW_RESTORE,   /* Extract and flash the on-device stock 1403 nRF firmware. */
} rc_job_kind;

typedef struct {
    pthread_t thread;
    _Atomic bool done;
    rc_job_kind kind;             /* JOB_NONE while idle. */
    rc_input *input;              /* Owned by the job during BT_STOP and CONNECT. */
    rc_ble_device target;         /* CONNECT argument. */
    rc_stock_fw_info stock_fw;    /* FW_RESTORE argument. */
    /* Results. */
    bool ok;
    bool fw_stock;
    rc_diag_status diag;
    rc_verification verification;
    char expected_version[24];
    int count;
    char fw_version[24];
    rc_ble_device devices[RC_MAX_DEVICES];
} rc_job;

bool rc_job_start(rc_job *job, rc_job_kind kind);
/* Returns the finished kind once (and joins the thread), JOB_NONE otherwise. */
rc_job_kind rc_job_poll(rc_job *job);
/* Blocks until a running job ends; returns its kind. */
rc_job_kind rc_job_wait(rc_job *job);
bool rc_job_owns_input(const rc_job *job);
const char *rc_job_title(rc_job_kind kind);
const char *rc_job_text(rc_job_kind kind);

#endif
