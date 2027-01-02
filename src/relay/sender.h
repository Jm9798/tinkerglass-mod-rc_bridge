/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_BRIDGE_SENDER_H
#define RC_BRIDGE_SENDER_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RC_TX_WAITING, RC_TX_READY, RC_TX_SENDING, RC_TX_ERROR,
    RC_TX_DIAG_BUSY, RC_TX_DIAG_ERROR, RC_TX_PROBE_FAILED
} rc_tx_state;

typedef struct {
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool running;
    bool stop;
    bool fresh;
    uint8_t frame[13];
    uint64_t seq;                  /* Incremented on every published BLE frame. */
    int64_t updated_ms;
    rc_tx_state state;
    uint64_t sent;
    uint64_t failed;
    uint8_t sig_rssi_abs;
    uint8_t sig_quality;
    bool sig_dirty;
    char fw_version[24];
} rc_sender;

/* SCHED_FIFO at RC_RT_PRIORITY for the calling thread, below the kernel's IRQ threads (50). */
enum { RC_RT_PRIORITY = 20 };
bool rc_set_realtime(const char *who);

/* Runs only while RC takeover is on; event-driven relay of the 13-byte frame to nRF firmware. */
bool rc_sender_start(rc_sender *sender);
void rc_sender_publish(rc_sender *sender, const uint8_t frame[13], int64_t now_ms);
void rc_sender_set_signal(rc_sender *sender, int8_t rssi_dbm);
void rc_sender_clear(rc_sender *sender);
void rc_sender_stats(rc_sender *sender, rc_tx_state *state, uint64_t *sent, uint64_t *failed);
void rc_sender_version(rc_sender *sender, char *out, size_t size);
/* Safe to call when not running. */
void rc_sender_stop(rc_sender *sender);

#endif
