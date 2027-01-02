/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "../src/relay/sender.c"

static rc_sender sender;
static int64_t now;
static enum { EXPIRES, CLEARED, REPLACED } during_open;
static bool sent;
static bool probe_ok = true;

int64_t tgc_mono_ms(void) { return now; }
void tgc_log(char level, const char *component, const char *fmt, ...) {
    (void)level; (void)component; (void)fmt;
}

bool rc_nrf_link_open(rc_nrf_link *link) {
    if (during_open == EXPIRES) now += STALE_MS + 1;
    else if (during_open == CLEARED) rc_sender_clear(&sender);
    else {
        uint8_t current[13] = {2};
        rc_sender_publish(&sender, current, now);
    }
    link->ready = true;
    return true;
}

bool rc_nrf_link_probe(rc_nrf_link *link) {
    if (!probe_ok) return false;
    snprintf(link->version, sizeof link->version, "RCBR/2.4");
    return true;
}
bool rc_nrf_link_send(rc_nrf_link *link, const uint8_t frame[13]) {
    (void)link;
    assert(during_open == REPLACED && frame[0] == 2);
    sent = sender.stop = true;
    return true;
}
bool rc_nrf_link_keepalive(rc_nrf_link *link) {
    (void)link;
    sender.stop = true;
    return true;
}
bool rc_nrf_link_signal(rc_nrf_link *link, uint8_t rssi_abs, uint8_t quality) {
    (void)link; (void)rssi_abs; (void)quality;
    return true;
}
void rc_nrf_link_close(rc_nrf_link *link) { link->ready = false; }

int main(void) {
    assert(pthread_mutex_init(&sender.mutex, NULL) == 0);
    assert(cond_init_mono(&sender.cond));
    sender.running = true;
    for (during_open = EXPIRES; during_open <= REPLACED; ++during_open) {
        now = 2000;
        sent = sender.stop = false;
        sender.seq = 0;
        uint8_t old[13] = {1};
        rc_sender_publish(&sender, old, now);
        send_loop(&sender);
        assert(sent == (during_open == REPLACED));
    }
#ifdef RC_N3_CUSTOM
    during_open = REPLACED;
    probe_ok = sent = sender.stop = false;
    send_loop(&sender);
    assert(!sent && !sender.stop && sender.state == RC_TX_PROBE_FAILED);
    assert(!sender.fw_version[0]);
#endif
    pthread_cond_destroy(&sender.cond);
    pthread_mutex_destroy(&sender.mutex);
    puts("RC sender freshness after open OK");
}
