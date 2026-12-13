// SPDX-License-Identifier: GPL-2.0-only
/*
 * Typed operations for the Bionic side of the bridge. Do not cast the
 * vendor's private dispatch table to AOSP fingerprint_device_t. The public
 * hardware header proves only open/close. Until a verified vendor binding
 * and a trusted authorization provider are available, build this translation
 * unit for ABI checks only. Do not start a socket or install a service.
 */
#include "biometric_result.h"
#include <stdbool.h>
#include <stddef.h>

struct vendor_ops {
    int (*begin)(uint32_t uid, uint32_t index, uint64_t *challenge);
    /* The trusted provider owns the enrollment authorization and its
     * lifetime. Never construct it here or accept token bytes over RPC. */
    int (*authorized_enroll)(uint32_t uid, uint32_t index, uint64_t challenge,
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
    return ops && ops->begin && ops->authorized_enroll && ops->finish &&
           ops->store_new && ops->lookup && ops->authenticate && ops->cancel;
}

int piano_enroll_account(const struct vendor_ops *ops, int uid, int index)
{
    if (uid < 0 || index < 0)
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
    rc = challenge ? status(ops->authorized_enroll(uid, index, challenge, &record)) : -EPROTO;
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
