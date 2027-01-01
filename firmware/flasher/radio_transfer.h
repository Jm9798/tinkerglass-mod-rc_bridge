// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef RC_RADIO_TRANSFER_H
#define RC_RADIO_TRANSFER_H

#include <unistd.h>
#include "duss_client.h"

static int cmd1(uint8_t id, const uint8_t *d, uint32_t len, uint16_t *block_size) {
    uint8_t buf[HDR+256],resp[HDR+1024]; uint32_t rl=sizeof resp;
    if (len > sizeof buf - HDR) return -1;
    duss_msg_t*m=(duss_msg_t*)buf; memset(buf,0,sizeof buf);
    m->msg_id=id; m->dst_host=GFSK; m->attrib=NEED_ACK|SEQ_ATTR; m->seq=g_seq++; m->len=len;
    if(len) memcpy(m->data,d,len);
    memset(resp,0,sizeof resp);
    uint32_t timeout_us = (id == 0x07 || id == 0x0c || id == 0x08) ? 5000000u : 2000000u;
    int r=api.send(g_cl,m,timeout_us,resp,&rl);
    if(r) return -1;
    duss_msg_t*rm=(duss_msg_t*)resp;
    if (!valid_reply(rm, rl, sizeof resp)) return id == 0x08 ? BAD_NEGOTIATION : -1;
    if (rm->data[0] != 0) return rm->data[0];
    /* Captured loader status payload: 00 10 01 00 00 00. */
    if (id == 0x0c && (rm->len < 6 || !(rm->data[2] & 1u))) return -1;
    if (id == 0x08) {
        /* V1 accept reply starts with status and a little-endian uint16 count.
         * A different count changes every subsequent sequence-to-offset mapping. */
        if (!block_size || rm->len < 3) return BAD_NEGOTIATION;
        uint16_t count = rm->data[1] | ((uint16_t)rm->data[2] << 8);
        if (!count || count > MAX_BLOCK) return BAD_NEGOTIATION;
        *block_size = count;
    }
    return 0;
}
static int cmd(uint8_t id, const uint8_t *data, uint32_t len, uint16_t *block_size) {
    for (int attempt = 0; attempt < 6; ++attempt) {
        int result = cmd1(id, data, len, block_size);
        if (result == BAD_NEGOTIATION) {
            fprintf(stderr, "Invalid 0x08 reply or unsupported block size (expected 1..%u)\n", MAX_BLOCK);
            return -1;
        }
        usleep(40000);
        if (result == 0) return 0;
    }
    fprintf(stderr, "No confirmation for stage 0x%02x\n", id);
    return -1;
}

static int transfer(const uint8_t *fw, uint32_t size, const uint8_t digest[16]) {
    uint8_t request[9] = {1}, status = 0, accept[13] = {0};
    memcpy(accept + 1, &size, sizeof size);
    accept[11] = 1;
    uint16_t block_size = 0;
    if (cmd(0x07, request, sizeof request, NULL) || cmd(0x0c, &status, 1, NULL) ||
        cmd(0x08, accept, sizeof accept, &block_size)) return 2;
    fprintf(stderr, "Negotiated %u-byte radio blocks\n", block_size);

    uint32_t seq = 0;
    for (uint32_t off = 0; off < size; ++seq) {
        uint16_t count = size - off > block_size ? block_size : (uint16_t)(size - off);
        uint8_t block[7 + MAX_BLOCK] = {0};
        memcpy(block + 1, &seq, sizeof seq);
        memcpy(block + 5, &count, sizeof count);
        memcpy(block + 7, fw + off, count);
        if (cmd(0x09, block, 7 + count, NULL)) {
            fprintf(stderr, "Unconfirmed block %u at offset %u\n", seq, off);
            return 2;
        }
        off += count;
    }
    uint8_t complete[17] = {0};
    memcpy(complete + 1, digest, 16);
    return cmd(0x0a, complete, sizeof complete, NULL) ? 2 : 0;
}

#endif
