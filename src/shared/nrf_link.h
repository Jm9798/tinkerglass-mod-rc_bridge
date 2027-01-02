/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Host side of the nRF path: ship the 13-byte stick frame to our custom nRF
 * firmware by sending a private DUML (cmd_set 0x40) addressed past gfsk, which
 * forwards it to the nRF; the firmware relays it to the baseband over UART. The
 * on-wire dst/msg_id still need confirming on hardware (see firmware/host/README.md).
 */
#ifndef RC_NRF_LINK_H
#define RC_NRF_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "duss_diag.h"

typedef struct {
    void *client;      /* duss event client (opaque) */
    uint16_t seq;
    bool ready;
    rc_diag_status diag;   /* A blocked link requires a new takeover request. */
    char version[24];  /* Populated by rc_nrf_link_probe(), e.g. "RCBR/2.4". */
} rc_nrf_link;

/* Bring up the DUML client to gfsk. */
bool rc_nrf_link_open(rc_nrf_link *link);
bool rc_nrf_link_probe(rc_nrf_link *link);
typedef enum {
    RC_PROBE_NONE = 0, RC_PROBE_CUSTOM, RC_PROBE_STOCK,
    RC_PROBE_BUSY = RC_DIAG_BUSY, RC_PROBE_DIAG_ERROR = RC_DIAG_ERROR
} rc_nrf_probe_status;
/* Probe nRF firmware in a short-lived child process (rc_flash --probe) so the UI
 * process never claims the singleton DUSS host 0x1e07 needed by rc_relay.
 * Returns the running version for both custom ("RCBR/2.5") and stock ("48.00.00.84"). */
rc_nrf_probe_status rc_nrf_probe_isolated(char *ver_out, size_t ver_sz);
/* Send one 13-byte stick frame (STICK DUML); also keeps the firmware alive. */
bool rc_nrf_link_send(rc_nrf_link *link, const uint8_t payload[13]);
/* Keepalive only (no sticks) — resets the firmware dead-man so it stays up. */
bool rc_nrf_link_keepalive(rc_nrf_link *link);
/* Report BLE link RSSI (abs dBm) and mapped quality (0..100) for goggles' RC bars. */
bool rc_nrf_link_signal(rc_nrf_link *link, uint8_t rssi_abs, uint8_t quality);
void rc_nrf_link_close(rc_nrf_link *link);

#ifdef RC_N3_CUSTOM
/* The N3 helper owns image selection and the persistent verification record.
 * Exit 2 means the transfer started but completion could not be confirmed. */
int rc_n3_transfer(bool restore);
#else
/* One-shot flash. 0 means transfer acknowledged (UI verifies version after reboot),
 * RC_DIAG_BUSY/ERROR if blocked before DFU, or -1 on other failures. */
int rc_nrf_install_firmware(const char *image_path, const char *md5hex);
#endif

#endif
