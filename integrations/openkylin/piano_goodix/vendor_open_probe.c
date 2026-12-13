// SPDX-License-Identifier: GPL-2.0-only
/*
 * One-shot Goodix vendor HAL open probe for piano/Kylin.
 *
 * This does not use the Android fingerprint module wrapper that calls the
 * crashing QCBOR TZCom path. It exports TZCom_getClientEnvObject from the
 * native shim in this executable, then loads the stock libgf_hal.so and calls
 * its public gf_hal_open/gf_hal_close entry points. No enrollment, template
 * enumeration, user selection, firmware replacement, or authentication is
 * performed.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define HAL_PATH "/opt/andsim/bionic/libgf_hal.so"
#define DEVICE_PATH "/dev/xiaomi-fp"
#define TRANSPORT_PATH "/dev/smcinvoke"
#define BIONIC_DIR "/opt/andsim/bionic"
#define ANDSIM_DIR "/opt/andsim"
#define EXPECTED_RELEASE "7.4.0-rc4-piano9"

struct gf_message {
    int32_t type;
    unsigned char data[256];
};

struct gf_device {
    void (*notify)(const struct gf_message *message);
    unsigned char reserved[504];
};

static volatile sig_atomic_t notification_count;

static void timeout_handler(int sig)
{
    (void)sig;
    _exit(124);
}

static void notify_cb(const struct gf_message *message)
{
    if (!message)
        return;
    ++notification_count;
    fprintf(stderr, "stage=vendor-notify type=%d count=%d\n",
            message->type, (int)notification_count);
}

static int trusted(const char *path, mode_t expected)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return 0;
    if ((st.st_mode & S_IFMT) != expected)
        return 0;
    if (st.st_uid != 0 || (st.st_mode & 0022))
        return 0;
    return 1;
}

static int preflight(void)
{
    char release[128] = {0};
    int fd = open("/proc/sys/kernel/osrelease", O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return -errno;
    n = read(fd, release, sizeof(release) - 1);
    close(fd);
    if (n <= 0)
        return -EIO;
    while (n > 0 && (release[n - 1] == '\n' || release[n - 1] == '\r'))
        release[--n] = 0;
    if (strcmp(release, EXPECTED_RELEASE) != 0) {
        fprintf(stderr, "stage=preflight unexpected-kernel\n");
        return -ENODEV;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "stage=preflight root-required\n");
        return -EACCES;
    }

    const char *ld = getenv("LD_LIBRARY_PATH");
    if (!ld || strcmp(ld, BIONIC_DIR ":" ANDSIM_DIR) != 0) {
        fprintf(stderr, "stage=preflight library-path mismatch\n");
        return -EINVAL;
    }
    if (!trusted(ANDSIM_DIR, S_IFDIR) ||
        !trusted(BIONIC_DIR, S_IFDIR) ||
        !trusted(HAL_PATH, S_IFREG) ||
        !trusted(BIONIC_DIR "/libminkdescriptor.so", S_IFREG) ||
        !trusted(BIONIC_DIR "/libgoodixhwfingerprint.so", S_IFREG) ||
        !trusted(BIONIC_DIR "/libc++.so", S_IFREG)) {
        fprintf(stderr, "stage=preflight unsafe-or-missing-vendor-file\n");
        return -EACCES;
    }
    if (!trusted(DEVICE_PATH, S_IFCHR) || !trusted(TRANSPORT_PATH, S_IFCHR)) {
        fprintf(stderr, "stage=preflight missing-or-unsafe-device-node\n");
        return -ENXIO;
    }
    if (access("/run/piano-fingerprint/goodix.sock", F_OK) == 0 ||
        access("/run/piano-fingerprint/goodix-v3.sock", F_OK) == 0) {
        fprintf(stderr, "stage=preflight existing-bridge-busy\n");
        return -EBUSY;
    }
    fprintf(stderr, "stage=preflight ready\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2 ||
        (strcmp(argv[1], "--preflight") && strcmp(argv[1], "--open-once"))) {
        fprintf(stderr, "usage: piano-gfhal-open --preflight|--open-once\n");
        return 64;
    }
    int rc = preflight();
    fprintf(stderr, "stage=preflight rc=%d\n", rc);
    if (rc || !strcmp(argv[1], "--preflight"))
        return rc ? 1 : 0;

    struct sigaction sa = {0};
    sa.sa_handler = timeout_handler;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGALRM, &sa, NULL) != 0)
        return 1;
    alarm(45);

    void *hal = dlopen(HAL_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!hal) {
        fprintf(stderr, "stage=dlopen-hal failed: %s\n", dlerror());
        return 2;
    }
    int (*vendor_open)(void *) = dlsym(hal, "gf_hal_open");
    int (*vendor_close)(void *) = dlsym(hal, "gf_hal_close");
    if (!vendor_open || !vendor_close) {
        fprintf(stderr, "stage=resolve-hal failed\n");
        dlclose(hal);
        return 3;
    }

    struct gf_device device;
    memset(&device, 0, sizeof(device));
    device.notify = notify_cb;
    fprintf(stderr, "stage=gf-hal-open begin\n");
    errno = 0;
    int open_rc = vendor_open(&device);
    int open_errno = errno;
    fprintf(stderr, "stage=gf-hal-open rc=%d errno_hint=%d notify=%d\n",
            open_rc, open_rc < 0 ? open_errno : 0, (int)notification_count);
    rc = open_rc;
    if (!open_rc) {
        usleep(100000);
        fprintf(stderr, "stage=gf-hal-close begin\n");
        int close_rc = vendor_close(&device);
        fprintf(stderr, "stage=gf-hal-close rc=%d notify=%d\n",
                close_rc, (int)notification_count);
        if (close_rc)
            rc = close_rc;
    }
    dlclose(hal);
    fprintf(stderr, "stage=done rc=%d biometric_validation=NOT_PERFORMED\n", rc);
    return rc ? 4 : 0;
}
