// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bionic helper for the stock Piano Goodix fingerprint HAL.
 *
 * This process is intentionally separate from the glibc OpenKylin daemon.
 * Its unix socket is root-only. It uses the Android 2.1 fingerprint device ABI
 * already verified by tests/piano-goodix-hal.c. No operation reports success
 * without the corresponding HAL notification.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define HAL_PATH "/opt/andsim/fingerprint.goodix.so"
#define SOCKET_PATH "/run/piano-fingerprint/goodix.sock"
#define TEMPLATE_ROOT "/var/lib/piano-fingerprint/templates"
#define MODULE_TAG UINT32_C(0x48574d54)
#define DEVICE_TAG UINT32_C(0x48574454)
#define PIANO_API UINT16_C(0x0201)
#define WAIT_SECONDS 45

struct hw_module;
struct hw_device {
    uint32_t tag;
    uint32_t version;
    const struct hw_module *module;
    uint64_t reserved[12];
    int (*close)(struct hw_device *);
};

struct module_methods {
    int (*open)(const struct hw_module *, const char *, struct hw_device **);
};

struct hw_module {
    uint32_t tag;
    uint16_t api;
    uint16_t hal_api;
    const char *id;
    const char *name;
    const char *author;
    const struct module_methods *methods;
    void *dso;
    uint64_t reserved[25];
};

enum fingerprint_msg_type {
    FINGERPRINT_ERROR = -1,
    FINGERPRINT_ACQUIRED = 1,
    FINGERPRINT_TEMPLATE_ENROLLING = 3,
    FINGERPRINT_TEMPLATE_REMOVED = 4,
    FINGERPRINT_AUTHENTICATED = 5,
    FINGERPRINT_TEMPLATE_ENUMERATING = 6,
};

enum fingerprint_error {
    FINGERPRINT_ERROR_HW_UNAVAILABLE = 1,
    FINGERPRINT_ERROR_UNABLE_TO_PROCESS = 2,
    FINGERPRINT_ERROR_TIMEOUT = 3,
    FINGERPRINT_ERROR_NO_SPACE = 4,
    FINGERPRINT_ERROR_CANCELED = 5,
    FINGERPRINT_ERROR_UNABLE_TO_REMOVE = 6,
    FINGERPRINT_ERROR_LOCKOUT = 7,
};

struct fingerprint_finger_id {
    uint32_t gid;
    uint32_t fid;
};

struct fingerprint_msg {
    enum fingerprint_msg_type type;
    union {
        enum fingerprint_error error;
        struct {
            struct fingerprint_finger_id finger;
            uint32_t samples_remaining;
            uint64_t msg;
        } enroll;
        struct {
            struct fingerprint_finger_id finger;
            uint32_t remaining_templates;
        } enumerated;
        struct {
            struct fingerprint_finger_id finger;
            uint32_t remaining_templates;
        } removed;
        struct {
            int acquired_info;
        } acquired;
        struct {
            struct fingerprint_finger_id finger;
            unsigned char hat[72];
        } authenticated;
    } data;
};

typedef void (*fingerprint_notify_t)(const struct fingerprint_msg *);

struct fingerprint_device {
    struct hw_device common;
    fingerprint_notify_t notify;
    int (*set_notify)(struct fingerprint_device *, fingerprint_notify_t);
    uint64_t (*pre_enroll)(struct fingerprint_device *);
    int (*enroll)(struct fingerprint_device *, const void *hat,
                  uint32_t gid, uint32_t timeout_sec);
    int (*post_enroll)(struct fingerprint_device *);
    uint64_t (*get_authenticator_id)(struct fingerprint_device *);
    int (*cancel)(struct fingerprint_device *);
    int (*enumerate)(struct fingerprint_device *);
    int (*remove)(struct fingerprint_device *, uint32_t gid, uint32_t fid);
    int (*set_active_group)(struct fingerprint_device *, uint32_t gid,
                            const char *store_path);
    int (*authenticate)(struct fingerprint_device *, uint64_t operation_id,
                        uint32_t gid);
    void *reserved[4];
};

_Static_assert(sizeof(struct hw_module) == 248, "unexpected vendor module ABI");
_Static_assert(offsetof(struct hw_device, close) == 112, "unexpected hw_device ABI");
_Static_assert(offsetof(struct fingerprint_device, set_notify) == 128,
               "unexpected fingerprint_device ABI");

enum event_kind {
    EVENT_NONE,
    EVENT_ENROLL_DONE,
    EVENT_AUTH_OK,
    EVENT_REMOVED,
    EVENT_ERROR,
};

struct helper {
    void *lib;
    const struct hw_module *module;
    struct fingerprint_device *dev;
    pthread_mutex_t lock;
    pthread_mutex_t op_lock;
    pthread_cond_t cond;
    enum event_kind event;
    int error;
    int authenticated;
    int cancel_requested;
};

static struct helper hel;

static int executable_pointer(const void *ptr)
{
    FILE *fp;
    char line[512];
    uintptr_t p = (uintptr_t)ptr;

    if (!ptr)
        return 0;
    fp = fopen("/proc/self/maps", "re");
    if (!fp)
        return 0;
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long start, end;
        char perms[5];

        if (sscanf(line, "%llx-%llx %4s", &start, &end, perms) != 3)
            continue;
        if (p >= start && p < end && perms[2] == 'x') {
            fclose(fp);
            return 1;
        }
    }
    fclose(fp);
    return 0;
}

static void set_event(enum event_kind kind, int value)
{
    pthread_mutex_lock(&hel.lock);
    hel.event = kind;
    hel.error = value;
    pthread_cond_broadcast(&hel.cond);
    pthread_mutex_unlock(&hel.lock);
}

static void notify_callback(const struct fingerprint_msg *msg)
{
    if (!msg)
        return;
    switch (msg->type) {
    case FINGERPRINT_TEMPLATE_ENROLLING:
        if (msg->data.enroll.samples_remaining == 0)
            set_event(EVENT_ENROLL_DONE, 0);
        break;
    case FINGERPRINT_AUTHENTICATED:
        pthread_mutex_lock(&hel.lock);
        hel.authenticated = (int)msg->data.authenticated.finger.fid;
        pthread_mutex_unlock(&hel.lock);
        set_event(EVENT_AUTH_OK, 0);
        break;
    case FINGERPRINT_TEMPLATE_REMOVED:
        if (msg->data.removed.remaining_templates == 0)
            set_event(EVENT_REMOVED, 0);
        break;
    case FINGERPRINT_ERROR:
        set_event(EVENT_ERROR, msg->data.error);
        break;
    default:
        break;
    }
}

static int wait_event(enum event_kind wanted, int *value, int seconds)
{
    struct timespec until;
    int ret = 0;

    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += seconds;
    pthread_mutex_lock(&hel.lock);
    while (hel.event != wanted) {
        if (hel.event == EVENT_ERROR) {
            ret = -EIO;
            if (value)
                *value = hel.error;
            break;
        }
        if (pthread_cond_timedwait(&hel.cond, &hel.lock, &until) == ETIMEDOUT) {
            ret = -ETIMEDOUT;
            break;
        }
    }
    hel.event = EVENT_NONE;
    pthread_mutex_unlock(&hel.lock);
    return ret;
}

static void reset_event(void)
{
    pthread_mutex_lock(&hel.lock);
    hel.event = EVENT_NONE;
    hel.error = 0;
    hel.authenticated = -1;
    hel.cancel_requested = 0;
    pthread_mutex_unlock(&hel.lock);
}

static int mkdir_p(const char *path)
{
    char *copy = strdup(path);
    char *p;
    int ret = 0;

    if (!copy)
        return -ENOMEM;
    for (p = copy + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(copy, 0700) && errno != EEXIST) {
            ret = -errno;
            goto out;
        }
        *p = '/';
    }
    if (mkdir(copy, 0700) && errno != EEXIST)
        ret = -errno;
out:
    free(copy);
    return ret;
}

static int open_device(void)
{
    struct hw_device *base = NULL;
    int ret;

    if (hel.dev)
        return 0;
    if (!hel.lib) {
        hel.lib = dlopen(HAL_PATH, RTLD_NOW | RTLD_LOCAL);
        if (!hel.lib)
            return -ENOENT;
        hel.module = dlsym(hel.lib, "HMI");
    }
    if (!hel.module || hel.module->tag != MODULE_TAG ||
        hel.module->api != PIANO_API || !hel.module->id ||
        strcmp(hel.module->id, "fingerprint") || !hel.module->author ||
        strcmp(hel.module->author, "Goodix") || !hel.module->methods ||
        !hel.module->methods->open)
        return -EPROTO;
    ret = hel.module->methods->open(hel.module, hel.module->id, &base);
    if (ret || !base)
        return ret ? ret : -EIO;
    if (base->tag != DEVICE_TAG || base->version != PIANO_API ||
        base->module != hel.module || !executable_pointer((void *)base->close)) {
        base->close(base);
        return -EPROTO;
    }
    hel.dev = (struct fingerprint_device *)base;
    if (!executable_pointer((void *)hel.dev->set_notify) ||
        !executable_pointer((void *)hel.dev->pre_enroll) ||
        !executable_pointer((void *)hel.dev->enroll) ||
        !executable_pointer((void *)hel.dev->post_enroll) ||
        !executable_pointer((void *)hel.dev->cancel) ||
        !executable_pointer((void *)hel.dev->remove) ||
        !executable_pointer((void *)hel.dev->set_active_group) ||
        !executable_pointer((void *)hel.dev->authenticate)) {
        hel.dev->common.close(&hel.dev->common);
        hel.dev = NULL;
        return -EPROTO;
    }
    hel.dev->set_notify(hel.dev, notify_callback);
    return 0;
}

static void close_device(void)
{
    if (!hel.dev)
        return;
    if (hel.dev->cancel)
        hel.dev->cancel(hel.dev);
    hel.dev->common.close(&hel.dev->common);
    hel.dev = NULL;
}

static int group_path(int uid, int idx, char *path, size_t size)
{
    int n = snprintf(path, size, "%s/%d/%d", TEMPLATE_ROOT, uid, idx);

    if (n < 0 || (size_t)n >= size)
        return -ENAMETOOLONG;
    return mkdir_p(path);
}

static int select_group(int uid, int idx, char *path, size_t size)
{
    int ret = group_path(uid, idx, path, size);

    if (ret)
        return ret;
    ret = hel.dev->set_active_group(hel.dev, (uint32_t)uid, path);
    return ret < 0 ? ret : 0;
}

static int do_enroll(int uid, int idx)
{
    char path[256];
    int ret;

    if (open_device())
        return -ENODEV;
    ret = select_group(uid, idx, path, sizeof(path));
    if (ret)
        return ret;
    reset_event();
    (void)hel.dev->pre_enroll(hel.dev);
    ret = hel.dev->enroll(hel.dev, NULL, (uint32_t)uid, WAIT_SECONDS);
    if (ret < 0)
        return ret;
    ret = wait_event(EVENT_ENROLL_DONE, NULL, WAIT_SECONDS);
    if (!ret)
        hel.dev->post_enroll(hel.dev);
    return ret;
}

static int do_verify(int uid, int idx)
{
    static uint64_t operation;
    char path[256];
    int ret;

    if (open_device())
        return -ENODEV;
    ret = select_group(uid, idx, path, sizeof(path));
    if (ret)
        return ret;
    reset_event();
    ret = hel.dev->authenticate(hel.dev, ++operation, (uint32_t)uid);
    if (ret < 0)
        return ret;
    ret = wait_event(EVENT_AUTH_OK, NULL, WAIT_SECONDS);
    if (!ret)
        return 0;
    pthread_mutex_lock(&hel.lock);
    if (hel.cancel_requested)
        ret = -ECANCELED;
    else if (hel.error == FINGERPRINT_ERROR_TIMEOUT)
        ret = 1;
    pthread_mutex_unlock(&hel.lock);
    return ret;
}

static int do_identify(int uid, int start, int end, int *matched)
{
    int idx;

    for (idx = start; idx <= end; idx++) {
        int ret = do_verify(uid, idx);

        if (!ret) {
            *matched = idx;
            return 0;
        }
        if (ret < 0)
            return ret;
    }
    return 1;
}

static int do_remove(int uid, int start, int end)
{
    char path[256];
    int idx;

    if (open_device())
        return -ENODEV;
    for (idx = start; idx <= end; idx++) {
        if (group_path(uid, idx, path, sizeof(path)))
            continue;
        if (hel.dev->set_active_group(hel.dev, (uint32_t)uid, path) < 0)
            continue;
        reset_event();
        hel.dev->remove(hel.dev, (uint32_t)uid, 0);
        wait_event(EVENT_REMOVED, NULL, 5);
        rmdir(path);
    }
    return 0;
}

static int do_stop(int timeout_ms)
{
    int ret;

    if (!hel.dev)
        return -ENODEV;
    pthread_mutex_lock(&hel.lock);
    hel.cancel_requested = 1;
    pthread_mutex_unlock(&hel.lock);
    ret = hel.dev->cancel(hel.dev);
    if (ret < 0)
        return ret;
    if (timeout_ms > 0)
        usleep((useconds_t)timeout_ms * 1000);
    return 0;
}

static void write_reply(int fd, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int len;

    va_start(ap, fmt);
    len = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (len > 0)
        (void)write(fd, buf, (size_t)len);
}

struct client_arg {
    int fd;
};

static void *client_thread(void *opaque)
{
    struct client_arg *arg = opaque;
    FILE *in = fdopen(arg->fd, "re");
    char line[384];
    char cmd[32];
    int a1 = 0, a2 = 0, a3 = 0;
    int value = 0;
    int ret;

    if (!in)
        goto out_fd;
    if (!fgets(line, sizeof(line), in)) {
        fclose(in);
        goto out;
    }
    if (sscanf(line, "%31s %d %d %d", cmd, &a1, &a2, &a3) < 1) {
        write_reply(arg->fd, "ERR %d\n", EINVAL);
        fclose(in);
        goto out;
    }
    if (!strcmp(cmd, "PING")) {
        pthread_mutex_lock(&hel.op_lock);
        ret = open_device();
        pthread_mutex_unlock(&hel.op_lock);
        write_reply(arg->fd, "V %d\n", ret ? 0 : 1);
    } else if (!strcmp(cmd, "OPEN")) {
        pthread_mutex_lock(&hel.op_lock);
        ret = open_device();
        pthread_mutex_unlock(&hel.op_lock);
        write_reply(arg->fd, ret ? "ERR %d\n" : "OK\n", ret ? -ret : 0);
    } else if (!strcmp(cmd, "CLOSE")) {
        pthread_mutex_lock(&hel.op_lock);
        close_device();
        pthread_mutex_unlock(&hel.op_lock);
        write_reply(arg->fd, "OK\n");
    } else if (!strcmp(cmd, "ENROLL")) {
        pthread_mutex_lock(&hel.op_lock);
        ret = do_enroll(a1, a2);
        pthread_mutex_unlock(&hel.op_lock);
        write_reply(arg->fd, ret ? "ERR %d\n" : "OK\n", ret ? -ret : 0);
    } else if (!strcmp(cmd, "VERIFY")) {
        pthread_mutex_lock(&hel.op_lock);
        ret = do_verify(a1, a2);
        pthread_mutex_unlock(&hel.op_lock);
        if (!ret)
            write_reply(arg->fd, "V 0\n");
        else if (ret == 1)
            write_reply(arg->fd, "V 1\n");
        else
            write_reply(arg->fd, "ERR %d\n", -ret);
    } else if (!strcmp(cmd, "IDENTIFY")) {
        pthread_mutex_lock(&hel.op_lock);
        ret = do_identify(a1, a2, a3, &value);
        pthread_mutex_unlock(&hel.op_lock);
        if (!ret)
            write_reply(arg->fd, "V %d\n", value);
        else if (ret == 1)
            write_reply(arg->fd, "V -1\n");
        else
            write_reply(arg->fd, "ERR %d\n", -ret);
    } else if (!strcmp(cmd, "STOP")) {
        ret = do_stop(a1);
        write_reply(arg->fd, ret ? "ERR %d\n" : "OK\n", ret ? -ret : 0);
    } else if (!strcmp(cmd, "REMOVE")) {
        pthread_mutex_lock(&hel.op_lock);
        ret = do_remove(a1, a2, a3);
        pthread_mutex_unlock(&hel.op_lock);
        write_reply(arg->fd, ret ? "ERR %d\n" : "OK\n", ret ? -ret : 0);
    } else if (!strcmp(cmd, "CAPTURE")) {
        write_reply(arg->fd, "ERR %d\n", ENOSYS);
    } else {
        write_reply(arg->fd, "ERR %d\n", EINVAL);
    }
    fclose(in);
out:
    free(arg);
    return NULL;
out_fd:
    close(arg->fd);
    free(arg);
    return NULL;
}

static int run_server(void)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    int fd;
    int ret;

    ret = mkdir_p("/run/piano-fingerprint");
    if (ret)
        return ret;
    unlink(SOCKET_PATH);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;
    strcpy(addr.sun_path, SOCKET_PATH);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) ||
        chmod(SOCKET_PATH, 0600) || listen(fd, 8)) {
        ret = -errno;
        close(fd);
        unlink(SOCKET_PATH);
        return ret;
    }
    for (;;) {
        struct client_arg *arg;
        pthread_t thread;
        int cfd = accept4(fd, NULL, NULL, SOCK_CLOEXEC);

        if (cfd < 0)
            continue;
        arg = malloc(sizeof(*arg));
        if (!arg) {
            close(cfd);
            continue;
        }
        arg->fd = cfd;
        if (pthread_create(&thread, NULL, client_thread, arg)) {
            close(cfd);
            free(arg);
            continue;
        }
        pthread_detach(thread);
    }
}

int main(int argc, char **argv)
{
    int ret;

    (void)argc;
    (void)argv;
    signal(SIGPIPE, SIG_IGN);
    pthread_mutex_init(&hel.lock, NULL);
    pthread_mutex_init(&hel.op_lock, NULL);
    pthread_cond_init(&hel.cond, NULL);
    ret = run_server();
    close_device();
    if (hel.lib)
        dlclose(hel.lib);
    return ret ? 1 : 0;
}
