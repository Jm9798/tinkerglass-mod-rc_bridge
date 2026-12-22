/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_RELAY_PROTO_H
#define RC_RELAY_PROTO_H

/*
 * The UI (rc_channels) and the relay (rc_relay) are separate programs.
 *
 * The relay never starts at boot. The UI starts it with the open BLE connection
 * (inherited sockets) in one of two modes:
 *   - send: RC takeover switched ON. Switching it OFF stops the relay, which hands the
 *     connection back. Leaving the UI does not stop it.
 *   - hold: the UI closed with a controller connected and takeover OFF. Nothing is sent;
 *     the next UI takes the connection back at once (no reconnect).
 * It stays up while the controller is away: a lost link stops sending at once (the flight
 * controller fails safe) and is reconnected automatically, restarting the adapter if
 * needed; sending resumes with fresh reports. It exits only when the UI stops it, the
 * TinkerGlass session ends or it gets SIGTERM, and then closes Bluetooth if no UI is open.
 *
 * Control: an abstract SOCK_SEQPACKET socket. The UI sends one byte:
 *   RC_RELAY_QUERY  -> rc_relay_status
 *   RC_RELAY_STOP   -> rc_relay_handback carrying the ATT and HCI sockets (SCM_RIGHTS);
 *                      the relay exits without disconnecting the controller. Without a
 *                      link (reconnecting) the hand-back carries no sockets.
 */
#include <stdint.h>

#include "input.h"

#define RC_RELAY_SOCKET "tinkerglass.rc_bridge_relay"
#define RC_RELAY_BIN "rc_relay"

#define RC_MODE_SEND "send"
#define RC_MODE_HOLD "hold"
#define RC_MODE_USB_SEND "usb_send"
#define RC_MODE_USB_HOLD "usb_hold"

enum { RC_RELAY_MAGIC = 0x52435231u, RC_RELAY_SHOWN = 32 };
enum { RC_RELAY_QUERY = 'Q', RC_RELAY_STOP = 'S' };

typedef struct {
    uint32_t magic;
    int32_t tx_state;              /* rc_tx_state */
    int32_t sending;               /* 1 = RC takeover ON; 0 = holding (not sending) */
    int32_t transport;             /* rc_transport: BLE or USB */
    int32_t stick_mode;            /* payload[9]: 0x10 (O4/O3 SBUS) or 0x0c (Avata/RC3) */
    uint32_t count;
    uint64_t sent, failed;
    uint32_t linked;               /* 0 while the controller is lost and being reconnecting */
    uint32_t lost_s;               /* seconds since it was lost */
    char name[64], mac[18];
    char fw_version[24];
    rc_channel channels[RC_RELAY_SHOWN];
} rc_relay_status;

typedef struct {
    uint32_t magic;
    int32_t transport;             /* rc_transport: BLE or USB */
    uint16_t conn_handle, report_handle;
    char name[64], mac[18], usb_path[64];
} rc_relay_handback;

#endif
