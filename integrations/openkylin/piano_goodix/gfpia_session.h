// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* Qualcomm Object ABI. Use the stock vendor client throughout. No raw root
 * registration, credential generation, CFI/fdsan interposition or retry loop.
 */
union object_arg;
struct object {
    int32_t (*invoke)(void *, uint32_t, union object_arg *, uint32_t);
    void *context;
};
union object_arg {
    struct object o;
    struct { void *addr; size_t size; } b;
};
_Static_assert(sizeof(struct object) == 16 && sizeof(union object_arg) == 16,
               "requires 64-bit Object ABI");

enum { ALREADY_LOADED = 16, EMBEDDED_IMAGE_NOT_FOUND = 17, APP_NOT_LOADED = 23 };
enum { LOAD_BUFFER = 1, LOOKUP_TA = 2, RELEASE_OBJECT = 0xffff };
struct vendor_session {
    int (*client)(struct object *);
    int (*image)(const void **, size_t *);
    int (*hal)(void);
};

static int object_call(const char *stage, struct object target, uint32_t op,
                       union object_arg *args, uint32_t counts)
{
    if (!target.invoke)
        return -EPROTO;
    fprintf(stderr, "stage=%s begin\n", stage);
    errno = 0;
    int rc = target.invoke(target.context, op, args, counts);
    int saved = errno;
    /* A positive service code and negative transport errors are different.
     * errno is contextual only. The kernel log tells whether ioctl failed. */
    fprintf(stderr, "stage=%s result=%d errno_hint=%d\n", stage, rc, rc < 0 ? saved : 0);
    return rc;
}

static int drop_object(struct object *obj)
{
    struct object held = *obj;
    *obj = (struct object){0};
    return held.invoke ? object_call("release", held, RELEASE_OBJECT, NULL, 0) : 0;
}

static int query_app(const char *stage, struct object loader, struct object *app)
{
    char name[] = "gfpia";
    uint32_t arch = 0;
    union object_arg args[3] = {
        {.b = {name, sizeof(name)-1}}, {.b = {&arch, sizeof(arch)}}, {.o = {0}}
    };
    int rc = object_call(stage, loader, LOOKUP_TA, args, 0x1011);
    if (rc)
        return rc;
    *app = args[2].o;
    if (!app->invoke || args[1].b.size != sizeof(arch) || (arch != 1 && arch != 2))
        return -EPROTO;
    return 0;
}

static int load_app(const struct vendor_session *ops, struct object loader,
                    struct object *app)
{
    const void *image = NULL;
    size_t size = 0;
    int rc = ops->image(&image, &size);
    if (rc || !image || !size) {
        fprintf(stderr, "stage=firmware rc=%d\n", rc ? rc : -EINVAL);
        return rc ? rc : -EINVAL;
    }
    char name[] = "gfpia";
    unsigned char dist[128] = {0};
    union object_arg args[4] = {
        {.b = {(void *)image, size}}, {.b = {name, sizeof(name)-1}},
        {.b = {dist, sizeof(dist)}}, {.o = {0}}
    };
    rc = object_call("load-buffer", loader, LOAD_BUFFER, args, 0x1012);
    if (rc)
        return rc;
    *app = args[3].o;
    return app->invoke && args[2].b.size <= sizeof(dist) ? 0 : -EPROTO;
}

static int check_session_once(const struct vendor_session *ops)
{
    struct object env = {0}, loader = {0}, held = {0}, checked = {0};
    uint32_t uid = 122;
    union object_arg args[2] = {{.b = {&uid, sizeof(uid)}}, {.o = {0}}};
    fprintf(stderr, "stage=vendor-client begin\n");
    errno = 0;
    int rc = ops->client(&env);
    int saved = errno;
    fprintf(stderr, "stage=vendor-client result=%d errno_hint=%d\n", rc, rc < 0 ? saved : 0);
    if (rc)
        return rc;
    rc = object_call("open-loader", env, 0, args, 0x1001);
    if (rc)
        goto out;
    loader = args[1].o;
    rc = query_app("lookup", loader, &held);
    if (rc == EMBEDDED_IMAGE_NOT_FOUND || rc == APP_NOT_LOADED) {
        rc = load_app(ops, loader, &held);
        if (!rc || rc == ALREADY_LOADED)
            rc = query_app("lookup-after-load", loader, &checked);
    }
    if (!rc) {
        /* Hold every returned reference until the HAL has closed. */
        fprintf(stderr, "stage=hal begin\n");
        rc = ops->hal();
        fprintf(stderr, "stage=hal rc=%d\n", rc);
    }
out:
    if (drop_object(&checked) && !rc) rc = -EIO;
    if (drop_object(&held) && !rc) rc = -EIO;
    if (drop_object(&loader) && !rc) rc = -EIO;
    if (drop_object(&env) && !rc) rc = -EIO;
    return rc;
}
