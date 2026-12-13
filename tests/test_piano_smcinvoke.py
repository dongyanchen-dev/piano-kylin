# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual rc4 reply decoder on synthetic buffers, without a TEE."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "kernel/smcinvoke-direct/smcinvoke.c"


def section(source, start, stop):
    # Do not maintain a second implementation of the driver in this test.
    begin = source.index(start)
    return source[begin:source.index(stop, begin + len(start))]


def decoder(source):
    return "\n".join([
        PRELUDE,
        section(source, "struct smcinvoke_buf {", "struct smcinvoke_accept {"),
        section(source, "#define OBJECT_COUNTS_MAX_BI", "#define OBJECT_OP_RELEASE"),
        section(source, "struct smcinvoke_file_data {", "#define CB_TXN_QUEUED"),
        section(source, "struct smcinvoke_buf_hdr {", "struct smcinvoke_tzcb_req {"),
        section(source, "struct smcinvoke_msg_hdr {", "extern struct qcom_tzmem_pool *qcom_scm_get_tzmem_pool("),
        section(source, "struct smcinvoke_pending_fd {", "static int prepare_object_fd("),
        section(source, "static int marshal_out_invoke_req(", "/* --------"),
        CASES,
    ])


PRELUDE = r"""
#include <assert.h>
#include <errno.h>
#include <linux/types.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef uint64_t dma_addr_t;
struct file { void *private_data; };
#define u64_to_user_ptr(x) ((void *)(uintptr_t)(x))
static int copy_to_user(void *to, const void *from, size_t n)
{
    memcpy(to, from, n);
    return 0;
}
"""

CASES = r"""
struct message {
    struct smcinvoke_msg_hdr hdr;
    union smcinvoke_tz_args slots[4];
    unsigned char payload[32];
};

static void client_environment(void)
{
    struct smcinvoke_cmd_req request = {.op = 5, .counts = 0x1100};
    struct message reply = { .hdr = {1, 5, 0x1100} };
    struct message callback = {0};
    struct smcinvoke_shm in = {.vaddr = &reply, .size = sizeof(reply)};
    struct smcinvoke_shm out = {.vaddr = &callback, .size = sizeof(callback)};
    struct smcinvoke_file_data ctx = {0};
    struct file f = {.private_data = &ctx};
    struct smcinvoke_pending_fd pending = {.fd = 11, .file = &f};
    union smcinvoke_arg args[2] = {0};
    args[1].o.fd = -1;
    reply.slots[0].handle = -2; /* input callback, never a returned object */
    reply.slots[1].handle = 42;
    /* Negative control: the callback area holds no returned object. */
    assert(marshal_out_invoke_req(&out, &request, args, &pending) == -EINVAL);
    assert(args[1].o.fd == -1 && !ctx.tzhandle);
    assert(marshal_out_invoke_req(&in, &request, args, &pending) == 0);
    assert(args[1].o.fd == 11 && ctx.tzhandle == 42);
    puts("synthetic client reply: callback area -EINVAL, original message OK");

    for (int h = -1; h <= 1; ++h) {
        ctx.tzhandle = 0;
        args[1].o.fd = -1;
        reply.slots[1].handle = h;
        assert(marshal_out_invoke_req(&in, &request, args, &pending) == -EINVAL);
        assert(args[1].o.fd == -1 && !ctx.tzhandle);
    }
    puts("null, negative and root handles rejected");
}

static void app_reply(unsigned op, unsigned counts, size_t bo)
{
    struct smcinvoke_cmd_req request = {.op = op, .counts = counts};
    struct message reply = {.hdr = {42, op, counts}};
    struct smcinvoke_shm in = {.vaddr = &reply, .size = sizeof(reply)};
    struct smcinvoke_file_data ctx = {0};
    struct file f = {.private_data = &ctx};
    struct smcinvoke_pending_fd pending = {.fd = 12, .file = &f};
    union smcinvoke_arg args[4] = {0};
    unsigned char output[9] = {0};
    output[8] = 0x5a;
    args[bo].b.addr = (uintptr_t)output;
    args[bo].b.size = 8;
    args[bo + 1].o.fd = -1;
    memcpy(reply.payload, "test", 4);
    reply.slots[bo].b.offset = __builtin_offsetof(struct message, payload);
    reply.slots[bo].b.size = 4;
    reply.slots[bo + 1].handle = 43;
    assert(marshal_out_invoke_req(&in, &request, args, &pending) == 0);
    assert(args[bo].b.size == 4 && !memcmp(output, "test", 4));
    assert(output[8] == 0x5a && args[bo + 1].o.fd == 12 && ctx.tzhandle == 43);
    printf("synthetic app reply op=%u: output length and object index OK\n", op);
}

int main(void)
{
    client_environment();
    app_reply(2, 0x1011, 1);
    app_reply(1, 0x1012, 2);
    return 0;
}
"""


class ReplyTests(unittest.TestCase):
    def test_call_site_uses_only_original_message_after_service_success(self):
        invoke = section(SOURCE.read_text(), "static long process_invoke_req(",
                         "static long process_server_req(")
        calls = re.findall(r"marshal_out_invoke_req\(\s*&(\w+)", invoke)
        self.assertEqual(calls, ["in_shm"])
        self.assertRegex(invoke, r"if \(!req\.result\)\s*\{\s*ret = marshal_out_invoke_req")
        self.assertRegex(invoke, r"if \(!ret && !req\.result\)\s*\{\s*fd_install")

    def test_driver_decoder(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "reply"
            subprocess.run([os.environ.get("CC", "clang"), "-std=gnu11",
                            "-O1", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-x", "c", "-", "-o", str(binary)],
                           input=decoder(SOURCE.read_text()), text=True, check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main(verbosity=2)
