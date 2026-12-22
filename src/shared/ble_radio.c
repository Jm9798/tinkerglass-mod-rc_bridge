/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ble_radio.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tg_rc_bridge_contract.h"
#include "tgc.h"

#ifdef __linux__
#include <sys/ioctl.h>
#include <sys/socket.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_HCI 1
#define HCIGETDEVINFO _IOR('H', 211, int)
#define HCI_UP 0

typedef struct {
    unsigned short dev_id;
    char name[8];
    unsigned char addr[6];
    unsigned int flags;
    unsigned char type;
    unsigned char features[8];
    unsigned int pkt_type, link_policy, link_mode;
    unsigned short acl_mtu, acl_pkts, sco_mtu, sco_pkts;
    unsigned int stat[10];
} hci_dev_info;

/* 0 missing, 1 present but down, 2 up, -1 inaccessible. */
static int hci_state(void) {
    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (fd < 0) return -1;
    hci_dev_info di = {.dev_id = 0};
    int rc = ioctl(fd, HCIGETDEVINFO, &di);
    int err = errno;
    close(fd);
    if (rc < 0) return err == ENODEV || err == ENXIO ? 0 : -1;
    return (di.flags & (1u << HCI_UP)) ? 2 : 1;
}

/* Tools never inherit the relay's real-time priority. */
static void normal_priority(void) {
    struct sched_param normal = {.sched_priority = 0};
    (void)sched_setscheduler(0, SCHED_OTHER, &normal);
}

static int run(const char *const argv[], int timeout_ms) {
    pid_t pid = fork();
    if (pid == 0) {
        normal_priority();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, STDIN_FILENO);
            dup2(nul, STDOUT_FILENO);
            dup2(nul, STDERR_FILENO);
            if (nul > STDERR_FILENO) close(nul);
        }
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (pid < 0) return -1;
    for (int waited = 0; waited < timeout_ms; waited += 20) {
        int status = 0;
        pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (got < 0 && errno != EINTR) return -1;
        usleep(20000);
    }
    kill(pid, SIGKILL);
    (void)waitpid(pid, NULL, 0);
    return -1;
}

static bool write_rfkill(char state) {
    DIR *dir = opendir(TG_BLUETOOTH_RFKILL_DIR);
    if (!dir) return false;
    bool found = false;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "rfkill", 6) != 0) continue;
        char path[256], type[32] = {0};
        snprintf(path, sizeof path, "%s/%s/type", TG_BLUETOOTH_RFKILL_DIR, entry->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, type, sizeof type - 1);
        close(fd);
        if (n <= 0 || strncmp(type, "bluetooth", 9) != 0) continue;
        snprintf(path, sizeof path, "%s/%s/state", TG_BLUETOOTH_RFKILL_DIR, entry->d_name);
        fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char value[2] = {state, '\n'};
        n = write(fd, value, sizeof value);
        close(fd);
        if (n == (ssize_t)sizeof value) found = true;
    }
    closedir(dir);
    return found;
}

static pid_t attach_pid;

/* hciattach for the Bluetooth tty, started by another RC Bridge process (the UI starts it,
 * the relay may be the one stopping Bluetooth). */
static pid_t find_attach(void) {
    DIR *dir = opendir("/proc");
    if (!dir) return 0;
    pid_t found = 0;
    struct dirent *e;
    while (!found && (e = readdir(dir))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        char path[64], cmd[256];
        snprintf(path, sizeof path, "/proc/%s/cmdline", e->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, cmd, sizeof cmd - 1);
        close(fd);
        if (n <= 0) continue;
        cmd[n] = '\0';
        if (strcmp(cmd, TG_BLUETOOTH_HCIATTACH) != 0) continue;   /* argv[0] */
        for (ssize_t i = 0; i < n; ++i)
            if (cmd[i] == '\0' && strcmp(cmd + i + 1, TG_BLUETOOTH_TTY) == 0) found = (pid_t)atoi(e->d_name);
    }
    closedir(dir);
    return found;
}

static void stop_attach(void) {
    if (attach_pid <= 0) {
        /* Not our child: signal it and give it a moment; init reaps it. */
        pid_t other = find_attach();
        if (other > 0) {
            kill(other, SIGTERM);
            for (int i = 0; i < 20 && kill(other, 0) == 0; ++i) usleep(20000);
            if (kill(other, 0) == 0) kill(other, SIGKILL);
        }
        return;
    }
    if (waitpid(attach_pid, NULL, WNOHANG) == 0) {
        kill(attach_pid, SIGTERM);
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (waitpid(attach_pid, NULL, WNOHANG) == attach_pid) {
                attach_pid = 0;
                return;
            }
            usleep(20000);
        }
        kill(attach_pid, SIGKILL);
        while (waitpid(attach_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    attach_pid = 0;
}

static pid_t attach(void) {
    pid_t pid = fork();
    if (pid == 0) {
        normal_priority();
        (void)setsid();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, STDIN_FILENO);
            dup2(nul, STDOUT_FILENO);
            dup2(nul, STDERR_FILENO);
            if (nul > STDERR_FILENO) close(nul);
        }
        const char *const argv[] = {TG_BLUETOOTH_HCIATTACH, "-n", "-s", "115200",
                                     TG_BLUETOOTH_TTY, "sprd", NULL};
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    return pid;
}

bool rc_ble_radio_prepare(void) {
    int state = hci_state();
    if (state < 0) {
        tgc_log('E', "rc_bridge", "Cannot inspect hci0 (Bluetooth socket permissions)");
        return false;
    }
    if (!state) {
        char module[128];
        snprintf(module, sizeof module, "/sys/module/%s", TG_BLUETOOTH_MODULE_NAME);
        if (access(module, F_OK) != 0) {
            const char *const insmod[] = {TG_BLUETOOTH_INSMOD, TG_BLUETOOTH_MODULE, NULL};
            if (run(insmod, 3000) != 0 && access(module, F_OK) != 0) {
                tgc_log('E', "rc_bridge", "Bluetooth module did not load");
                return false;
            }
        }
        if (!write_rfkill('1')) {
            tgc_log('E', "rc_bridge", "Cannot unblock Bluetooth before hciattach");
            return false;
        }
        attach_pid = attach();
        if (attach_pid < 0) return false;
        for (int waited = 0; waited < 8000 && !(state = hci_state()); waited += 50) {
            if (waitpid(attach_pid, NULL, WNOHANG) == attach_pid) {
                attach_pid = 0;
                break;
            }
            usleep(50000);
        }
        if (state <= 0) {
            stop_attach();
            tgc_log('E', "rc_bridge", "hciattach did not create hci0");
            return false;
        }
    }
    /* hciattach registers a separate rfkill switch for hci0. */
    if (!write_rfkill('1')) {
        tgc_log('E', "rc_bridge", "Cannot unblock Bluetooth rfkill");
        return false;
    }
    /*
     * Power the adapter through mgmt, not the legacy HCIDEVUP ioctl (hciconfig up): only a
     * mgmt power-on registers the kernel's SMP layer. Without it the kernel ignores the
     * controller's Security Request, and an ELRS joystick (ESP32-BLE-Gamepad) sends no
     * reports until its link is encrypted: 20-30 s of silence after connecting. Bondable
     * lets the kernel accept its bonding Just Works pairing. Seen on hardware: first report
     * 15 ms after connecting instead of 30 s.
     */
    const char *const off[] = {TG_BLUETOOTH_BTMGMT, "power", "off", NULL};
    const char *const le[] = {TG_BLUETOOTH_BTMGMT, "le", "on", NULL};
    const char *const bond[] = {TG_BLUETOOTH_BTMGMT, "bondable", "on", NULL};
    const char *const on[] = {TG_BLUETOOTH_BTMGMT, "power", "on", NULL};
    if (hci_state() == 2) (void)run(off, 3000);
    bool mgmt_ok = run(le, 3000) == 0 && run(bond, 3000) == 0 && run(on, 5000) == 0;
    state = hci_state();
    if (mgmt_ok && state == 2) return true;

    tgc_log('W', "rc_bridge", "mgmt power-on failed; legacy hci0 up (controller pairing unavailable)");
    if (state == 1) {
        const char *const up[] = {TG_BLUETOOTH_HCICONFIG, "hci0", "up", NULL};
        int result = run(up, 5000);
        state = hci_state();
        if (state != 2) tgc_log('E', "rc_bridge", "hci0 up command returned %d", result);
    }
    if (state != 2) {
        tgc_log('E', "rc_bridge", "Cannot bring hci0 up");
        return false;
    }
    if (run(le, 3000) != 0) {
        tgc_log('E', "rc_bridge", "Cannot enable Bluetooth LE");
        return false;
    }
    return true;
}

int rc_ble_radio_state(void) { return hci_state(); }

void rc_ble_radio_stop(void) {
    if (hci_state() > 0) {
        const char *const le[] = {TG_BLUETOOTH_BTMGMT, "le", "off", NULL};
        const char *const down[] = {TG_BLUETOOTH_HCICONFIG, "hci0", "down", NULL};
        (void)run(le, 3000);
        (void)run(down, 3000);
    }
    if (!write_rfkill('0'))
        tgc_log('W', "rc_bridge", "Cannot block Bluetooth rfkill");
    stop_attach();
}
#else
bool rc_ble_radio_prepare(void) { return false; }
void rc_ble_radio_stop(void) {}
int rc_ble_radio_state(void) { return -1; }
#endif
