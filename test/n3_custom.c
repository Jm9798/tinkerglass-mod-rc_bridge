/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host-only test. Execute this binary as the UI worker's sibling rc_flash
 * with the real N3 image and a mock in place of the radio connection. */
#if !defined(TG_HOST) || !defined(RC_N3_CUSTOM) || defined(NDEBUG)
#error "This test needs host mode, N3 and assertions"
#endif
#include <assert.h>
#include <unistd.h>
#include "jobs.h"
#define usleep(n) ((void)0)
#include "../firmware/flasher/flash_client.h"
#define open_diag() (getenv("MOCK_BUSY") ? RC_DIAG_BUSY : RC_DIAG_OK)
#define main flash_main
#include "../n3/custom_flash.c"
#undef main
#undef open_diag
#undef usleep

static unsigned blocks, offset, requests, done, private_dfu;
static const char *radio;
static uint8_t stock_image[87512];
static char marker[TGC_PATH_MAX];

static int mock(void *client, duss_msg_t *m, uint32_t timeout, void *out, uint32_t *len) {
    (void)timeout;
    assert(!client && radio);
    duss_msg_t *r = out;
    r->len = 1;
    if (m->msg_id == RC_DUSS_ID(RC_CMD_SET, RC_CID_PROBE)) {
        assert(m->dst_host == 0x0600 && !m->len);
        if (strcmp(radio, "custom") && strcmp(radio, "g3-custom")) return -1;
        const char *name = !strcmp(radio, "custom") ? RC_PROBE_REPLY : "RCBR/2.5";
        r->len = strlen(name);
        memcpy(r->data, name, r->len);
    } else if (m->msg_id == 1) {
        assert(m->dst_host == GFSK && !m->len);
        if (!strcmp(radio, "silent")) return -1;
        r->len = 31;
        memcpy(r->data + 2, !strcmp(radio, "g3") ? "zv902 gfsk v00" : "zv300 gfsk v00", 15);
        memcpy(r->data + 22, !strcmp(radio, "management") ? "\x03\0\0\x01" : "\x2f\x07\0\x30", 4);
        if (!strcmp(radio, "older")) --r->data[22];
    } else {
        /* No command that changes the radio before recording the attempt. */
        assert(tgc_exists(marker));
        bool custom = !strcmp(radio, "custom");
        bool restore = custom || !strcmp(radio, "management");
        assert(restore || !strcmp(radio, "stock"));
        const uint8_t *image = restore ? stock_image : n3_image;
        uint32_t size = restore ? sizeof stock_image : sizeof n3_image;
        if (m->msg_id != RC_DUSS_ID(RC_CMD_SET, RC_CID_REFLASH))
            assert(m->dst_host == GFSK);
        switch (m->msg_id) {
        case RC_DUSS_ID(RC_CMD_SET, RC_CID_REFLASH):
            assert(custom && !requests && !private_dfu && m->dst_host == 0x0600);
            ++private_dfu;
            break;
        case 7:
            assert(private_dfu == custom && !requests);
            ++requests;
            break;
        case 12:
            assert(requests == 1);
            r->len = 6;
            r->data[2] = 1;
            break;
        case 8:
            assert(!memcmp(m->data + 1, &size, 4));
            r->len = 3;
            r->data[1] = 108;
            break;
        case 9: {
            uint16_t count;
            memcpy(&count, m->data + 5, 2);
            assert(!memcmp(m->data + 1, &blocks, 4) && m->len == count + 7u);
            assert(count > 0 && count <= 108 && offset + count <= size);
            assert(!memcmp(m->data + 7, image + offset, count));
            ++blocks;
            offset += count;
            break;
        }
        case 10: {
            char hex[33];
            rc_stock_fw_md5_hex(image, size, hex);
            assert(offset == size && blocks == (size + 107) / 108 && m->len == 17);
            for (int i = 0; i < 16; ++i) {
                unsigned v;
                assert(sscanf(hex + 2*i, "%2x", &v) == 1 && m->data[i+1] == v);
            }
            if (getenv("DROP_ACK")) return -1;
            ++done;
            break;
        }
        default: assert(0);
        }
    }
    *len = r->len;
    return 0;
}

static rc_job job;
static void check(rc_job_kind kind, rc_verification expected) {
    assert(rc_job_start(&job, kind));
    assert(rc_job_wait(&job) == kind);
    assert(job.diag == RC_DIAG_OK && job.verification == expected);
}

int main(int argc, char **argv) {
    assert(getenv("TG_ROOT") && getenv("TG_ROOT")[0]);
    tgc_join(marker, sizeof marker, TG_PATH_DATA, "rc_bridge/firmware.pending");
    if (argc > 1) {
        radio = getenv("MOCK_N3");
        api.send = mock;
        if (!strcmp(argv[1], "--restore")) {
            FILE *f = fopen(getenv("N3_RAW"), "rb");
            assert(f && fread(stock_image, 1, sizeof stock_image, f) == sizeof stock_image);
            fclose(f);
        }
        int result = flash_main(argc, argv);
        if (strcmp(argv[1], "--probe") && result == 0)
            assert(done == 1 && requests == 1);
        return result;
    }

    char boot[TGC_PATH_MAX], dir[TGC_PATH_MAX], cache[TGC_PATH_MAX];
    tgc_path(boot, sizeof boot, "/proc/sys/kernel/random/boot_id");
    tgc_path(dir, sizeof dir, "/proc/sys/kernel/random");
    tgc_join(cache, sizeof cache, TG_PATH_DATA, "rc_bridge/stock_1403_zv300.fw.sig");
    assert(!tgc_mkdirs(dir, 0700) && !tgc_write_str(boot, "first\n"));
    assert(!setenv("MOCK_N3", "stock", 1));
    assert(!setenv("RC_TEST_DEVICE_PROP", "e3t_zv902", 1));
    check(JOB_FW_INSTALL, RC_TRANSFER_FAILED);
    assert(!setenv("RC_TEST_DEVICE_PROP", "e3t_zv300", 1));
    check(JOB_FW_PROBE, RC_VERIFY_NONE);
    assert(job.fw_stock && !strcmp(job.fw_version, N3_TARGET));
    check(JOB_FW_INSTALL, RC_TRANSFER_FAILED); /* No cache. */
    assert(!tgc_exists(marker));
    rc_stock_fw_info backup;
    assert(rc_stock_fw_find(&backup, true) && backup.cache_verified);
    assert(!tgc_write_str(cache, "corrupted"));
    check(JOB_FW_INSTALL, RC_TRANSFER_FAILED);
    assert(rc_stock_fw_find(&backup, true) && backup.cache_verified);
    const char *invalid[] = {"g3", "g3-custom", "silent", "older", "management"};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        assert(!setenv("MOCK_N3", invalid[i], 1));
        check(JOB_FW_INSTALL, RC_TRANSFER_FAILED);
        check(JOB_FW_RESTORE, RC_TRANSFER_FAILED);
        assert(!tgc_exists(marker));
    }
    assert(!setenv("MOCK_N3", "stock", 1));
    assert(!setenv("MOCK_BUSY", "1", 1));
    assert(rc_n3_transfer(false) == RC_DIAG_BUSY && !tgc_exists(marker));
    unsetenv("MOCK_BUSY");
    check(JOB_FW_INSTALL, RC_VERIFY_REBOOT);
    assert(tgc_exists(marker));
    assert(!setenv("MOCK_N3", "custom", 1));
    check(JOB_FW_CHECK, RC_VERIFY_REBOOT);
    check(JOB_FW_RESTORE, RC_TRANSFER_FAILED);
    assert(!tgc_write_str(boot, "second\n"));
    check(JOB_FW_CHECK, RC_VERIFY_CONFIRMED);
    assert(job.ok && !strcmp(job.fw_version, RC_PROBE_REPLY) && !tgc_exists(marker));
    check(JOB_FW_INSTALL, RC_TRANSFER_FAILED); /* No custom-to-custom install. */
    check(JOB_FW_RESTORE, RC_VERIFY_REBOOT);
    assert(!tgc_write_str(boot, "third\n"));
    assert(!setenv("MOCK_N3", "stock", 1));
    check(JOB_FW_PROBE, RC_VERIFY_CONFIRMED);
    assert(job.fw_stock && !tgc_exists(marker));

    /* Exact management reply can recover a pending custom transfer after
     * reboot if the private probe route does not work. Never enable sticks. */
    check(JOB_FW_INSTALL, RC_VERIFY_REBOOT);
    assert(!tgc_write_str(boot, "fourth\n"));
    assert(!setenv("MOCK_N3", "silent", 1));
    check(JOB_FW_RESTORE, RC_TRANSFER_FAILED);
    assert(!setenv("MOCK_N3", "management", 1));
    check(JOB_FW_CHECK, RC_VERIFY_NO_REPLY);
    assert(!job.ok && !strcmp(job.expected_version, RC_PROBE_REPLY));
    check(JOB_FW_RESTORE, RC_VERIFY_REBOOT);
    assert(!tgc_write_str(boot, "fifth\n"));
    assert(!setenv("MOCK_N3", "stock", 1));
    check(JOB_FW_PROBE, RC_VERIFY_CONFIRMED);
    assert(!setenv("DROP_ACK", "1", 1));
    check(JOB_FW_INSTALL, RC_VERIFY_INCOMPLETE);
    assert(!tgc_write_str(boot, "sixth\n"));
    check(JOB_FW_PROBE, RC_VERIFY_INCOMPLETE);
    check(JOB_FW_INSTALL, RC_TRANSFER_FAILED);
    assert(tgc_exists(marker));
    puts("N3 custom mock install, reboot, exact probe, stock recovery, lost ACK and guards OK");
}
