// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef RC_FLASH_CLIENT_H
#define RC_FLASH_CLIENT_H

#include <unistd.h>
#include "duss_client.h"
#include "../rc_commands.h"
#include "../../src/shared/duss_diag.h"

static int open_diag(void) {
    rc_diag_status status = rc_diag_check();
    if (status == RC_DIAG_OK) {
        int result = init_duss();
        status = rc_diag_verify_owner();
        if (result < 0 && status != RC_DIAG_BUSY) status = RC_DIAG_ERROR;
    }
    if (status != RC_DIAG_OK)
        fprintf(stderr, "%s. No radio commands sent.\n", rc_diag_problem(status));
    return status;
}

static void request_custom_dfu(void) {
    uint8_t buf[HDR] = {0}, resp[HDR + 64] = {0};
    uint32_t rl = sizeof resp;
    duss_msg_t *m = (duss_msg_t *)buf;
    m->msg_id = RC_DUSS_ID(RC_CMD_SET, RC_CID_REFLASH);
    m->dst_host = 0x0600u;
    m->attrib = SEQ_ATTR;
    m->seq = g_seq++;
    (void)api.send(g_cl, m, 200000, resp, &rl);
    usleep(1500000);
}

#endif
