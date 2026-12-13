// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <errno.h>
#include <string.h>

/* Small canonical decimal wire format, bounded before arithmetic.
 * Values are accepted only by a command expecting a value. */
static int parse_reply(const char *reply, int *value)
{
    if (!strcmp(reply, "OK"))
        return value ? -EPROTO : 0;
    int error = !strncmp(reply, "ERR ", 4);
    if (!error && (!value || strncmp(reply, "V ", 2)))
        return -EPROTO;
    const char *p = reply + (error ? 4 : 2);
    if (!error && !strcmp(p, "-1")) {
        *value = -1;
        return 0;
    }
    if (!*p || (*p == '0' && p[1]))
        return -EPROTO;
    int n = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9')
            return -EPROTO;
        n = n * 10 + (*p - '0');
        if (n > 4095)
            return -EPROTO;
    }
    if (error)
        return n ? -n : -EPROTO;
    *value = n;
    return 0;
}
