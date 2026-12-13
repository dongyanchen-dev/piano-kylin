// SPDX-License-Identifier: GPL-2.0-only
/*
 * Typed operations for the Bionic side of the bridge. Do not cast the
 * vendor's private dispatch table to AOSP fingerprint_device_t. The public
 * hardware header proves only open/close. Until a verified vendor binding
 * and a trusted authorization provider are available, build this translation
 * unit for ABI checks only. Do not start a socket or install a service.
 */
#define _GNU_SOURCE
#include "biometric_result.h"
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdbool.h>
#include <stddef.h>

struct vendor_ops {
    int (*probe)(void); /* 1 only when the complete HAL is ready */
    int (*open)(void);
    int (*close)(void);
    int (*next)(uint32_t uid, uint32_t start, struct enrollment *);
    int (*begin)(uint32_t uid, uint32_t index, uint64_t *challenge);
    /* The trusted provider owns the enrollment authorization and its
     * lifetime. Never construct it here or accept token bytes over RPC. */
    int (*authorized_enroll)(uint32_t uid, uint32_t index, uint64_t challenge,
                             uint64_t operation,
                             struct enrollment *created);
    int (*finish)(void);
    int (*store_new)(const struct enrollment *);
    int (*lookup)(uint32_t uid, uint32_t index, struct enrollment *);
    /* Authenticate one group. Return the authenticated operation ID from
     * the provider, not an ID copied from the request on receipt. */
    int (*authenticate)(uint32_t gid, uint64_t operation, struct observation *);
    int (*cancel)(uint64_t operation);
};

static int status(int result)
{
    return result > 0 ? -EPROTO : result;
}

bool piano_provider_ready(const struct vendor_ops *ops)
{
    return ops && ops->probe && ops->open && ops->close && ops->next &&
           ops->begin && ops->authorized_enroll && ops->finish &&
           ops->store_new && ops->lookup && ops->authenticate && ops->cancel;
}

int piano_enroll_account(const struct vendor_ops *ops, int uid, int index, uint64_t operation)
{
    if (uid < 0 || index < 0 || !operation)
        return -EINVAL;
    if (!piano_provider_ready(ops))
        return -ENODEV;
    struct enrollment record = {0};
    int rc = status(ops->lookup(uid, index, &record));
    if (rc != -ENOENT)
        return rc ? rc : -EEXIST;
    uint64_t challenge = 0;
    rc = status(ops->begin(uid, index, &challenge));
    if (rc)
        return rc;
    record = (struct enrollment){0};
    rc = challenge ? status(ops->authorized_enroll(uid, index, challenge, operation, &record)) : -EPROTO;
    int done = status(ops->finish());
    if (rc || done)
        return rc ? rc : done;
    if (!record.fid || record.uid != (uint32_t)uid || record.index != (uint32_t)index)
        return -EPROTO;
    /* Never delete a group on partial failure. */
    return status(ops->store_new(&record));
}

int piano_verify_account(const struct vendor_ops *ops, int uid, int index, uint64_t operation)
{
    if (uid < 0 || index < 0 || !operation)
        return -EINVAL;
    if (!piano_provider_ready(ops))
        return -ENODEV;
    struct enrollment record = {0};
    int rc = status(ops->lookup(uid, index, &record));
    if (rc)
        return rc;
    if (!record.fid || record.uid != (uint32_t)uid || record.index != (uint32_t)index)
        return -EPROTO;
    struct observation observed = {.status = -EIO};
    rc = status(ops->authenticate(record.gid, operation, &observed));
    if (rc)
        return rc;
    return verification_result(&record, uid, index, operation, &observed);
}

int piano_cancel_account(const struct vendor_ops *ops, uint64_t active)
{
    if (!active || !piano_provider_ready(ops))
        return -ENODEV;
    return status(ops->cancel(active));
}

/* One session per sensor, shared by accepted connections. The provider
 * owns the challenge, authenticated result and durable account binding.
 * An outstanding operation is cancellable from another connection. */
struct piano_session {
    pthread_mutex_t lock;
    const struct vendor_ops *ops;
    uint64_t serial, active;
    bool open, busy, cancelled;
};
#define PIANO_SESSION(provider) { .lock = PTHREAD_MUTEX_INITIALIZER, .ops = (provider) }

static int parse_number(const char **cursor, int *out, bool allow_end)
{
    const char *p = *cursor;
    if (*p++ != ' ')
        return -EINVAL;
    if (allow_end && !strcmp(p, "-1")) {
        *out = -1;
        *cursor = p + 2;
        return 0;
    }
    if (*p < '0' || *p > '9' || (*p == '0' && p[1] && p[1] != ' '))
        return -EINVAL;
    int value = 0;
    while (*p >= '0' && *p <= '9') {
        int digit = *p++ - '0';
        if (value > (INT_MAX - digit) / 10)
            return -EINVAL;
        value = 10 * value + digit;
    }
    *cursor = p;
    *out = value;
    return 0;
}

/* The caller holds lock. No command accepts a token, path or raw template. */
static int dispatch_locked(struct piano_session *s, const char *line, int *value)
{
    const struct vendor_ops *ops = s->ops;
    if (!piano_provider_ready(ops))
        return -ENODEV;
    if (!strncmp(line, "STOP ", 5)) {
        const char *p = line + 4;
        int timeout;
        if (parse_number(&p, &timeout, false) || *p)
            return -EINVAL;
        if (!s->active || s->cancelled)
            return -EALREADY;
        s->cancelled = true;
        /* cancel must signal the provider, never join the request worker */
        return piano_cancel_account(ops, s->active);
    }
    if (s->busy)
        return -EBUSY;
    if (!strcmp(line, "PING")) {
        int rc = ops->probe();
        if (rc < 0 || rc > 1)
            return rc < 0 ? rc : -EPROTO;
        *value = rc;
        return 0;
    }
    if (!strcmp(line, "OPEN")) {
        if (s->open)
            return -EBUSY;
        int rc = status(ops->open());
        s->open = !rc;
        return rc;
    }
    if (!s->open)
        return -ENODEV;
    if (!strcmp(line, "CLOSE")) {
        s->open = false;
        return status(ops->close());
    }

    bool next = !strncmp(line, "NEXT ", 5);
    bool enroll = !strncmp(line, "ENROLL ", 7);
    if (!next && !enroll && strncmp(line, "VERIFY ", 7))
        return -EOPNOTSUPP;
    const char *p = line + (next ? 4 : 6);
    int uid, slot, end = -1;
    if (parse_number(&p, &uid, false) || parse_number(&p, &slot, false) ||
        (next && parse_number(&p, &end, true)) || *p || (end >= 0 && end < slot))
        return -EINVAL;
    if (next) {
        struct enrollment record = {0};
        int rc = status(ops->next(uid, slot, &record));
        if (rc == -ENOENT) {
            *value = -1;
            return 0;
        }
        if (rc)
            return rc;
        if (!record.fid || record.uid != (uint32_t)uid || record.index < (uint32_t)slot ||
            record.index > 4095)
            return -EPROTO;
        *value = end >= 0 && record.index > (uint32_t)end ? -1 : (int)record.index;
        return 0;
    }
    if (slot > 4095 || s->serial == UINT64_MAX)
        return -ERANGE;
    uint64_t op = ++s->serial;
    s->active = op;
    s->busy = true;
    s->cancelled = false;
    pthread_mutex_unlock(&s->lock);
    int rc = enroll ? piano_enroll_account(ops, uid, slot, op)
                    : piano_verify_account(ops, uid, slot, op);
    pthread_mutex_lock(&s->lock);
    s->active = 0;
    s->busy = false;
    if (s->cancelled && !enroll)
        return -ECANCELED;
    if (!enroll && (rc == 0 || rc == 1)) {
        *value = rc;
        return 0;
    }
    return rc;
}

static int make_reply(struct piano_session *s, const char *line, char reply[64])
{
    int value = INT_MIN;
    pthread_mutex_lock(&s->lock);
    int rc = dispatch_locked(s, line, &value);
    pthread_mutex_unlock(&s->lock);
    if (rc)
        return snprintf(reply, 64, "ERR %d\n", rc < 0 && rc >= -4095 ? -rc : EIO);
    if (value == INT_MIN)
        return snprintf(reply, 64, "OK\n");
    return snprintf(reply, 64, "V %d\n", value);
}

/* Process exactly one request on a local root-only accepted connection.
 * Its owner closes the descriptor, including on protocol failure. */
int piano_serve_connection(struct piano_session *s, int fd)
{
    struct ucred peer = {0};
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) ||
        size != sizeof(peer) || peer.uid != 0)
        return -EACCES;
    struct timeval timeout = {.tv_sec = 2};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)))
        return -errno;
    char line[96], reply[64];
    for (size_t i = 0; i < sizeof(line); ++i) {
        if (recv(fd, line + i, 1, 0) != 1)
            return -EIO;
        if (line[i] == '\n') {
            line[i] = 0;
            int n = make_reply(s, line, reply);
            if (n < 1 || n >= 64)
                return -EPROTO;
            return send(fd, reply, (size_t)n, MSG_NOSIGNAL) == n ? 0 : -EIO;
        }
        if (line[i] < ' ' || line[i] > '~')
            return -EPROTO;
    }
    return -EMSGSIZE;
}
