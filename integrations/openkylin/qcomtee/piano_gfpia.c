// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * OpenKylin biometric driver for the Xiaomi Pad 8 Pro side Goodix sensor,
 * backed by the mainline qcomtee transport and the gfpia trusted application
 * (the BigfootACA xiaomi-piano-libfprint-gfpia stack, via gfpia.c/gfpia-tee.c).
 *
 * The system daemon loads this shared object, calls ops_configure(), then
 * ops_discover().  All the sensor work happens in gfpia.c; this file only
 * maps the biometric framework's bio_dev operations onto it.
 */
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <biometric_common.h>
#include <biometric_version.h>

#include "gfpia.h"

#define PIANO_DRIVER_NAME "piano_gfpia"
#define PIANO_FULL_NAME "Xiaomi Pad 8 Pro side Goodix"

#define DBG(fmt, ...) fprintf(stderr, "[piano_gfpia] " fmt "\n", ##__VA_ARGS__)
#define PIANO_FW_DIR "/usr/lib/firmware/qcom/sm8750/xiaomi/piano-fp"
#define PIANO_MAP_FILE "/var/lib/piano-gfpia/enroll.map"
#define PIANO_GROUP 0

struct piano_ctx {
    struct gfpia *gfpia;
    volatile int stop;
    int last_error;
    bool opened;
    char msg[256];
};

/* Set the user-facing prompt text and poke the framework so the GUI
 * re-reads it (bio_set_notify_abs_mid always fires the change callback). */
static void piano_set_msg(bio_dev *dev, const char *fmt, ...)
{
    struct piano_ctx *ctx = dev->dev_priv;
    va_list ap;

    if (!ctx)
        return;
    va_start(ap, fmt);
    vsnprintf(ctx->msg, sizeof(ctx->msg), fmt, ap);
    va_end(ap);
    bio_set_notify_abs_mid(dev, NOTIFY_COMM_IDLE);
}

static void piano_clear_msg(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (ctx)
        ctx->msg[0] = '\0';
}

static int piano_error(bio_dev *dev, int code)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (ctx)
        ctx->last_error = code;
    bio_set_all_abs_status(dev, DEVS_COMM_IDLE, OPS_COMM_ERROR, NOTIFY_COMM_ERROR);
    return code < 0 ? code : -EIO;
}

static bool piano_uio_present(void)
{
    FILE *f = fopen("/sys/class/uio/uio0/name", "re");
    char name[64];
    bool ok = false;

    if (!f)
        return false;
    if (fgets(name, sizeof(name), f)) {
        size_t n = strcspn(name, "\n");
        name[n] = '\0';
        ok = strcmp(name, "xiaomi-fp-uio") == 0;
    }
    fclose(f);
    return ok;
}

static int piano_wait_event(struct piano_ctx *ctx, struct gfpia_event *ev)
{
    int fd = gfpia_irq_fd(ctx->gfpia);

    if (fd < 0)
        return -EIO;
    for (;;) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, 200);
        int rc;

        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (r == 0) {
            if (ctx->stop)
                return -ECANCELED;
            continue;
        }
        memset(ev, 0, sizeof(*ev));
        rc = gfpia_handle_irq(ctx->gfpia, ev);
        if (rc)
            return rc;
        if (ev->kind != GFPIA_EVENT_NONE)
            return 0;
    }
}

/* enrollment map: one line per stored finger: uid idx group finger name */

static void piano_map_add(int uid, int idx, uint32_t group, uint32_t finger,
                          const char *name)
{
    FILE *f;

    system("mkdir -p /var/lib/piano-gfpia");
    f = fopen(PIANO_MAP_FILE, "ae");
    if (!f)
        return;
    fprintf(f, "%d %d %u %u %s\n", uid, idx, group, finger,
            name ? name : "finger");
    fclose(f);
}

static bool piano_map_del(int uid, int idx)
{
    FILE *in = fopen(PIANO_MAP_FILE, "re");
    FILE *out;
    char line[512];
    bool hit = false;

    if (!in)
        return false;
    out = fopen(PIANO_MAP_FILE ".tmp", "we");
    if (!out) {
        fclose(in);
        return false;
    }
    while (fgets(line, sizeof(line), in)) {
        int luid, lidx;

        if (sscanf(line, "%d %d", &luid, &lidx) == 2 &&
            luid == uid && lidx == idx) {
            hit = true;
            continue;
        }
        fputs(line, out);
    }
    fclose(in);
    fclose(out);
    rename(PIANO_MAP_FILE ".tmp", PIANO_MAP_FILE);
    return hit;
}

static int piano_discover(bio_dev *dev)
{
    dev->dev_num = 0;
    if (!dev->enable)
        return 0;
    if (!piano_uio_present())
        return 0;
    dev->dev_num = 1;
    return 1;
}

static int piano_driver_init(bio_dev *dev)
{
    bio_set_all_abs_status(dev, DEVS_COMM_IDLE, OPS_COMM_SUCCESS, NOTIFY_COMM_IDLE);
    return 0;
}

static int piano_open(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    if (!dev->enable) {
        bio_set_dev_status(dev, DEVS_COMM_DISABLE);
        bio_set_ops_abs_result(dev, OPS_COMM_ERROR);
        bio_set_notify_abs_mid(dev, NOTIFY_COMM_DISABLE);
        return -EACCES;
    }
    if (!ctx)
        return -ENODEV;
    bio_set_dev_status(dev, DEVS_OPEN_DOING);
    ret = gfpia_open(PIANO_FW_DIR, &ctx->gfpia);
    DBG("gfpia_open -> %d", ret);
    if (ret) {
        ctx->gfpia = NULL;
        bio_set_ops_abs_result(dev, OPS_OPEN_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_OPEN_FAIL);
        bio_set_dev_status(dev, DEVS_COMM_IDLE);
        return ret;
    }
    ctx->opened = true;
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    bio_set_ops_abs_result(dev, OPS_OPEN_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_OPEN_SUCCESS);
    return 0;
}

static void piano_close(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (!ctx || !ctx->opened)
        return;
    ctx->opened = false;
    gfpia_close(ctx->gfpia);
    ctx->gfpia = NULL;
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
}

static char *piano_capture(bio_dev *dev, OpsActions action)
{
    (void)action;
    bio_set_ops_abs_result(dev, OPS_CAPTURE_FAIL);
    bio_set_notify_abs_mid(dev, NOTIFY_CAPTURE_FAIL);
    return NULL;
}

static int piano_enroll(bio_dev *dev, OpsActions action, int uid, int idx,
                        char *name)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    (void)action;
    if (!ctx || !ctx->gfpia)
        return piano_error(dev, -ENODEV);
    if (uid < 0)
        return piano_error(dev, -EINVAL);
    if (idx == -1)
        idx = bio_common_get_empty_index(dev, uid, 0, -1);
    if (idx < 0) {
        DBG("enroll: no free index uid=%d", uid);
        return piano_error(dev, -ENOSPC);
    }
    DBG("enroll start uid=%d idx=%d name=%s", uid, idx, name ? name : "?");

    ctx->stop = 0;
    bio_set_dev_status(dev, DEVS_ENROLL_DOING);
    ret = gfpia_enrol_begin(ctx->gfpia, PIANO_GROUP);
    DBG("gfpia_enrol_begin -> %d", ret);
    if (ret) {
        bio_set_dev_status(dev, DEVS_COMM_IDLE);
        bio_set_ops_abs_result(dev, OPS_ENROLL_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_FAIL);
        return ret;
    }
    piano_set_msg(dev, "请按压侧边指纹键开始录入");
    for (;;) {
        struct gfpia_event ev;

        ret = piano_wait_event(ctx, &ev);
        DBG("enroll wait ret=%d kind=%d", ret, ret == 0 ? (int)ev.kind : -1);
        if (ret == -ECANCELED) {
            gfpia_cancel(ctx->gfpia);
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_ENROLL_STOP_BY_USER);
            bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_STOP_BY_USER);
            return ret;
        }
        if (ret) {
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_ENROLL_FAIL);
            bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_FAIL);
            return ret;
        }
        switch (ev.kind) {
        case GFPIA_EVENT_ENROL_PROGRESS:
            piano_set_msg(dev, "已录入一部分，还需要 %u 次，请继续按压指纹",
                          ev.remaining);
            break;
        case GFPIA_EVENT_RETRY:
            piano_set_msg(dev, "未识别到指纹，请重新按压");
            break;
        case GFPIA_EVENT_ENROL_DONE:
            ret = gfpia_enrol_finish(ctx->gfpia, ev.group, ev.finger);
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            if (ret) {
                bio_set_ops_abs_result(dev, OPS_ENROLL_FAIL);
                bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_FAIL);
                return ret;
            }
            DBG("enroll done group=%u finger=%u", ev.group, ev.finger);
            piano_clear_msg(dev);
            piano_map_add(uid, idx, ev.group, ev.finger, name);
            bio_set_ops_abs_result(dev, OPS_ENROLL_SUCCESS);
            bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_SUCCESS);
            return 0;
        default:
            break;
        }
    }
}

static int piano_verify(bio_dev *dev, OpsActions action, int uid, int idx)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    (void)action; (void)uid; (void)idx;
    if (!ctx || !ctx->gfpia)
        return piano_error(dev, -ENODEV);
    ctx->stop = 0;
    bio_set_dev_status(dev, DEVS_VERIFY_DOING);
    piano_set_msg(dev, "请按压指纹进行验证");
    ret = gfpia_verify_begin(ctx->gfpia, PIANO_GROUP);
    if (ret) {
        bio_set_dev_status(dev, DEVS_COMM_IDLE);
        bio_set_ops_abs_result(dev, OPS_VERIFY_ERROR);
        bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_ERROR);
        return ret;
    }
    for (;;) {
        struct gfpia_event ev;

        ret = piano_wait_event(ctx, &ev);
        if (ret == -ECANCELED) {
            gfpia_cancel(ctx->gfpia);
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_VERIFY_STOP_BY_USER);
            bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_STOP_BY_USER);
            return ret;
        }
        if (ret) {
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_VERIFY_ERROR);
            bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_ERROR);
            return ret;
        }
        switch (ev.kind) {
        case GFPIA_EVENT_RETRY:
            piano_set_msg(dev, "未匹配，请重新按压指纹");
            break;
        case GFPIA_EVENT_MATCH:
            piano_clear_msg(dev);
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_VERIFY_MATCH);
            bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_MATCH);
            return 0;
        case GFPIA_EVENT_NO_MATCH:
            piano_clear_msg(dev);
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_VERIFY_NO_MATCH);
            bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_NO_MATCH);
            return 0;
        default:
            break;
        }
    }
}

static int piano_identify(bio_dev *dev, OpsActions action, int uid,
                          int start, int end)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    (void)action; (void)start; (void)end;
    if (!ctx || !ctx->gfpia)
        return piano_error(dev, -ENODEV);
    ctx->stop = 0;
    bio_set_dev_status(dev, DEVS_IDENTIFY_DOING);
    ret = gfpia_verify_begin(ctx->gfpia, PIANO_GROUP);
    if (ret) {
        bio_set_dev_status(dev, DEVS_COMM_IDLE);
        bio_set_ops_abs_result(dev, OPS_IDENTIFY_ERROR);
        bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_ERROR);
        return ret;
    }
    for (;;) {
        struct gfpia_event ev;

        ret = piano_wait_event(ctx, &ev);
        if (ret == -ECANCELED) {
            gfpia_cancel(ctx->gfpia);
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_IDENTIFY_STOP_BY_USER);
            bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_STOP_BY_USER);
            return ret;
        }
        if (ret) {
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_IDENTIFY_ERROR);
            bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_ERROR);
            return ret;
        }
        switch (ev.kind) {
        case GFPIA_EVENT_RETRY:
            break;
        case GFPIA_EVENT_MATCH:
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_IDENTIFY_MATCH);
            bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_MATCH);
            return uid;
        case GFPIA_EVENT_NO_MATCH:
            bio_set_dev_status(dev, DEVS_COMM_IDLE);
            bio_set_ops_abs_result(dev, OPS_IDENTIFY_NO_MATCH);
            bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_NO_MATCH);
            return -ENOENT;
        default:
            break;
        }
    }
}

static feature_info *piano_search(bio_dev *dev, OpsActions action, int uid,
                                  int start, int end)
{
    (void)action; (void)uid; (void)start; (void)end;
    (void)piano_error(dev, -EOPNOTSUPP);
    return NULL;
}

static int piano_clean(bio_dev *dev, OpsActions action, int uid,
                       int start, int end)
{
    struct piano_ctx *ctx = dev->dev_priv;
    char line[512];
    int pass;

    (void)action;
    if (!ctx || !ctx->gfpia) {
        bio_set_ops_abs_result(dev, OPS_CLEAN_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_CLEAN_FAIL);
        return -ENODEV;
    }
    bio_set_dev_status(dev, DEVS_CLEAN_DOING);
    for (pass = 0; pass < 2; pass++) {
        FILE *in = fopen(PIANO_MAP_FILE, "re");
        if (!in)
            break;
        while (fgets(line, sizeof(line), in)) {
            int luid, lidx;
            unsigned lgroup, lfinger;
            if (sscanf(line, "%d %d %u %u", &luid, &lidx, &lgroup, &lfinger) != 4)
                continue;
            if (luid != uid || lidx < start || (end != -1 && lidx > end))
                continue;
            if (pass == 0) {
                gfpia_delete(ctx->gfpia, lgroup, lfinger);
            } else {
                piano_map_del(uid, lidx);
            }
        }
        fclose(in);
    }
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    bio_set_ops_abs_result(dev, OPS_CLEAN_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_CLEAN_SUCCESS);
    return 0;
}

static feature_info *piano_get_feature_list(bio_dev *dev, OpsActions action,
                                            int uid, int start, int end)
{
    feature_info *head = NULL, **next = &head;
    char line[512];
    FILE *in;

    (void)action;
    in = fopen(PIANO_MAP_FILE, "re");
    if (!in)
        return NULL;
    while (fgets(line, sizeof(line), in)) {
        int luid, lidx;
        unsigned lgroup, lfinger;
        char name[128] = "finger";

        if (sscanf(line, "%d %d %u %u %127s", &luid, &lidx, &lgroup,
                   &lfinger, name) != 5)
            continue;
        if (luid != uid || lidx < start || (end != -1 && lidx > end))
            continue;
        *next = bio_sto_new_feature_info(uid, BioT_FingerPrint,
                                          PIANO_DRIVER_NAME, lidx, name);
        if (!*next)
            break;
        next = &(*next)->next;
    }
    fclose(in);
    bio_set_ops_abs_result(dev, OPS_GET_FLIST_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_GET_FLIST_SUCCESS);
    return head;
}

static int piano_stop(bio_dev *dev, int waiting_ms)
{
    struct piano_ctx *ctx = dev->dev_priv;

    (void)waiting_ms;
    if (!ctx)
        return -ENODEV;
    ctx->stop = 1;
    return 0;
}

static void piano_free(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (!ctx)
        return;
    piano_close(dev);
    free(ctx);
    dev->dev_priv = NULL;
}

/* Return NULL here so the framework falls back to its own localised
 * default text for dev status / ops result / notify mid.  The only
 * exception is our own progress text (ctx->msg), see piano_set_msg(). */
static const char *piano_dev_status_mesg(bio_dev *dev)
{
    (void)dev;
    return NULL;
}

static const char *piano_ops_result_mesg(bio_dev *dev)
{
    (void)dev;
    return NULL;
}

static const char *piano_notify_mid_mesg(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (ctx && ctx->msg[0])
        return ctx->msg;
    return NULL;
}

int ops_configure(bio_dev *dev, GKeyFile *conf)
{
    struct piano_ctx *ctx;

    dev->driver_id = bio_get_empty_driver_id();
    dev->device_name = PIANO_DRIVER_NAME;
    dev->full_name = PIANO_FULL_NAME;
    dev->bioinfo.biotype = BioT_FingerPrint;
    dev->bioinfo.stotype = StoT_OS;
    dev->bioinfo.eigtype = EigT_Data;
    dev->bioinfo.vertype = VerT_Hardware;
    dev->bioinfo.idtype = IdT_Hardware;
    dev->bioinfo.bustype = BusT_Other;
    dev->ops_configure = ops_configure;
    dev->ops_driver_init = piano_driver_init;
    dev->ops_free = piano_free;
    dev->ops_discover = piano_discover;
    dev->ops_open = piano_open;
    dev->ops_close = piano_close;
    dev->ops_capture = piano_capture;
    dev->ops_enroll = piano_enroll;
    dev->ops_verify = piano_verify;
    dev->ops_identify = piano_identify;
    dev->ops_search = piano_search;
    dev->ops_clean = piano_clean;
    dev->ops_get_feature_list = piano_get_feature_list;
    dev->ops_feature_rename = NULL;
    dev->ops_stop_by_user = piano_stop;
    dev->ops_get_dev_status_mesg = piano_dev_status_mesg;
    dev->ops_get_ops_result_mesg = piano_ops_result_mesg;
    dev->ops_get_notify_mid_mesg = piano_notify_mid_mesg;
    dev->ops_attach = NULL;
    dev->ops_detach = NULL;
    ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return -ENOMEM;
    dev->dev_priv = ctx;
    bio_set_drv_api_version(dev);
    bio_set_all_abs_status(dev, DEVS_COMM_IDLE, OPS_COMM_SUCCESS, NOTIFY_COMM_IDLE);
    dev->enable = bio_dev_is_enable(dev, conf);
    return 0;
}
