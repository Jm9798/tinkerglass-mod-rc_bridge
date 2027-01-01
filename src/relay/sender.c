/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sender.h"
#include "nrf_link.h"

#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tgc.h"

bool rc_set_realtime(const char *who) {
    struct sched_param param = {.sched_priority = RC_RT_PRIORITY};
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) == 0) return true;
    tgc_log('W', "rc_bridge", "%s: real-time priority unavailable; running normal", who);
    return false;
}

/*
 * Event-driven sender: wakes immediately on every published BLE report (zero polling sleep),
 * refreshes at 50 Hz (KEEP_FRESH_MS = 20 ms) if BLE is temporarily quiet while still fresh,
 * stops sending after STALE_MS (120 ms) so the flight controller fails safe, and sends a
 * 1 Hz keepalive while idle. Uses CLOCK_MONOTONIC so wall-clock jumps never stall waits.
 */
enum { STALE_MS = 120, KEEP_FRESH_MS = 20, RETRY_MS = 500, ALIVE_MS = 1000 };

static bool cond_init_mono(pthread_cond_t *cond) {
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0) return false;
    bool ok = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0 &&
              pthread_cond_init(cond, &attr) == 0;
    pthread_condattr_destroy(&attr);
    return ok;
}

static void wait_ms(rc_sender *s, int ms) {
    if (ms < 1) ms = 1;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    (void)pthread_cond_timedwait(&s->cond, &s->mutex, &ts);
}

static void *send_loop(void *arg) {
    rc_sender *s = arg;
    rc_nrf_link link = {0};
    int64_t last_alive = 0, last_send = 0;
    uint64_t sent_seq = 0;
    (void)rc_set_realtime("sender");
    while (1) {
        pthread_mutex_lock(&s->mutex);
        bool stop = s->stop;
        pthread_mutex_unlock(&s->mutex);
        if (stop) break;

        if (!link.ready) {
            if (!rc_nrf_link_open(&link)) {
                pthread_mutex_lock(&s->mutex);
                if (link.diag != RC_DIAG_OK) {
                    /* A mod claimed the host after the UI probe. Never start
                     * sending later just because that mod went away. */
                    s->state = link.diag == RC_DIAG_BUSY ? RC_TX_DIAG_BUSY : RC_TX_DIAG_ERROR;
                    pthread_mutex_unlock(&s->mutex);
                    break;
                }
                s->state = RC_TX_WAITING;
                if (!s->stop) wait_ms(s, RETRY_MS);
                pthread_mutex_unlock(&s->mutex);
                continue;
            }
#ifdef RC_N3_CUSTOM
            if (!rc_nrf_link_probe(&link)) {
                tgc_log('E', "rc_bridge", "N3 firmware probe failed. RC output disabled.");
                pthread_mutex_lock(&s->mutex);
                s->state = RC_TX_PROBE_FAILED;
                s->fw_version[0] = 0;
                pthread_mutex_unlock(&s->mutex);
                break;
            }
#else
            (void)rc_nrf_link_probe(&link);
#endif
            pthread_mutex_lock(&s->mutex);
            s->state = RC_TX_READY;
            if (link.version[0]) snprintf(s->fw_version, sizeof s->fw_version, "%s", link.version);
            pthread_mutex_unlock(&s->mutex);
        }

        pthread_mutex_lock(&s->mutex);
        stop = s->stop;
        if (stop) {
            pthread_mutex_unlock(&s->mutex);
            break;
        }
        int64_t now = tgc_mono_ms();
        bool fresh = s->fresh && now - s->updated_ms <= STALE_MS;
        bool has_new = fresh && s->seq != sent_seq;
        bool keep_fresh = fresh && now - last_send >= KEEP_FRESH_MS;
        bool keepalive_due = !fresh && now - last_alive >= ALIVE_MS;
        bool send_sig = s->sig_dirty;

        if (!has_new && !keep_fresh && !keepalive_due && !send_sig) {
            if (!fresh && s->state == RC_TX_SENDING) s->state = RC_TX_READY;
            int sleep_ms;
            if (fresh) {
                int64_t rem = KEEP_FRESH_MS - (now - last_send);
                sleep_ms = rem > 0 ? (int)rem : 1;
            } else {
                int64_t rem = ALIVE_MS - (now - last_alive);
                sleep_ms = rem > 0 ? (int)rem : 1;
            }
            wait_ms(s, sleep_ms);
            pthread_mutex_unlock(&s->mutex);
            continue;
        }

        uint8_t frame[13];
        memcpy(frame, s->frame, sizeof frame);
        uint64_t cur_seq = s->seq;
        uint8_t sig_rssi = s->sig_rssi_abs, sig_qual = s->sig_quality;
        if (send_sig) s->sig_dirty = false;
        if (!fresh && s->state == RC_TX_SENDING) s->state = RC_TX_READY;
        pthread_mutex_unlock(&s->mutex);

        if (send_sig && link.ready) (void)rc_nrf_link_signal(&link, sig_rssi, sig_qual);
        if (has_new || keep_fresh) {
            bool ok = rc_nrf_link_send(&link, frame);
            int64_t done_ms = tgc_mono_ms();
            sent_seq = cur_seq;
            last_send = last_alive = done_ms;
            pthread_mutex_lock(&s->mutex);
            if (ok) {
                ++s->sent;
                s->state = RC_TX_SENDING;
            } else {
                ++s->failed;
                s->state = RC_TX_ERROR;
            }
            pthread_mutex_unlock(&s->mutex);
            if (!ok) rc_nrf_link_close(&link);
        } else if (keepalive_due && link.ready) {
            /* Idle: keep the link healthy without sending sticks (drone stays fail-safe). */
            if (!rc_nrf_link_keepalive(&link)) {
                rc_nrf_link_close(&link);
                pthread_mutex_lock(&s->mutex);
                s->state = RC_TX_ERROR;
                ++s->failed;
                pthread_mutex_unlock(&s->mutex);
            }
            last_alive = tgc_mono_ms();
        }
    }
    rc_nrf_link_close(&link);
    return NULL;
}

bool rc_sender_start(rc_sender *s) {
    memset(s, 0, sizeof *s);
    if (pthread_mutex_init(&s->mutex, NULL) != 0) return false;
    if (!cond_init_mono(&s->cond)) {
        pthread_mutex_destroy(&s->mutex);
        return false;
    }
    s->state = RC_TX_WAITING;
    if (pthread_create(&s->thread, NULL, send_loop, s) != 0) {
        pthread_cond_destroy(&s->cond);
        pthread_mutex_destroy(&s->mutex);
        return false;
    }
    s->running = true;
    return true;
}

void rc_sender_publish(rc_sender *s, const uint8_t frame[13], int64_t now_ms) {
    if (!s->running) return;
    pthread_mutex_lock(&s->mutex);
    memcpy(s->frame, frame, 13);
    s->updated_ms = now_ms;
    s->fresh = true;
    ++s->seq;
    pthread_cond_signal(&s->cond);
    pthread_mutex_unlock(&s->mutex);
}

/* Map BLE RSSI (dBm) to dji_gfsk_agent's recv/pkt (0..100) quality bands:
 * >=80 -> 90% full bars, >=20 -> 79% mid, >=10 -> 55% low, <10 -> weak alarm. */
void rc_sender_set_signal(rc_sender *s, int8_t rssi_dbm) {
    if (!s->running) return;
    int abs_dbm = rssi_dbm < 0 ? -rssi_dbm : 0;
    if (abs_dbm > 127) abs_dbm = 127;
    uint8_t quality;
    if (rssi_dbm >= -68)      quality = 100u;
    else if (rssi_dbm >= -80) quality = 50u;
    else if (rssi_dbm >= -90) quality = 15u;
    else                      quality = 5u;
    pthread_mutex_lock(&s->mutex);
    s->sig_rssi_abs = (uint8_t)abs_dbm;
    s->sig_quality = quality;
    s->sig_dirty = true;
    pthread_cond_signal(&s->cond);
    pthread_mutex_unlock(&s->mutex);
}

void rc_sender_clear(rc_sender *s) {
    if (!s->running) return;
    pthread_mutex_lock(&s->mutex);
    s->fresh = false;
    pthread_cond_signal(&s->cond);
    pthread_mutex_unlock(&s->mutex);
}

void rc_sender_stats(rc_sender *s, rc_tx_state *state, uint64_t *sent, uint64_t *failed) {
    if (!s->running) { *state = RC_TX_WAITING; *sent = *failed = 0; return; }
    pthread_mutex_lock(&s->mutex);
    *state = s->state;
    *sent = s->sent;
    *failed = s->failed;
    pthread_mutex_unlock(&s->mutex);
}

void rc_sender_version(rc_sender *s, char *out, size_t size) {
    if (!out || !size) return;
    out[0] = '\0';
    if (!s->running) return;
    pthread_mutex_lock(&s->mutex);
    snprintf(out, size, "%s", s->fw_version);
    pthread_mutex_unlock(&s->mutex);
}

void rc_sender_stop(rc_sender *s) {
    if (!s->running) return;
    pthread_mutex_lock(&s->mutex);
    s->stop = true;
    s->fresh = false;
    pthread_cond_broadcast(&s->cond);
    pthread_mutex_unlock(&s->mutex);
    pthread_join(s->thread, NULL);
    pthread_cond_destroy(&s->cond);
    pthread_mutex_destroy(&s->mutex);
    s->running = false;
}
