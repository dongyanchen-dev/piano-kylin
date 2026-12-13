// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <errno.h>
#include <stdint.h>

/* The adapter must get this association from the trusted enrollment store,
 * never from an incoming verification request, a path or a directory scan. */
struct enrollment {
    uint32_t uid, index, gid, fid;
};

struct observation {
    uint64_t operation;
    uint32_t gid, fid;
    int status; /* 0 for a completed authenticated callback, negative errno otherwise */
};

static int verification_result(const struct enrollment *record,
                               uint32_t uid, uint32_t index, uint64_t active,
                               const struct observation *seen)
{
    if (!record || !record->fid || record->uid != uid || record->index != index)
        return -ENOENT;
    if (!active || !seen || active != seen->operation)
        return -EPROTO;
    if (seen->status)
        return seen->status < 0 ? seen->status : -EPROTO;
    if (!seen->fid)
        return 1;
    if (seen->gid != record->gid)
        return -EACCES;
    return seen->fid == record->fid ? 0 : 1;
}
