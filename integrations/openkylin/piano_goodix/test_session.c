// SPDX-License-Identifier: GPL-2.0-only
/* Deterministic offline protocol tests. No vendor libraries or devices. */
#include <assert.h>
#include <string.h>
#include "gfpia_session.h"

static struct {
    int client, service, first, load, second, hal, missing, bad_size, no_image;
    int queries, loads, opened, images;
    unsigned released;
} t;

static int invoke(void *context, uint32_t op, union object_arg *args, uint32_t counts);
static struct object ref(unsigned index)
{
    return (struct object){invoke, (void *)(uintptr_t)index};
}
static int invoke(void *context, uint32_t op, union object_arg *args, uint32_t counts)
{
    unsigned id = (uintptr_t)context;
    if (op == 0xffff) {
        assert(!counts && !args);
        t.released = t.released * 10 + id;
        return 0;
    }
    if (id == 1) {
        assert(!op && counts == 0x1001 && *(uint32_t *)args[0].b.addr == 122);
        if (!t.service)
            args[1].o = ref(2);
        return t.service;
    }
    assert(id == 2 && !t.released);
    if (op == 2) {
        assert(counts == 0x1011 && args[0].b.size == 5 && !memcmp(args[0].b.addr, "gfpia", 5));
        assert(args[1].b.size == 4 && !args[2].o.invoke);
        int rc = t.queries++ ? t.second : t.first;
        if (!rc) {
            *(uint32_t *)args[1].b.addr = 2;
            if (t.bad_size)
                args[1].b.size = 0;
            if (!t.missing)
                args[2].o = ref(4);
        }
        return rc;
    }
    assert(op == 1 && counts == 0x1012 && t.queries == 1 && t.loads == 0);
    assert(args[0].b.size == 1 && args[1].b.size == 5 && args[2].b.size == 128);
    assert(!args[3].o.invoke);
    t.loads++;
    if (!t.load) {
        args[2].b.size = 11;
        args[3].o = ref(3);
    }
    return t.load;
}
static int client(struct object *out)
{
    if (!t.client)
        *out = ref(1);
    return t.client;
}
static int image(const void **addr, size_t *len)
{
    t.images++;
    if (t.no_image)
        return -ENOENT;
    *addr = "x";
    *len = 1;
    return 0;
}
static int hal(void)
{
    assert(!t.released);
    t.opened++;
    return t.hal;
}
static void check(int result, int queries, int loads, int opened, unsigned released)
{
    const struct vendor_session ops = {client, image, hal};
    assert(check_session_once(&ops) == result);
    assert(t.queries == queries && t.loads == loads && t.opened == opened);
    assert(t.released == released && t.images == loads + t.no_image);
    memset(&t, 0, sizeof(t));
}
int main(void)
{
    check(0, 1, 0, 1, 421);
    t.first = 17; check(0, 2, 1, 1, 4321);
    t.first = 23; check(0, 2, 1, 1, 4321);
    t.first = 17; t.load = 16; check(0, 2, 1, 1, 421);
    t.first = 17; t.second = 23; check(23, 2, 1, 0, 321);
    t.first = 17; t.load = 12; check(12, 1, 1, 0, 21);
    t.first = 17; t.no_image = 1; check(-ENOENT, 1, 0, 0, 21);
    t.first = 21; check(21, 1, 0, 0, 21);
    t.client = -EINVAL; check(-EINVAL, 0, 0, 0, 0);
    t.service = -EBUSY; check(-EBUSY, 0, 0, 0, 1);
    t.missing = 1; check(-EPROTO, 1, 0, 0, 21);
    t.bad_size = 1; check(-EPROTO, 1, 0, 0, 421);
    t.first = 23; t.hal = -EINVAL; check(-EINVAL, 2, 1, 1, 4321);
    puts("13 offline loader cases passed; hardware not exercised");
}
