/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t regs[0x11000/4], irq, bytes, p0_pin_cnf_12, p0_dummy;
static uint8_t uart_tx_log[64];
static uint8_t *uart_dma_ptr;
static enum { FULL, SHORT, TIMEOUT } mode;
static unsigned segments, total;
#ifdef RC_N3_CUSTOM
static uint32_t pins[16], cs_low, cs_high, first_tx, first_rx;
static bool short_tail;
#endif
static uint32_t *reg(uint32_t addr) {
    if (addr == 0xe000e100u) return &irq;
    if (addr == 0x50000730u) return &p0_pin_cnf_12;
#ifdef RC_N3_CUSTOM
    if (addr >= 0x50000700u && addr < 0x50000740u) return &pins[(addr - 0x50000700u)/4];
    if (addr == 0x50000508u) return &cs_high;
    if (addr == 0x5000050cu) return &cs_low;
#endif
    if (addr == 0x50000508u || addr == 0x5000050cu || addr == 0x50000518u) return &p0_dummy;
    assert(addr >= 0x40000000u && addr < 0x40011000u);
    if (addr == 0x40004118u && regs[0x4010/4]) {
        regs[0x4010/4] = 0;
        unsigned count = regs[0x4538/4];
#ifdef RC_N3_CUSTOM
        assert(cs_low == (1u << 10) && !cs_high);
        assert(count <= 0x3ff && (count == 1020 || count == 11));
        if (count == 1020) {
            first_rx = regs[0x4534/4];
            first_tx = regs[0x4544/4];
        } else {
            assert(regs[0x4534/4] == first_rx + 1020);
            assert(regs[0x4544/4] == first_tx + 1020);
        }
#endif
        assert(count <= 1031 && count == regs[0x4548/4]);
        ++segments;
        total += count;
        regs[0x4118/4] = mode != TIMEOUT;
        regs[0x453c/4] = count - (mode == SHORT);
        regs[0x454c/4] = count;
#ifdef RC_N3_CUSTOM
        if (short_tail && count == 11) --regs[0x454c/4];
#endif
    }
    if (addr == 0x40004104u && regs[0x4014/4]) regs[0x4104/4] = 1;
    if (addr == 0x40002120u && regs[0x2008/4]) {
        regs[0x2008/4] = 0;
        unsigned n = regs[0x2548/4];
        for (unsigned k = 0; k < n && uart_dma_ptr; ++k) {
            if (bytes < sizeof uart_tx_log) uart_tx_log[bytes] = uart_dma_ptr[k];
            ++bytes;
        }
        regs[0x2120/4] = 1;
    }
    return &regs[(addr - 0x40000000u)/4];
}
#define REG(a) (*reg(a))
#define RC_FIRMWARE_TEST
static void dsb(void) {}
#include "../firmware/main.c"

static unsigned packet(uint8_t id, unsigned size) {
    uint8_t d[64], payload[13] = {42};
    memset(rxbuf, 0, sizeof rxbuf);
    unsigned n = rc_duml_build(d, 1, 2, 3, 0, RC_CMD_SET, id, payload, size);
    return rc_wrap_96(rxbuf, 1, 0, d, n);
}
int main(void) {
    uart_dma_ptr = uart_txbuf;
    assert(!hfclk_start() && POWER_TASKS_CONSTLAT == 1u && CLOCK_TASKS_HFCLKSTART == 1u);
    CLOCK_HFCLKSTAT = 0x00010001u;
    assert(hfclk_start());
    rc_uart_init();
    assert(p0_pin_cnf_12 == 0x303u && UARTE_BAUDRATE == UART_BAUD_921600 && UARTE_ENABLE == 8u);
    assert(!wdt_arm() && !WDT_TASKS_START);
    REG(0x40000418u) = 1u << 16;
    assert(!wdt_arm() && WDT_TASKS_START && WDT_CRV == 9830400u);
    WDT_RUNSTATUS = 1;
    assert(wdt_arm());
    wdt_feed();
    assert(REG(0x40010600u) == 0x6e524635u);
    assert(!recovery_timer_start());
    TIMER_REG(0x548u) = 10;
    assert(recovery_timer_start() && irq == 0u);
    assert(!recovery_due(10) && !recovery_due(10) && recovery_due(10));
    assert(!recovery_due(9) && !recovery_due(10));
    /* Long idle time must NOT trigger DFU (idle timeout disabled in RCBR/2.4). */
    TIMER_REG(0x548u) = 0x70000000u;
    assert(!recovery_due(10));
    TIMER_REG(0x548u) = 10;
    packet(RC_CID_KEEPALIVE, 0);
    assert(!process_transfer(true));
#ifdef RC_N3_CUSTOM
    spim0_init();
    assert(SPIM_PSEL_SCK == 9 && SPIM_PSEL_MOSI == 6 && SPIM_PSEL_MISO == 5);
    assert(pins[9] == 0x203 && pins[6] == 0x203 && pins[5] == 0);
    assert(cs_high == 1u << CSN_PIN);
    cs_low = cs_high = 0;
    assert(spim0_transfer(txbuf, rxbuf, XFER_LEN));
    assert(segments == 2 && total == XFER_LEN && cs_high == 1u << CSN_PIN);
    cs_low = cs_high = 0;
    short_tail = true;
    packet(RC_CID_STICK, 13);
    assert(!spim0_transfer(txbuf, rxbuf, XFER_LEN));
    assert(cs_high == 1u << CSN_PIN && !process_transfer(false) && !uart_pending);
    short_tail = false;
    for (unsigned i = 1; i < 31; ++i) assert(!process_transfer(false));
    assert(process_transfer(false));
    packet(RC_CID_KEEPALIVE, 0);
    assert(!process_transfer(true));
#else
    assert(spim0_transfer(txbuf, rxbuf, XFER_LEN));
    assert(segments == 1 && total == XFER_LEN);
#endif
    packet(RC_CID_STICK, 13);
    assert(!process_transfer(true));
    rc_send_sticks_to_baseband();
    assert(regs[0x2008/4] == 1 && UARTE_EVENTS_ENDTX == 1);
    assert(bytes == 20 && uart_tx_log[0] == 0x96u && uart_tx_log[5] == 0x02u && uart_tx_log[6] == 0u);
    assert(uart_tx_log[7] == 42u);
    TIMER_REG(0x548u) = 100;
    for (mode = SHORT; mode <= TIMEOUT; ++mode) {
#ifdef RC_N3_CUSTOM
        cs_high = cs_low = 0;
#endif
        bool complete = spim0_transfer(txbuf, rxbuf, XFER_LEN);
        assert(!complete && !process_transfer(complete));
        rc_send_sticks_to_baseband();
        assert(bytes == 20);
    }
    packet(RC_CID_KEEPALIVE, 0);
    assert(!process_transfer(true));
    for (int i = 0; i < 100; ++i) rc_send_sticks_to_baseband();
    assert(bytes == 20);
    TIMER_REG(0x548u) += INPUT_US;
    status_sent = false;
    rc_build_report_frame(txbuf, sizeof txbuf);
    assert(txbuf[11] == 0 && txbuf[49] == 0);
    packet(RC_CID_STICK, 13);
    process_transfer(true);
    TIMER_REG(0x548u) += INPUT_US;
    rc_send_sticks_to_baseband();
    assert(bytes == 20);
    packet(RC_CID_PROBE, 0);
    process_transfer(true);
#ifdef RC_N3_CUSTOM
    status_sent = true;
    last_status_us = now_us();
#endif
    rc_build_report_frame(txbuf, sizeof txbuf);
#ifdef RC_N3_CUSTOM
    assert(txbuf[0] == 0x96 && txbuf[5] == 1);
    assert(!memcmp(txbuf + 7 + 11, "RCBR/2.5-N3", sizeof "RCBR/2.5-N3" - 1));
#endif
    process_transfer(false);
    assert(probe.pending);
    {
        uint8_t d[64], sig[2] = {75, 50};
        memset(rxbuf, 0, sizeof rxbuf);
        unsigned dn = rc_duml_build(d, 1, 2, 4, 0, RC_CMD_SET, RC_CID_SIGNAL, sig, 2);
        rc_wrap_96(rxbuf, 1, 0, d, dn);
        assert(!process_transfer(true));
        packet(RC_CID_STICK, 13);
        assert(!process_transfer(true));
        status_sent = false;
        rc_build_report_frame(txbuf, sizeof txbuf);
        assert(txbuf[0x09] == 75 && txbuf[0x0b] == 2 && txbuf[0x0c] == 100 && txbuf[0x0e] == 50);
    }
    /* Concurrent RC3 identity queries (0x00/0x51 SN + 0x00/0x4f active + 0x00/0xff ver). */
    {
        uint8_t d[64], req1[1] = {3}, req2[9] = {4};
        memset(rxbuf, 0, sizeof rxbuf);
        unsigned off = 0;
        unsigned dn = rc_duml_build(d, 0x1c, 0x2d, 10, 0, 0x00, 0x51, req1, 1);
        off += rc_wrap_96(rxbuf + off, 1, 0, d, dn);
        dn = rc_duml_build(d, 0x1c, 0x2d, 11, 0, 0x00, 0x4f, req2, 9);
        off += rc_wrap_96(rxbuf + off, 1, 1, d, dn);
        dn = rc_duml_build(d, 0x1c, 0x2d, 12, 0, 0x00, 0xff, req1, 1);
        off += rc_wrap_96(rxbuf + off, 1, 2, d, dn);
        assert(!process_transfer(true));
        assert(rc_q_count == 3);
        status_sent = true;
        last_status_us = now_us();
        rc_build_report_frame(txbuf, sizeof txbuf);
        /* First reply at offset 0 is 0x96/type-1 carrying 0x00/0x51 SN ack. */
        assert(txbuf[0] == 0x96 && txbuf[5] == 1 && txbuf[7] == 0x55);
        assert(txbuf[7 + 9] == 0x00 && txbuf[7 + 10] == 0x51);
        assert(memcmp(txbuf + 7 + 14, RC_SERIAL, RC_SERIAL_LEN) == 0);
    }
    /* Stock 0x69 cmd_id=1 (get_version) replies with 12-byte 01.00.00.01 frame. */
    {
        memset(rxbuf, 0, sizeof rxbuf);
        rxbuf[0] = 0x69; rxbuf[1] = 0x48; rxbuf[2] = 0x56;
        rxbuf[4] = 1; rxbuf[5] = 0; rxbuf[6] = 0; rxbuf[7] = 0;
        rxbuf[3] = 1;
        assert(!process_transfer(true) && ver_pending);
        status_sent = true;
        last_status_us = now_us();
        rc_build_report_frame(txbuf, sizeof txbuf);
        assert(txbuf[0] == 0x69 && (txbuf[1] & 0x3fu) == 12u && txbuf[2] == 0x65);
        assert(txbuf[4] == 1 && txbuf[8] == RC_VER_B0 && txbuf[9] == RC_VER_B1 &&
               txbuf[10] == RC_VER_B2 && txbuf[11] == RC_VER_B3);
        uint8_t sum = 0;
        for (unsigned k = 4; k < 12; ++k) sum = (uint8_t)(sum + txbuf[k]);
        assert(sum == txbuf[3]);
        memset(rxbuf, 0, sizeof rxbuf);
        assert(!process_transfer(true) && !ver_pending && ver_sent);
    }
    /* Stock 0x69 cmd_id=7 (FW_ENTRY) sends 9-byte ACK first, then enters DFU. */
    {
        memset(rxbuf, 0, sizeof rxbuf);
        rxbuf[0] = 0x69; rxbuf[1] = 0x48; rxbuf[2] = 0x56;
        rxbuf[4] = 7; rxbuf[5] = 0; rxbuf[6] = 0; rxbuf[7] = 0;
        rxbuf[3] = 7;
        assert(!process_transfer(true) && fw_entry_tries == 1u);
        rc_build_report_frame(txbuf, sizeof txbuf);
        assert(txbuf[0] == 0x69 && (txbuf[1] & 0x3fu) == 9u && txbuf[2] == 0x65);
        assert(txbuf[4] == 7 && txbuf[8] == 0);
        uint8_t sum = 0;
        for (unsigned k = 4; k < 9; ++k) sum = (uint8_t)(sum + txbuf[k]);
        assert(sum == txbuf[3]);
        /* If SPI fails once on the ACK, retry once and still enter DFU on 2nd failure. */
        assert(!process_transfer(false) && fw_entry_tries == 2u);
        assert(process_transfer(false));
        /* Normal path: complete ACK transfer immediately enters DFU. */
        fw_entry_tries = 0;
        assert(!process_transfer(true) && fw_entry_tries == 1u);
        rc_build_report_frame(txbuf, sizeof txbuf);
        assert(process_transfer(true));
        fw_entry_tries = 0;
        rxbuf[3] ^= 1;
        assert(!process_transfer(true) && fw_entry_tries == 0u);
    }
    unsigned n = packet(RC_CID_REFLASH, 0);
    for (unsigned i = 0; i < n; ++i) assert(!rc_parse_host_frame(rxbuf, i));
    assert(process_transfer(true));
    rxbuf[3] ^= 1;
    assert(!process_transfer(true));
    rxbuf[3] ^= 1;
    rxbuf[7+3]++;
    rxbuf[7+4]--;
    assert(!process_transfer(true));
    puts("Firmware recovery, malformed frames and stale UART suppression OK");
}
