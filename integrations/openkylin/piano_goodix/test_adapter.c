// SPDX-License-Identifier: GPL-2.0-only
/* Offline ARM64 libbiometric callback order test. No device or real UID. */
#include <assert.h>
#include <stdio.h>
#include "piano_goodix.c"

static int response, open_rc, close_rc, closes, match_slot;
static int state, result, notification;
void bio_set_ops_abs_result(bio_dev *dev, int v) { (void)dev; result = v; }
void bio_set_notify_abs_mid(bio_dev *dev, int v) { (void)dev; notification = v; }
void bio_set_dev_status(bio_dev *dev, int v) { (void)dev; state = v; }
void bio_set_all_abs_status(bio_dev *dev, int a, int b, int c)
{
    (void)dev; state = a; result = b; notification = c;
}

int bio_common_get_empty_index(bio_dev *d, int uid, int start, int end)
{
    (void)d; (void)uid; (void)start; (void)end;
    return 2;
}
static int start(void) { return open_rc; }
static int finish(void) { closes++; return close_rc; }
static int verify(int uid, int slot)
{
    assert(uid == 1000 && slot == 2 && state == DEVS_VERIFY_DOING);
    return response;
}
static int enroll(int uid, int slot, const char *name)
{
    assert(uid == 1000 && slot == 2 && !name && state == DEVS_ENROLL_DOING);
    return response;
}
static int identify(int uid, int low, int high, int *slot)
{
    assert(uid == 1000 && low == 1 && high == 4);
    *slot = match_slot;
    return response;
}
static int list_empty(int uid, int low, int high, feature_info **out)
{
    assert(uid == 1000 && low == 0 && high == -1);
    *out = NULL;
    return response;
}
static void cycle(bio_dev *dev, int rc, int expected)
{
    response = rc;
    assert(!piano_open(dev));
    int ret = piano_verify(dev, ACTION_START, 1000, 2);
    assert(rc >= 0 ? ret == 0 : ret == rc);
    piano_close(dev);
    assert(state == DEVS_COMM_IDLE && result == expected);
    if (!close_rc)
        assert(notification == expected);
}
int main(void)
{
    const struct piano_bridge bridge = {
        .api_version = PIANO_BRIDGE_API, .open = start, .close = finish,
        .enroll = enroll, .verify = verify, .identify = identify, .list = list_empty
    };
    struct piano_ctx ctx = {.dl = &ctx, .bridge = &bridge};
    bio_dev dev = {.enable = 1, .dev_priv = &ctx};
    assert(!piano_open(&dev));
    assert(!piano_enroll(&dev, ACTION_START, 1000, -1, NULL));
    piano_close(&dev);
    assert(result == 200);
    cycle(&dev, 0, 300);
    cycle(&dev, 1, 301);
    cycle(&dev, -EIO, 302);
    cycle(&dev, -ECANCELED, 303);
    cycle(&dev, -ETIMEDOUT, 304);
    cycle(&dev, 0, 300);
    assert(!piano_open(&dev));
    match_slot = 2;
    assert(piano_identify(&dev, ACTION_START, 1000, 1, 4) == 1000);
    piano_close(&dev);
    assert(result == OPS_IDENTIFY_MATCH);
    assert(!piano_open(&dev));
    match_slot = 5;
    assert(piano_identify(&dev, ACTION_START, 1000, 1, 4) < 0);
    piano_close(&dev);
    assert(result == OPS_IDENTIFY_ERROR);
    assert(!piano_open(&dev));
    assert(!piano_get_feature_list(&dev, ACTION_START, 1000, 0, -1));
    piano_close(&dev);
    assert(result == OPS_GET_FLIST_SUCCESS);
    close_rc = -EIO;
    cycle(&dev, 0, OPS_COMM_ERROR);
    int count = closes;
    open_rc = -EBUSY;
    assert(piano_open(&dev) == -EBUSY);
    piano_close(&dev);
    assert(closes == count && result == OPS_OPEN_FAIL);
    puts("ARM64 offline adapter: enrollment 200, verify 300/301/302/303/304 and close ordering passed");
}
