// SPDX-License-Identifier: GPL-2.0-only
/* Offline protocol regression. Compiled only on the CI host. */
#include "helper.c"
#include <assert.h>

static struct enrollment store;
static struct piano_session *running;
static int authorize_rc, sample, finished, cancelled;
static void expect(const char *cmd, const char *wanted)
{
    char reply[64];
    int len = make_reply(running, cmd, reply);
    assert(len > 0 && !strcmp(reply, wanted));
}
static int ready(void) { return 1; }
static int ok(void) { return 0; }
static int finish(void) { ++finished; return 0; }
static int begin(uint32_t uid, uint32_t index, uint64_t *challenge)
{
    assert(uid == 1000 && index == 2);
    *challenge = 91;
    return 0;
}
static int authorize(uint32_t uid, uint32_t index, uint64_t challenge,
                     uint64_t op, struct enrollment *out)
{
    assert(challenge == 91 && op);
    if (authorize_rc)
        return authorize_rc;
    *out = (struct enrollment){uid,index,7,4};
    return 0;
}
static int save(const struct enrollment *record)
{
    assert(!store.fid);
    store = *record;
    return 0;
}
static int lookup(uint32_t uid, uint32_t index, struct enrollment *out)
{
    if (!store.fid || store.uid != uid || store.index != index)
        return -ENOENT;
    *out = store;
    return 0;
}
static int next(uint32_t uid, uint32_t slot, struct enrollment *out)
{
    return slot <= store.index ? lookup(uid, store.index, out) : -ENOENT;
}
static int stop(uint64_t op) { assert(op == running->active); ++cancelled; return 0; }
static int observe(uint32_t gid, uint64_t operation, struct observation *out)
{
    assert(gid == 7 && operation);
    if (sample == -ECANCELED) {
        /* An in-flight verification sees cancellation even if the
         * provider races it with a late success. */
        expect("CLOSE", "ERR 16\n");
        expect("STOP 100", "OK\n");
        sample = 4;
    }
    if (sample < 0)
        return sample;
    *out = (struct observation){operation, gid, (uint32_t)sample, 0};
    return 0;
}
int main(void)
{
    const struct vendor_ops ops = {
        .probe = ready, .open = ok, .close = ok, .next = next, .begin = begin,
        .authorized_enroll = authorize, .finish = finish, .store_new = save,
        .lookup = lookup, .authenticate = observe, .cancel = stop
    };
    struct piano_session session = PIANO_SESSION(NULL);
    running = &session;
    expect("PING", "ERR 19\n");
    session.ops = &ops;
    expect("PING", "V 1\n");
    expect("OPEN", "OK\n");
    expect("VERIFY 1000", "ERR 22\n");
    expect("VERIFY 1000 2 extra", "ERR 22\n");
    expect("VERIFY 999999999999999999 2", "ERR 22\n");
    expect("NEXT 1000 0 -1", "V -1\n");
    authorize_rc = -EACCES;
    expect("ENROLL 1000 2", "ERR 13\n");
    assert(!store.fid && finished == 1);
    authorize_rc = 0;
    expect("ENROLL 1000 2", "OK\n");
    expect("ENROLL 1000 2", "ERR 17\n");
    assert(store.fid == 4 && finished == 2);
    expect("CLOSE", "OK\n");
    expect("OPEN", "OK\n");
    expect("NEXT 1000 0 -1", "V 2\n");
    expect("NEXT 1000 3 -1", "V -1\n");
    expect("NEXT 1001 0 -1", "V -1\n");
    expect("VERIFY 1001 2", "ERR 2\n");
    sample = 4; expect("VERIFY 1000 2", "V 0\n");
    sample = 0; expect("VERIFY 1000 2", "V 1\n");
    sample = 6; expect("VERIFY 1000 2", "V 1\n");
    sample = -ETIMEDOUT; expect("VERIFY 1000 2", "ERR 110\n");
    sample = -ECANCELED; expect("VERIFY 1000 2", "ERR 125\n");
    assert(cancelled == 1);
    sample = 4; expect("VERIFY 1000 2", "V 0\n");
    expect("REMOVE 1000 0 0", "ERR 95\n");
    assert(store.fid == 4);
    expect("CLOSE", "OK\n");
    pthread_mutex_destroy(&session.lock);
    puts("offline account bridge, rejected enrollment, reopen, cancellation and isolation passed");
}
