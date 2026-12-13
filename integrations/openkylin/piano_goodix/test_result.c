// SPDX-License-Identifier: GPL-2.0-only
#include "helper.c"
#include "reply.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(!piano_provider_ready(NULL));
    struct piano_session session = PIANO_SESSION(NULL);
    assert(enroll_session(&session, 1000, 2, 1) == -ENODEV);
    assert(verify_session(&session, 1000, 2, 1) == -ENODEV);
    pthread_mutex_destroy(&session.lock);
    assert(piano_cancel_account(NULL, 1) == -ENODEV);
    int v = 99;
    const char *bad[] = {"", "OK", "V ", "V +0", "V  0", "V -0", "V 0 ", "V 00",
                         "V 4096", "V 0junk", "ERR 0", "ERR 999999999999999999"};
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i)
        assert(parse_reply(bad[i], &v) == -EPROTO && v == 99);
    assert(parse_reply("V 0", &v) == 0 && v == 0);
    assert(parse_reply("V 1", &v) == 0 && v == 1);
    assert(parse_reply("ERR 110", &v) == -110);
    assert(parse_reply("V 0", NULL) == -EPROTO);
    assert(parse_reply("OK", NULL) == 0);

    const struct enrollment r = {1000, 2, 71, 4};
    struct observation sample = {32, 71, 4, 0};
    assert(verification_result(&r, 1000, 2, 32, &sample) == 0);
    assert(verification_result(&r, 1001, 2, 32, &sample) == -ENOENT);
    assert(verification_result(&r, 1000, 1, 32, &sample) == -ENOENT);
    assert(verification_result(&r, 1000, 2, 31, &sample) == -EPROTO);
    sample.gid++;
    assert(verification_result(&r, 1000, 2, 32, &sample) == -EACCES);
    sample.gid--;
    sample.fid = 0;
    assert(verification_result(&r, 1000, 2, 32, &sample) == 1);
    sample.fid = 5;
    assert(verification_result(&r, 1000, 2, 32, &sample) == 1);
    sample.status = -ETIMEDOUT;
    assert(verification_result(&r, 1000, 2, 32, &sample) == -ETIMEDOUT);
    sample.status = -ECANCELED;
    assert(verification_result(&r, 1000, 2, 32, &sample) == -ECANCELED);
    puts("offline protocol and biometric outcome checks passed");
}
