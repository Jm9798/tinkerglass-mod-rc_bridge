/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_FW_VERIFY_H
#define RC_FW_VERIFY_H

#include "nrf_link.h"

typedef enum {
    RC_VERIFY_NONE,
    RC_VERIFY_REBOOT,       /* Transfer accepted during this boot. */
    RC_VERIFY_CONFIRMED,
    RC_VERIFY_NO_REPLY,
    RC_VERIFY_MISMATCH,
    RC_VERIFY_UNAVAILABLE,  /* Cannot read or write verification state. */
    RC_VERIFY_INCOMPLETE,   /* Transfer started, but completion was not recorded. */
    RC_TRANSFER_FAILED,
} rc_verification;

#ifndef RC_N3_CUSTOM
/* NULL arguments select the bundled RC Bridge image. */
rc_verification rc_fw_transfer(const char *path, const char *md5, const char *stock_version);
#endif
/* Record an attempt before dispatch and its acceptance after the final ACK.
 * Each caller is responsible for platform and image checks. */
rc_verification rc_fw_record_transfer(const char *target, bool stock,
                                      rc_verification (*send_image)(void *), void *context);
rc_verification rc_fw_verify(rc_nrf_probe_status actual, const char *version, char expected[24]);

#endif
