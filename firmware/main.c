/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * rc_bridge nRF firmware — persistent RC-link emulator for the DJI
 * Goggles 3 (zv902) or experimental N3 (zv300) Nordic radio co-processor
 * (nRF52810, Cortex-M4 no FPU).
 *
 * Two outputs: SPI (SPIM0 -> gfsk) reports RC connection status and serial to the host;
 * UARTE0 (-> baseband) relays the 13-byte stick frame to the air unit / aircraft.
 * Live stick values arrive from the host (rc_relay) over the host->firmware DUML channel.
 *
 * Layout (firmware.ld): runs from flash 0x1000, with the board's stock initial SP.
 */
#include <stdint.h>
#include <stdbool.h>
#include "rc_proto.h"
#include "rc_commands.h"

#define RC_SERIAL      "RCBRIDGE-0000001"
#define RC_SERIAL_LEN  16u
_Static_assert(RC_SERIAL_LEN <= 47u, "RC_SERIAL_LEN exceeds 50-byte reply buffer");

/* ---- raw register access ------------------------------------------------ */
#ifndef REG
#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#endif

#define P0_OUTSET     REG(0x50000000u + 0x508u)
#define P0_OUTCLR     REG(0x50000000u + 0x50Cu)
#define P0_DIRSET     REG(0x50000000u + 0x518u)
#define P0_PIN_CNF(n) REG(0x50000000u + 0x700u + 4u * (n))

#define SPIM_TASKS_START REG(0x40004000u + 0x010u)
#define SPIM_EVENTS_END  REG(0x40004000u + 0x118u)
#define SPIM_ENABLE      REG(0x40004000u + 0x500u)
#define SPIM_PSEL_SCK    REG(0x40004000u + 0x508u)
#define SPIM_PSEL_MOSI   REG(0x40004000u + 0x50Cu)
#define SPIM_PSEL_MISO   REG(0x40004000u + 0x510u)
#define SPIM_FREQUENCY   REG(0x40004000u + 0x524u)
#define SPIM_RXD_PTR     REG(0x40004000u + 0x534u)
#define SPIM_RXD_MAXCNT  REG(0x40004000u + 0x538u)
#define SPIM_TXD_PTR     REG(0x40004000u + 0x544u)
#define SPIM_TXD_MAXCNT  REG(0x40004000u + 0x548u)
#define SPIM_CONFIG      REG(0x40004000u + 0x554u)
#define SPIM_ORC         REG(0x40004000u + 0x5C0u)

#define POWER_TASKS_CONSTLAT      REG(0x40000000u + 0x078u)
#define POWER_GPREGRET            REG(0x4000051Cu)
#define SCB_AIRCR                 REG(0xE000ED0Cu)

#define CLOCK_TASKS_HFCLKSTART    REG(0x40000000u + 0x000u)
#define CLOCK_TASKS_LFCLKSTART    REG(0x40000000u + 0x008u)
#define CLOCK_EVENTS_HFCLKSTARTED REG(0x40000000u + 0x100u)
#define CLOCK_EVENTS_LFCLKSTARTED REG(0x40000000u + 0x104u)
#define CLOCK_HFCLKSTAT           REG(0x40000000u + 0x40Cu)
#define CLOCK_LFCLKSRC            REG(0x40000000u + 0x518u)

#define WDT_TASKS_START  REG(0x40010000u + 0x000u)
#define WDT_RUNSTATUS    REG(0x40010000u + 0x400u)
#define WDT_CRV          REG(0x40010000u + 0x504u)
#define WDT_RREN         REG(0x40010000u + 0x508u)
#define WDT_CONFIG       REG(0x40010000u + 0x50Cu)

/* UARTE0 @ 0x40002000 -> baseband (EasyDMA, 921600 8N1) */
#define UARTE_TASKS_STARTTX REG(0x40002000u + 0x008u)
#define UARTE_EVENTS_ENDTX  REG(0x40002000u + 0x120u)
#define UARTE_ENABLE        REG(0x40002000u + 0x500u)
#define UARTE_PSEL_RTS      REG(0x40002000u + 0x508u)
#define UARTE_PSEL_TXD      REG(0x40002000u + 0x50Cu)
#define UARTE_PSEL_CTS      REG(0x40002000u + 0x510u)
#define UARTE_PSEL_RXD      REG(0x40002000u + 0x514u)
#define UARTE_BAUDRATE      REG(0x40002000u + 0x524u)
#define UARTE_TXD_PTR       REG(0x40002000u + 0x544u)
#define UARTE_TXD_MAXCNT    REG(0x40002000u + 0x548u)
#define UARTE_CONFIG        REG(0x40002000u + 0x56Cu)

#define UART_TXD_PIN     12u
#define UART_RXD_PIN     14u
#define UART_BAUD_921600 0x0F000000u  /* UARTE (ENABLE=8) 921600 baud */
#define PSEL_DISCONNECT  0xFFFFFFFFu
#define STICK_FRAME_LEN  20u          /* 0x96 header(7) + 13-byte payload */

#define CSN_PIN     10u
#define XFER_LEN    0x407u            /* 1031 bytes */
#define DFU_MAGIC   0xB1u             /* GPREGRET value the MBR reads -> DFU */

/* TIMER0 uses the 16 MHz peripheral clock divided by 16 (1 MHz free-running). */
#define TIMER_REG(offset) REG(0x40008000u + (offset))
#define STATUS_US        20000u  /* 50 Hz 0x69 status frame cadence */
#define HB_US          1000000u  /* 1 Hz stock RC3 (rc171) identity & heartbeat cadence */
#define INPUT_US        120000u
#define SPI_WAIT_LIMIT 3000000u
#ifdef RC_N3_CUSTOM
/* Preserve the 1031-byte wire frame and a single CS assertion. Keep both
 * RAM pointers word-aligned and each count within the 10-bit MAXCNT. */
#define DMA_CHUNK 1020u
#define INITIAL_SP 0x20006000u
_Static_assert(DMA_CHUNK <= 0x3ff && DMA_CHUNK % 4 == 0, "Invalid N3 DMA count");
#else
#define DMA_CHUNK XFER_LEN
#define INITIAL_SP 0x20005678u
#endif

#ifndef RC_FIRMWARE_TEST
static inline void dsb(void) { __asm volatile("dsb" ::: "memory"); }
#endif
static uint32_t now_us(void) {
    TIMER_REG(0x048u) = 1u; /* capture counter into CC[2] */
    return TIMER_REG(0x548u);
}

_Alignas(4) static uint8_t txbuf[XFER_LEN];
_Alignas(4) static uint8_t rxbuf[XFER_LEN];
_Alignas(4) static uint8_t uart_txbuf[STICK_FRAME_LEN];

/* Live channel state fed by the host and consumed by the loop. */
static volatile uint8_t  g_stick13[13];
static bool uart_pending, uart_busy, echo_pending, have_input, status_sent, hb_sent;
static uint32_t last_input_us, last_status_us, last_hb_us;
static uint16_t g_hb_duml_seq;
static uint8_t  g_hb_cnt;
static bool sticks_fresh(void) {
    return have_input && (uint32_t)(now_us() - last_input_us) < INPUT_US;
}

enum { RC_REPLY_Q_MAX = 8u };
typedef struct {
    uint8_t src, dst, cset, cid;
    uint16_t seq;
} rc_duml_req;
static rc_duml_req rc_q[RC_REPLY_Q_MAX];
static uint8_t rc_q_count;
static struct {
    uint8_t pending, src, dst;
    uint16_t seq;
} probe;
static uint8_t  g_status_seq, g_frame_seq;
static uint8_t  g_rssi_abs, g_sig_quality;
static bool     g_have_signal;
static bool     ver_pending, ver_sent;
static uint8_t  fw_entry_tries;
static uint8_t  timer_stall_count;

static void wdt_feed(void);

/*
 * DFU door — feed WDT, release SPIM0, set GPREGRET=0xB1, and SYSRESETREQ.
 * GPREGRET is retained across SYSRESETREQ (unlike WDT/pin reset, which clear
 * GPREGRET on nRF52810), so the MBR enters DFU immediately. Feeding the 300 s
 * WDT right before reset gives both rc_flash (~10 s) and DJI Assistant 2
 * (~50-80 s) an uninterrupted flashing window.
 */
__attribute__((noreturn))
static void enter_bootloader(void) {
#ifndef RC_FIRMWARE_TEST
    __asm volatile("cpsid i" ::: "memory");
#endif
    wdt_feed();
    SPIM_ENABLE = 0u;
    POWER_GPREGRET = DFU_MAGIC;
    dsb();
    SCB_AIRCR = (SCB_AIRCR & 0x700u) | 0x05FA0004u;
    dsb();
    for (;;) { }
}

/*
 * Build the outgoing SPI frame (MOSI): 0x69 cmd_id=2 status (rc-sta=2, the
 * captured "connected" value) at offset 0 so the UI shows connected; then, when
 * gfsk has queried, a 0x96/type-1 DUML answering cmd 0x51 with our serial; then,
 * while the host is feeding sticks, a 0x96/type-2 echo of g_stick13 (lets a
 * host-side strace confirm reception without the air unit, and moves the UI
 * bars). Frames pack back-to-back from 0; the tail stays zero.
 */
static void rc_build_report_frame(uint8_t *tx, uint32_t len) {
    uint32_t off = 0, i;

    for (i = 0; i < len; i++) tx[i] = 0;

    if (fw_entry_tries > 0u) {
        if (len >= 9u) (void)rc_build_fw_entry_ack69(tx, g_status_seq++);
        return;
    }

    bool fresh = sticks_fresh();
    uint32_t now = now_us();
    if (!status_sent || (uint32_t)(now - last_status_us) >= STATUS_US) {
        uint8_t rssi_abs = g_have_signal ? g_rssi_abs : 50u;
        uint8_t quality = g_have_signal ? g_sig_quality : 100u;
        off = rc_build_status69(tx, g_status_seq++, fresh ? 2u : 0u,
                                fresh ? rssi_abs : 127u, fresh ? quality : 0u);
        last_status_us = now;
        status_sent = true;
    }

    if ((ver_pending || !ver_sent) && off + 12u <= len)
        off += rc_build_ver69(tx + off, g_status_seq++,
                              RC_VER_B0, RC_VER_B1, RC_VER_B2, RC_VER_B3);

    if (probe.pending) {
        static const uint8_t reply[] = RC_PROBE_REPLY;
        uint8_t duml[13 + sizeof reply - 1];
        uint32_t n = rc_duml_build(duml, probe.dst, probe.src, probe.seq, 0x80u,
                                   RC_CMD_SET, RC_CID_PROBE, reply, sizeof reply - 1);
        if (off + 7u + n <= len)
            off += rc_wrap_96(tx + off, 0x01u, g_frame_seq++, duml, n);
    }
    for (uint8_t q = 0; q < rc_q_count; ++q) {
        const rc_duml_req *r = &rc_q[q];
        uint8_t pl[50];
        uint32_t plen = 0;
        if (r->cset == 0x00u && r->cid == 0x51u) {
            pl[0] = 0x00u;
            pl[1] = (uint8_t)(RC_SERIAL_LEN & 0xFFu);
            pl[2] = (uint8_t)(RC_SERIAL_LEN >> 8);
            for (i = 0; i < RC_SERIAL_LEN; i++) pl[3u + i] = (uint8_t)RC_SERIAL[i];
            plen = 3u + RC_SERIAL_LEN;
        } else if (r->cset == 0x00u && r->cid == 0x4fu) {
            static const uint8_t act[13] = {
                0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01
            };
            for (i = 0; i < sizeof act; i++) pl[i] = act[i];
            plen = sizeof act;
        } else if (r->cset == 0x00u && r->cid == 0xffu) {
            static const char ver[] = "NAVI rc171 20240830|220905";
            for (i = 0; i < 50u; i++) pl[i] = i < sizeof ver - 1 ? (uint8_t)ver[i] : 0u;
            plen = 50u;
        } else if (r->cset == 0x06u && r->cid == 0x1au) {
            static const uint8_t s1a[6] = {0x00, 0x02, 0x00, 0x00, 0x00, 0x00};
            for (i = 0; i < sizeof s1a; i++) pl[i] = s1a[i];
            plen = sizeof s1a;
        } else if (r->cset == 0x21u && r->cid == 0x05u) {
            pl[0] = 0x00u;
            plen = 1u;
        } else if (r->cset == 0x06u && r->cid == 0x2eu) {
            pl[0] = pl[1] = pl[2] = 0x00u;
            plen = 3u;
        }
        if (plen > 0u) {
            uint8_t duml[13u + 50u];
            uint32_t dn = rc_duml_build(duml, r->dst, r->src, r->seq, 0x80u,
                                        r->cset, r->cid, pl, plen);
            if (off + 7u + dn <= len)
                off += rc_wrap_96(tx + off, 0x01u, g_frame_seq++, duml, dn);
        }
    }

    if (fresh && echo_pending && off + STICK_FRAME_LEN <= len) {
        uint8_t copy[13];
        for (i = 0; i < 13u; i++) copy[i] = g_stick13[i];
        off += rc_wrap_96(tx + off, 0x02u, g_frame_seq++, copy, 13u);
    }

    if (fresh && (!hb_sent || (uint32_t)(now - last_hb_us) >= HB_US)) {
        static const uint8_t hb_dsts[3] = {0x02u, 0x1cu, 0x1du}; /* FC, Goggles, Gimbal */
        static const uint8_t bat[6] = {0x84u, 0x07u, 0x00u, 0x00u, 0x4au, 0x00u};
        uint8_t duml[13u + 64u], hb_pl[3], rc_pl[64];
        hb_pl[0] = 0x01u;
        hb_pl[1] = g_hb_cnt++;
        hb_pl[2] = 0x80u;
        for (i = 0; i < 3u; i++) {
            uint32_t dn = rc_duml_build(duml, 0x06u, hb_dsts[i], g_hb_duml_seq++,
                                        0x00u, 0x21u, 0x06u, hb_pl, 3u);
            if (off + 7u + dn <= len)
                off += rc_wrap_96(tx + off, 0x01u, g_frame_seq++, duml, dn);
        }
        for (i = 0; i < 64u; i++) rc_pl[i] = 0u;
        rc_pl[0] = 'r'; rc_pl[1] = 'c'; rc_pl[2] = '1'; rc_pl[3] = '7'; rc_pl[4] = '1';
        rc_pl[34] = 0x1cu; rc_pl[35] = 0x05u; rc_pl[41] = 0x06u;
        {
            uint32_t dn = rc_duml_build(duml, 0x06u, 0xbcu, g_hb_duml_seq++,
                                        0x40u, 0x00u, 0x81u, rc_pl, 64u);
            if (off + 7u + dn <= len)
                off += rc_wrap_96(tx + off, 0x01u, g_frame_seq++, duml, dn);
        }
        rc_pl[34] = 0x02u; rc_pl[35] = 0x00u;
        {
            uint32_t dn = rc_duml_build(duml, 0x06u, 0x02u, g_hb_duml_seq++,
                                        0x40u, 0x00u, 0x82u, rc_pl, 64u);
            if (off + 7u + dn <= len)
                off += rc_wrap_96(tx + off, 0x01u, g_frame_seq++, duml, dn);
        }
        {
            uint32_t dn = rc_duml_build(duml, 0x06u, 0x02u, g_hb_duml_seq++,
                                        0x00u, 0x06u, 0x1eu, bat, 6u);
            if (off + 7u + dn <= len)
                off += rc_wrap_96(tx + off, 0x01u, g_frame_seq++, duml, dn);
        }
        last_hb_us = now;
        hb_sent = true;
    } else if (!fresh) {
        hb_sent = false;
    }
    (void)off;
}

/* Each accepted report authorizes at most one UARTE EasyDMA frame (non-blocking). */
static void rc_send_sticks_to_baseband(void) {
    uint32_t sum = 0;
    unsigned i;

    if (!uart_pending) return;
    uart_pending = false;
    if (!sticks_fresh()) return;

    if (uart_busy) {
        for (uint32_t w = 0; w < SPI_WAIT_LIMIT && !UARTE_EVENTS_ENDTX; ++w) { }
        if (!UARTE_EVENTS_ENDTX) return;
        uart_busy = false;
#ifdef RC_N3_CUSTOM
        if (!sticks_fresh()) return;
#endif
    }

    uart_txbuf[0] = 0x96u;
    uart_txbuf[1] = (uint8_t)(STICK_FRAME_LEN & 0xFFu);
    uart_txbuf[2] = (uint8_t)(STICK_FRAME_LEN >> 8);
    uart_txbuf[5] = 0x02u;
    uart_txbuf[6] = 0u; /* frame sequence byte */
    for (i = 0; i < 13u; i++) uart_txbuf[7u + i] = g_stick13[i];
    for (i = 5u; i < STICK_FRAME_LEN; i++) sum += uart_txbuf[i];
    uart_txbuf[3] = (uint8_t)(sum & 0xFFu);
    uart_txbuf[4] = (uint8_t)((sum >> 8) & 0xFFu);

    UARTE_TXD_PTR = (uint32_t)(uintptr_t)uart_txbuf;
    UARTE_TXD_MAXCNT = STICK_FRAME_LEN;
    UARTE_EVENTS_ENDTX = 0u;
    dsb();
    UARTE_TASKS_STARTTX = 1u;
    uart_busy = true;
}

/*
 * Parse the MISO frame gfsk clocked back. Scans SOF-delimited wl frames for:
 *  - 0x96/type-1 DUML serial query (cmd_id 0x51) -> answer it next report;
 *  - our private DUML (cmd_set RC_CMD_SET): STICK -> g_stick13 + keepalive,
 *    KEEPALIVE -> keepalive, REFLASH -> return 1 (door 3 -> DFU).
 * Returns non-zero only to request DFU.
 */
static int rc_parse_host_frame(const uint8_t *rx, uint32_t len) {
    uint32_t i = 0;

    while (i + 2u < len) {
        if (rx[i] == 0x96u) {
            uint32_t flen = (uint32_t)rx[i + 1] | ((uint32_t)rx[i + 2] << 8);
            if (flen >= 20u && i + flen <= len && rx[i + 5] == 0x01u) {
                const uint8_t *d = rx + i + 7;            /* DUML V1 at +7 */
                if (rc_valid_request(rx + i, flen)) {
                    uint8_t cset = d[9], cid = d[10];
                    if ((cset == 0x00u && (cid == 0x51u || cid == 0x4fu || cid == 0xffu)) ||
                        (cset == 0x06u && (cid == 0x1au || cid == 0x2eu)) ||
                        (cset == 0x21u && cid == 0x05u)) {
                        if (rc_q_count < RC_REPLY_Q_MAX) {
                            rc_duml_req *r = &rc_q[rc_q_count++];
                            r->src = d[4];
                            r->dst = d[5];
                            r->seq = (uint16_t)(d[6] | (d[7] << 8));
                            r->cset = cset;
                            r->cid = cid;
                        }
                    } else if (cset == RC_CMD_SET && cid == RC_CID_PROBE && flen == 20u) {
                        probe.src = d[4];
                        probe.dst = d[5];
                        probe.seq = (uint16_t)(d[6] | (d[7] << 8));
                        probe.pending = 1;
                    } else if (cset == RC_CMD_SET && cid == RC_CID_REFLASH && flen == 20u) {
                        return 1;                         /* door 3 */
                    } else if (cset == RC_CMD_SET && cid == RC_CID_STICK &&
                               flen == 33u) {
                        for (uint32_t k = 0; k < 13u; k++) g_stick13[k] = d[11u + k];
                        last_input_us = now_us();
                        have_input = uart_pending = echo_pending = true;
                    } else if (cset == RC_CMD_SET && cid == RC_CID_KEEPALIVE && flen == 20u) {
                        /* Accepted for host compatibility; idle timeout is disabled. */
                    } else if (cset == RC_CMD_SET && cid == RC_CID_SIGNAL && flen == 22u) {
                        g_rssi_abs = d[11];
                        g_sig_quality = d[12] <= 100u ? d[12] : 100u;
                        g_have_signal = true;
                    }
                }
                i += flen;
                continue;
            }
        }
        if (rx[i] == 0x69u) {
            uint32_t l69 = rx[i + 1] & 0x3Fu;
            if (l69 >= 7u && i + l69 <= len) {
                uint8_t csum = 0;
                for (uint32_t k = 4u; k < l69; ++k) csum = (uint8_t)(csum + rx[i + k]);
                if (csum == rx[i + 3]) {
                    uint8_t cid69 = rx[i + 4] & 0x1Fu;
                    if (cid69 == 1u) ver_pending = true;
                    else if (cid69 == 7u && fw_entry_tries == 0u) fw_entry_tries = 1u;
                }
                i += l69;
                continue;
            }
        }
        i++;
    }
    return 0;
}

/* Start external 32 MHz HFXO for accurate 921600 bps UART timing. */
static bool hfclk_start(void) {
    POWER_TASKS_CONSTLAT = 1u;
    if ((CLOCK_HFCLKSTAT & 0x00010001u) == 0x00010001u) return true;
    CLOCK_EVENTS_HFCLKSTARTED = 0u;
    CLOCK_TASKS_HFCLKSTART = 1u;
    for (unsigned i = 0; i < 1000000u && !CLOCK_EVENTS_HFCLKSTARTED; ++i) {}
    return CLOCK_EVENTS_HFCLKSTARTED != 0u;
}

/* The bootloader may already own a running watchdog with locked settings. */
static bool wdt_arm(void) {
    if (WDT_RUNSTATUS & 1u) return (WDT_RREN & 0xffu) != 0;
    if (!(REG(0x40000418u) & (1u << 16))) { /* LFCLKSTAT.STATE */
        CLOCK_LFCLKSRC = 0u;
        CLOCK_EVENTS_LFCLKSTARTED = 0u;
        CLOCK_TASKS_LFCLKSTART = 1u;
        for (unsigned i = 0; i < 1000000u && !CLOCK_EVENTS_LFCLKSTARTED; ++i) {}
        if (!CLOCK_EVENTS_LFCLKSTARTED) return false;
    }
    WDT_CRV = 9830400u; /* 300 s at 32768 Hz LFCLK (uninterrupted DFU window for rc_flash & DJI Assistant 2) */
    WDT_RREN = 1u;
    WDT_CONFIG = 0x09u;
    WDT_TASKS_START = 1u;
    dsb();
    for (unsigned i = 0; i < 1000000u; ++i)
        if (WDT_RUNSTATUS & 1u) return (WDT_RREN & 0xffu) != 0;
    return false;
}

static void wdt_feed(void) {
    uint32_t enabled = WDT_RREN;
    for (unsigned i = 0; i < 8; ++i)
        if (enabled & (1u << i)) REG(0x40010600u + 4u*i) = 0x6e524635u;
}

static bool recovery_timer_start(void) {
    TIMER_REG(0x004u) = 1u; /* stop, clear inherited configuration */
    TIMER_REG(0x308u) = ~0u;
    TIMER_REG(0x200u) = 0;
    TIMER_REG(0x504u) = 0;
    TIMER_REG(0x508u) = 3u;
    TIMER_REG(0x510u) = 4u;
    TIMER_REG(0x00cu) = 1u;
    TIMER_REG(0x140u) = TIMER_REG(0x144u) = 0;
    TIMER_REG(0x000u) = 1u;
    for (unsigned i = 0; i < 100000u; ++i) {
        if (now_us() != 0) return true;
    }
    return false;
}

/* Only recover on hardware timer stall; DFU entry is handled by 0x40/0xFE, 0x69 cmd=7, WDT and Fault. */
static bool recovery_due(uint32_t previous) {
    uint32_t now = now_us();
    if (now == previous) {
        if (++timer_stall_count >= 3u) return true;
    } else {
        timer_stall_count = 0u;
    }
    return false;
}

/* SPIM0 master: SCK=P0.09 MOSI=P0.06 MISO=P0.05 CSN=P0.10(GPIO) 8Mbps mode0. */
static void spim0_init(void) {
    SPIM_ENABLE = 0u;
#ifdef RC_N3_CUSTOM
    /* Match the stock S0H1 drive on SCK/MOSI. Set idle levels before
     * enabling the outputs so initialization cannot select the peer. */
    P0_OUTSET = 1u << CSN_PIN;
    P0_OUTCLR = (1u << 9) | (1u << 6);
    P0_PIN_CNF(9) = 0x203u;
    P0_PIN_CNF(6) = 0x203u;
    P0_PIN_CNF(5) = 0u;
#endif
    P0_DIRSET = (1u << CSN_PIN);
    P0_OUTSET = (1u << CSN_PIN);
    SPIM_PSEL_SCK  = 9u;
    SPIM_PSEL_MOSI = 6u;
    SPIM_PSEL_MISO = 5u;
    SPIM_FREQUENCY = 0x80000000u;
    SPIM_CONFIG    = 0u;
    SPIM_ORC       = 0xFFu;
    SPIM_ENABLE    = 7u;
}

/* UARTE0 -> baseband: TXD=P0.12 RXD=P0.14 921600 8N1 no flow control (EasyDMA, matches stock). */
static void rc_uart_init(void) {
    UARTE_ENABLE = 0u;
    P0_OUTSET = (1u << UART_TXD_PIN);
    P0_PIN_CNF(UART_TXD_PIN) = 0x303u; /* Output, input disconnect, H0H1 high drive */
    UARTE_PSEL_TXD = UART_TXD_PIN;
    UARTE_PSEL_RXD = UART_RXD_PIN;
    UARTE_PSEL_RTS = PSEL_DISCONNECT;
    UARTE_PSEL_CTS = PSEL_DISCONNECT;
    UARTE_CONFIG   = 0u;
    UARTE_BAUDRATE = UART_BAUD_921600;
    UARTE_ENABLE   = 8u;
}

/* Keep CS asserted across EasyDMA segments of one host transaction. A timed
 * out DMA must be quiescent before either buffer can be used again. */
static bool spim0_transfer(uint8_t *tx, uint8_t *rx, uint32_t len) {
    P0_OUTCLR = 1u << CSN_PIN;
    bool ok = true;
    for (uint32_t off = 0; off < len; off += DMA_CHUNK) {
        uint32_t n = len - off;
        if (n > DMA_CHUNK) n = DMA_CHUNK;
        SPIM_TXD_PTR = (uint32_t)(uintptr_t)(tx + off);
        SPIM_RXD_PTR = (uint32_t)(uintptr_t)(rx + off);
        SPIM_RXD_MAXCNT = SPIM_TXD_MAXCNT = n;
        SPIM_EVENTS_END = 0;
        dsb();
        SPIM_TASKS_START = 1u;
        for (unsigned i = 0; i < SPI_WAIT_LIMIT && !SPIM_EVENTS_END; ++i) {}
        if (!SPIM_EVENTS_END) {
            REG(0x40004104u) = 0; /* EVENTS_STOPPED */
            REG(0x40004014u) = 1; /* TASKS_STOP */
            for (unsigned i = 0; i < SPI_WAIT_LIMIT && !REG(0x40004104u); ++i) {}
            if (!REG(0x40004104u)) enter_bootloader();
            ok = false;
            break;
        }
        if (REG(0x4000453cu) != n || REG(0x4000454cu) != n) {
            ok = false;
            break;
        }
    }
    dsb();
    P0_OUTSET = 1u << CSN_PIN;
    return ok;
}

static int process_transfer(bool complete) {
    if (fw_entry_tries > 0u) {
        /* Enter DFU right after the 0x69 cmd_id=7 ACK transfer completes,
         * or after 2 attempts if SPI fails so DFU entry can never stall. */
        if (complete || fw_entry_tries >= 2u) return 1;
        ++fw_entry_tries;
        return 0;
    }
#ifdef RC_N3_CUSTOM
    /* If the peripheral never completes a frame, no host command can
     * reach us. Stop feeding a broken SPI link indefinitely. */
    static unsigned failures;
    if (!complete) return ++failures >= 32u;
    failures = 0;
#else
    if (!complete) return 0;
#endif
    probe.pending = rc_q_count = echo_pending = 0;
    ver_pending = false;
    ver_sent = true;
    return rc_parse_host_frame(rxbuf, sizeof rxbuf);
}

#ifndef RC_FIRMWARE_TEST
__attribute__((used, noreturn))
void Reset_Handler(void) {
    __asm volatile("cpsid i" ::: "memory");
    POWER_GPREGRET = DFU_MAGIC;
    REG(0xe000ed08u) = 0x1000u; /* VTOR */
    REG(0xe000e010u) = 0;       /* SysTick */
    REG(0xe000ed04u) = (1u << 25) | (1u << 27); /* clear pending SysTick/PendSV */
    REG(0xe000e180u) = ~0u;     /* mask and clear inherited external IRQs */
    REG(0xe000e280u) = ~0u;
    dsb();
    __asm volatile("isb" ::: "memory");
    extern uint32_t __bss_start__, __bss_end__;
    for (volatile uint32_t *p = &__bss_start__; p < &__bss_end__; p++) *p = 0u;
    if (!hfclk_start() || !wdt_arm() || !recovery_timer_start()) enter_bootloader();
    __asm volatile("movs r0, #0\n\tmsr basepri, r0\n\tcpsie f\n\tcpsie i" ::: "r0", "memory");
    spim0_init();
    rc_uart_init();
    for (;;) {
        uint32_t started = now_us();
        rc_build_report_frame(txbuf, sizeof txbuf);
        if (process_transfer(spim0_transfer(txbuf, rxbuf, sizeof rxbuf))) enter_bootloader();
        if (recovery_due(started)) enter_bootloader();
        rc_send_sticks_to_baseband();
        wdt_feed();
        for (volatile uint32_t d = 0; d < 2000u; d++) {}
    }
}

__attribute__((used, noreturn))
void Fault_Handler(void) { enter_bootloader(); }

/* All external IRQs, including either TIMER0 compare, request recovery. */
__attribute__((section(".isr_vector"), used))
const uint32_t vector_table[48] = {
    INITIAL_SP, (uint32_t)Reset_Handler,
    [2 ... 6] = (uint32_t)Fault_Handler,
    [11 ... 12] = (uint32_t)Fault_Handler,
    [14 ... 47] = (uint32_t)Fault_Handler,
};
#endif
