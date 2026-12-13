// SPDX-License-Identifier: GPL-2.0-only
/*
 * OpenKylin biometric driver for the Piano side Goodix sensor.
 *
 * The system daemon loads this shared object, calls ops_configure(), then
 * ops_discover().  This adapter deliberately keeps the vendor-HAL bridge in a
 * separate process: fingerprint.goodix.so is a Bionic library, while the
 * biometric daemon is glibc.  A bridge that is absent or unhealthy never gets
 * reported as a connected sensor.
 */
#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <biometric_common.h>
#include <biometric_version.h>

#define PIANO_DRIVER_NAME "piano_goodix"
#define PIANO_FULL_NAME "Xiaomi Pad 8 Pro side Goodix"
#define PIANO_BRIDGE_PATH "/usr/local/lib/piano-fingerprint/libpiano_goodix_bridge.so"
#define PIANO_BRIDGE_API 3

struct piano_ctx {
    void *dl;
    const struct piano_bridge *bridge;
    int last_error;
    bool opened;
};

struct piano_bridge {
    uint32_t api_version;
    int (*probe)(void);
    int (*open)(void);
    int (*close)(void);
    int (*capture)(char **data, size_t *len);
    int (*enroll)(int uid, int idx, const char *name);
    int (*verify)(int uid, int idx);
    int (*identify)(int uid, int start, int end, int *matched);
    int (*stop)(int timeout_ms);
    int (*remove)(int uid, int start, int end);
    int (*list)(int uid, int start, int end, feature_info **out);
};

static int bridge_error(bio_dev *dev, int code)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (ctx)
        ctx->last_error = code;
    bio_set_all_abs_status(dev, DEVS_COMM_IDLE, OPS_COMM_ERROR, NOTIFY_COMM_ERROR);
    return code < 0 ? code : -EIO;
}

static int bridge_ready(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (!ctx || !ctx->dl || !ctx->bridge)
        return bridge_error(dev, -ENODEV);
    if (ctx->bridge->api_version != PIANO_BRIDGE_API)
        return bridge_error(dev, -EPROTO);
    return 0;
}

static int piano_discover(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    dev->dev_num = 0;
    if (!ctx || !dev->enable)
        return 0;
    if (!ctx->dl) {
        ctx->dl = dlopen(PIANO_BRIDGE_PATH, RTLD_NOW | RTLD_LOCAL);
        if (!ctx->dl)
            return 0;
        ctx->bridge = dlsym(ctx->dl, "piano_goodix_bridge");
        if (!ctx->bridge ||
            ctx->bridge->api_version != PIANO_BRIDGE_API) {
            dlerror();
            dlclose(ctx->dl);
            ctx->dl = NULL;
            ctx->bridge = NULL;
            return 0;
        }
    }
    ret = ctx->bridge->probe();
    if (ret < 0) {
        bio_print_warning("%s: bridge probe failed: %d\n",
                          PIANO_DRIVER_NAME, ret);
        return 0;
    }
    if (ret != 1)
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
    int ret;

    if (!dev->enable) {
        bio_set_dev_status(dev, DEVS_COMM_DISABLE);
        bio_set_ops_abs_result(dev, OPS_COMM_ERROR);
        bio_set_notify_abs_mid(dev, NOTIFY_COMM_DISABLE);
        return -EACCES;
    }
    ret = bridge_ready(dev);
    if (ret)
        return ret;
    bio_set_dev_status(dev, DEVS_OPEN_DOING);
    ret = ((struct piano_ctx *)dev->dev_priv)->bridge->open();
    if (ret) {
        bio_set_ops_abs_result(dev, OPS_OPEN_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_OPEN_FAIL);
        bio_set_dev_status(dev, DEVS_COMM_IDLE);
        return ret;
    }
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    ((struct piano_ctx *)dev->dev_priv)->opened = true;
    bio_set_ops_abs_result(dev, OPS_OPEN_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_OPEN_SUCCESS);
    return 0;
}

static void piano_close(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    /* libbiometric calls ops_close even when open failed, then reads
     * ops_result to form its D-Bus reply. Never replace that result
     * or its notification with CLOSE_SUCCESS. */
    if (!ctx || !ctx->bridge || !ctx->opened)
        return;
    ctx->opened = false;
    int rc = ctx->bridge->close();
    if (rc)
        (void)bridge_error(dev, rc);
    else
        bio_set_dev_status(dev, DEVS_COMM_IDLE);
}

static char *piano_capture(bio_dev *dev, OpsActions action)
{
    struct piano_ctx *ctx = dev->dev_priv;
    char *data = NULL;
    size_t len = 0;
    int ret;

    (void)action;
    ret = bridge_ready(dev);
    if (ret)
        return NULL;
    bio_set_dev_status(dev, DEVS_CAPTURE_DOING);
    ret = ctx->bridge->capture(&data, &len);
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    if (ret || !data) {
        free(data);
        bio_set_ops_abs_result(dev, OPS_CAPTURE_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_CAPTURE_FAIL);
        return NULL;
    }
    bio_set_ops_abs_result(dev, OPS_CAPTURE_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_CAPTURE_SUCCESS);
    return data;
}

static int piano_enroll(bio_dev *dev, OpsActions action, int uid, int idx,
                        char *name)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    (void)action;
    if (uid < 0)
        return bridge_error(dev, -EINVAL);
    if (idx == -1)
        idx = bio_common_get_empty_index(dev, uid, 0, -1);
    if (idx < 0)
        return bridge_error(dev, -ENOSPC);
    ret = bridge_ready(dev);
    if (ret)
        return ret;
    bio_set_dev_status(dev, DEVS_ENROLL_DOING);
    ret = ctx->bridge->enroll(uid, idx, name);
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    if (ret == -ETIMEDOUT) {
        bio_set_ops_abs_result(dev, OPS_ENROLL_TIMEOUT);
        bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_TIMEOUT);
        return ret;
    }
    if (ret) {
        bio_set_ops_abs_result(dev, ret == -ECANCELED ?
                           OPS_ENROLL_STOP_BY_USER : OPS_ENROLL_FAIL);
        bio_set_notify_abs_mid(dev, ret == -ECANCELED ?
                           NOTIFY_ENROLL_STOP_BY_USER : NOTIFY_ENROLL_FAIL);
        return ret;
    }
    bio_set_ops_abs_result(dev, OPS_ENROLL_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_ENROLL_SUCCESS);
    return 0;
}

static int piano_verify(bio_dev *dev, OpsActions action, int uid, int idx)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    (void)action;
    ret = bridge_ready(dev);
    if (ret)
        return ret;
    bio_set_dev_status(dev, DEVS_VERIFY_DOING);
    ret = ctx->bridge->verify(uid, idx);
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    if (ret == 0) {
        bio_set_ops_abs_result(dev, OPS_VERIFY_MATCH);
        bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_MATCH);
        return 0;
    }
    if (ret == 1) {
        bio_set_ops_abs_result(dev, OPS_VERIFY_NO_MATCH);
        bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_NO_MATCH);
        return 0;
    }
    if (ret == -ETIMEDOUT) {
        bio_set_ops_abs_result(dev, OPS_VERIFY_TIMEOUT);
        bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_TIMEOUT);
        return ret;
    }
    if (ret == -ECANCELED) {
        bio_set_ops_abs_result(dev, OPS_VERIFY_STOP_BY_USER);
        bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_STOP_BY_USER);
        return ret;
    }
    bio_set_ops_abs_result(dev, OPS_VERIFY_ERROR);
    bio_set_notify_abs_mid(dev, NOTIFY_VERIFY_ERROR);
    return ret < 0 ? ret : -EIO;
}

static int piano_identify(bio_dev *dev, OpsActions action, int uid,
                          int start, int end)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int matched = -1;
    int ret;

    (void)action;
    ret = bridge_ready(dev);
    if (ret)
        return ret;
    bio_set_dev_status(dev, DEVS_IDENTIFY_DOING);
    ret = ctx->bridge->identify(uid, start, end, &matched);
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    if (ret == 0 && uid >= 0 && matched >= 0 && matched >= start &&
        (end == -1 || matched <= end)) {
        bio_set_ops_abs_result(dev, OPS_IDENTIFY_MATCH);
        bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_MATCH);
        /* The bridge returns a slot; libbiometric expects its account. */
        return uid;
    }
    if (ret == 1) {
        bio_set_ops_abs_result(dev, OPS_IDENTIFY_NO_MATCH);
        bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_NO_MATCH);
        return -ENOENT;
    }
    if (ret == -ETIMEDOUT || ret == -ECANCELED) {
        bio_set_ops_abs_result(dev, ret == -ETIMEDOUT ? OPS_IDENTIFY_TIMEOUT :
                                                        OPS_IDENTIFY_STOP_BY_USER);
        bio_set_notify_abs_mid(dev, ret == -ETIMEDOUT ? NOTIFY_IDENTIFY_TIMEOUT :
                                                        NOTIFY_IDENTIFY_STOP_BY_USER);
        return ret;
    }
    bio_set_ops_abs_result(dev, OPS_IDENTIFY_ERROR);
    bio_set_notify_abs_mid(dev, NOTIFY_IDENTIFY_ERROR);
    return ret < 0 ? ret : -EIO;
}

static feature_info *piano_search(bio_dev *dev, OpsActions action, int uid,
                                  int start, int end)
{
    /* Listing templates is never proof that a finger matched. */
    (void)action; (void)uid; (void)start; (void)end;
    (void)bridge_error(dev, -EOPNOTSUPP);
    return NULL;
}

static int piano_clean(bio_dev *dev, OpsActions action, int uid,
                       int start, int end)
{
    struct piano_ctx *ctx = dev->dev_priv;
    int ret;

    (void)action;
    ret = bridge_ready(dev);
    if (ret)
        return ret;
    bio_set_dev_status(dev, DEVS_CLEAN_DOING);
    ret = ctx->bridge->remove(uid, start, end);
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    if (ret) {
        bio_set_ops_abs_result(dev, OPS_CLEAN_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_CLEAN_FAIL);
        return ret;
    }
    bio_set_ops_abs_result(dev, OPS_CLEAN_SUCCESS);
    bio_set_notify_abs_mid(dev, NOTIFY_CLEAN_SUCCESS);
    return 0;
}

static feature_info *piano_get_feature_list(bio_dev *dev, OpsActions action,
                                            int uid, int start, int end)
{
    struct piano_ctx *ctx = dev->dev_priv;
    feature_info *list = NULL;

    (void)action;
    if (bridge_ready(dev))
        return NULL;
    bio_set_dev_status(dev, DEVS_GET_FLIST_DOING);
    int status = ctx->bridge->list(uid, start, end, &list);
    bio_set_dev_status(dev, DEVS_COMM_IDLE);
    if (!status) {
        bio_set_ops_abs_result(dev, OPS_GET_FLIST_SUCCESS);
        bio_set_notify_abs_mid(dev, NOTIFY_GET_FLIST_SUCCESS);
    } else {
        bio_set_ops_abs_result(dev, OPS_GET_FLIST_FAIL);
        bio_set_notify_abs_mid(dev, NOTIFY_GET_FLIST_FAIL);
    }
    return status ? NULL : list;
}

static int piano_stop(bio_dev *dev, int waiting_ms)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (!ctx || !ctx->bridge)
        return -ENODEV;
    return ctx->bridge->stop(waiting_ms);
}

static void piano_free(bio_dev *dev)
{
    struct piano_ctx *ctx = dev->dev_priv;

    if (!ctx)
        return;
    piano_close(dev);
    if (ctx->dl)
        dlclose(ctx->dl);
    free(ctx);
    dev->dev_priv = NULL;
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
    dev->ops_get_dev_status_mesg = NULL;
    dev->ops_get_ops_result_mesg = NULL;
    dev->ops_get_notify_mid_mesg = NULL;
    dev->ops_attach = NULL;
    dev->ops_detach = NULL;
    ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return -ENOMEM;
    ctx->last_error = 0;
    dev->dev_priv = ctx;
    bio_set_drv_api_version(dev);
    bio_set_all_abs_status(dev, DEVS_COMM_IDLE, OPS_COMM_SUCCESS, NOTIFY_COMM_IDLE);
    dev->enable = bio_dev_is_enable(dev, conf);
    return 0;
}
