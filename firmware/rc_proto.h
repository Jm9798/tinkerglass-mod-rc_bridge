/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Wire-protocol encoders for the nRF RC-link emulator: the goggles' gfsk SPI
 * link (0x69 management + 0x96 remote frames) and the DUML V1 frames inside
 * 0x96/data_type-1. Header-only (static) so build.sh keeps compiling just main.c.
 *
 * CRCs are DJI's DUML pair (CRC-8/MAXIM seed 0x77, CRC-16/KERMIT-shape seed
 * 0x3692), the same pair host/core/src/duml.ts implements and tests; computed
 * bitwise here (frames are short, called at most per transaction).
 */
#ifndef RC_PROTO_H
#define RC_PROTO_H

#include <stdint.h>

/* ---- DUML CRCs (match host/core/src/duml.ts) ---------------------------- */
static uint8_t rc_crc8(const uint8_t *d, uint32_t n) {
    uint8_t c = 0x77u;
    for (; n; n--, d++) {
        uint8_t x = (uint8_t)(c ^ *d);
        for (int k = 0; k < 8; k++)
            x = (x & 1u) ? (uint8_t)((x >> 1) ^ 0x8Cu) : (uint8_t)(x >> 1);
        c = x;
    }
    return c;
}

static uint16_t rc_crc16(const uint8_t *d, uint32_t n) {
    uint16_t c = 0x3692u;
    for (; n; n--, d++) {
        uint16_t t = (uint16_t)((c ^ *d) & 0xFFu);
        for (int k = 0; k < 8; k++)
            t = (t & 1u) ? (uint16_t)((t >> 1) ^ 0x8408u) : (uint16_t)(t >> 1);
        c = (uint16_t)(t ^ (c >> 8));
    }
    return c;
}

/* ---- DUML V1 frame (0x55 ...) ------------------------------------------- */
/* Build one DUML V1 frame into out[]; returns its total length. Mirrors
 * duml.ts frame()+makePkt(): 0x55, len, ver|len_hi, crc8(hdr), sender, receiver,
 * seq(LE), cmd_type, cmd_set, cmd_id, payload, crc16(LE). cmd_type carries the
 * response/ack bit (0x80) for our serial reply. */
static uint32_t rc_duml_build(uint8_t *out,
                              uint8_t sender, uint8_t receiver,
                              uint16_t seq, uint8_t cmd_type,
                              uint8_t cmd_set, uint8_t cmd_id,
                              const uint8_t *payload, uint32_t plen) {
    uint32_t n = 13u + plen;           /* 4 hdr + 7 route/cmd + payload + 2 crc */
    uint32_t i;
    uint16_t c16;

    out[0] = 0x55u;
    out[1] = (uint8_t)(n & 0xFFu);
    out[2] = (uint8_t)(((n >> 8) & 3u) | 4u);   /* ver 1 */
    out[3] = rc_crc8(out, 3u);
    out[4] = sender;
    out[5] = receiver;
    out[6] = (uint8_t)(seq & 0xFFu);
    out[7] = (uint8_t)(seq >> 8);
    out[8] = cmd_type;
    out[9] = cmd_set;
    out[10] = cmd_id;
    for (i = 0; i < plen; i++)
        out[11u + i] = payload[i];
    c16 = rc_crc16(out, n - 2u);
    out[n - 2u] = (uint8_t)(c16 & 0xFFu);
    out[n - 1u] = (uint8_t)(c16 >> 8);
    return n;
}

/* ---- 0x96 remote frame (16-bit checksum) -------------------------------- */
/* Wrap inner[] as a 0x96 frame: magic, u16 len LE, u16 checksum LE (16-bit sum
 * of body +5..end), data_type, seq, inner. Returns total length. */
static uint32_t rc_wrap_96(uint8_t *out, uint8_t data_type, uint8_t seq,
                           const uint8_t *inner, uint32_t ilen) {
    uint32_t n = 7u + ilen;
    uint32_t i, sum = 0;

    out[0] = 0x96u;
    out[1] = (uint8_t)(n & 0xFFu);
    out[2] = (uint8_t)(n >> 8);
    out[5] = data_type;
    out[6] = seq;
    for (i = 0; i < ilen; i++)
        out[7u + i] = inner[i];
    for (i = 5u; i < n; i++)
        sum += out[i];
    out[3] = (uint8_t)(sum & 0xFFu);
    out[4] = (uint8_t)((sum >> 8) & 0xFFu);
    return n;
}

/* Caller has checked the outer length against the actual DMA buffer. */
static int rc_valid_request(const uint8_t *frame, uint32_t len) {
    if (len < 20u) return 0;
    const uint8_t *d = frame + 7;
    uint32_t n = len - 7u;
    uint16_t sum = 0;
    for (uint32_t i = 5; i < len; ++i) sum += frame[i];
    return sum == (uint16_t)(frame[3] | frame[4] << 8) &&
           d[0] == 0x55u && (d[2] >> 2) == 1u &&
           (d[1] | ((uint32_t)(d[2] & 3u) << 8)) == n &&
           rc_crc8(d, 3) == d[3] && !(d[8] & 0x80u) &&
           rc_crc16(d, n - 2) == (uint16_t)(d[n-2] | d[n-1] << 8);
}

/* ---- 0x69 management frame (8-bit checksum) ----------------------------- */
/* cmd_id=2 device-status frame, 49 bytes, built from a captured stock template
 * (a real connected frame off the SPI; carries no serial/keys). Per transaction
 * we set byte[6]=seq, byte[0x0b]=rc_sta (2=connected, the field
 * gfsk_dev_mgr_update_dev reads), and recompute the 8-bit checksum at byte[3]
 * over bytes[4..end]. rssi/freq/counters keep the template's steady values so
 * the UI shows a stable link. Returns 49. */
static uint32_t rc_build_status69(uint8_t *out, uint8_t seq, uint8_t rc_sta,
                                  uint8_t rssi_abs, uint8_t quality) {
    static const uint8_t T[49] = {
        0x69,0xb1,0x65,0x00,0x02,0x00,0x00,0x00,0x01,0x20,0x7f,0x02,0x64,0x00,0x64,0x00,
        0x03,0x68,0x09,0x05,0x00,0x00,0x00,0x00,0x01,0x4a,0x00,0x28,0x46,0x00,0x27,0x08,
        0x00,0x28,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
    };
    uint32_t i;
    uint8_t c = 0;

    for (i = 0; i < 49u; i++) out[i] = T[i];
    out[6] = seq;
    out[0x09u] = rssi_abs;
    out[0x0Bu] = rc_sta;
    out[0x0Cu] = 100u;
    out[0x0Du] = 0u;
    out[0x0Eu] = quality <= 100u ? quality : 100u;
    out[0x0Fu] = 0u;
    out[3] = 0;
    for (i = 4u; i < 49u; i++) c = (uint8_t)(c + out[i]);
    out[3] = c;
    return 49u;
}

/* cmd_id=1 version reply, 12 bytes: reports a non-zero version (01.00.00.01,
 * strictly below stock 48.00.00.84) so DJI Assistant 2 sees module 1403 as
 * online and refreshes it cleanly back to stock firmware. */
static uint32_t rc_build_ver69(uint8_t *out, uint8_t seq,
                               uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3) {
    uint8_t c = 0;
    out[0] = 0x69u;
    out[1] = 0x80u | 12u;
    out[2] = 0x65u;
    out[4] = 0x01u;
    out[5] = 0x00u;
    out[6] = seq;
    out[7] = 0x00u;
    out[8] = b0;
    out[9] = b1;
    out[10] = b2;
    out[11] = b3;
    for (uint32_t i = 4u; i < 12u; i++) c = (uint8_t)(c + out[i]);
    out[3] = c;
    return 12u;
}

/* cmd_id=7 WL_CMD_FW_ENTRY ACK, 9 bytes: byte[8]=0x00 confirms DFU entry to
 * gfsk_upgrade_proxy before the chip resets into the Nordic DFU bootloader. */
static uint32_t rc_build_fw_entry_ack69(uint8_t *out, uint8_t seq) {
    uint8_t c = 0;
    out[0] = 0x69u;
    out[1] = 0x80u | 9u;
    out[2] = 0x65u;
    out[4] = 0x07u;
    out[5] = 0x00u;
    out[6] = seq;
    out[7] = 0x00u;
    out[8] = 0x00u;
    for (uint32_t i = 4u; i < 9u; i++) c = (uint8_t)(c + out[i]);
    out[3] = c;
    return 9u;
}

#endif /* RC_PROTO_H */
