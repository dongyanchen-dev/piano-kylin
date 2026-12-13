/*
 * shim7: native-ioctl TZCom_getClientEnvObject for the Goodix HAL bridge.
 *
 * The vendor libminkdescriptor path builds a QCBOR credential and crashes on
 * this kernel; probe41 proved that the plain call works instead:
 *
 *     open("/dev/smcinvoke")
 *     invoke(op=5, counts=0x1100, OI=NULL(-1), OO=-1, no CBOR)
 *     -> OO is a fresh fd whose tzhandle is the client env
 *
 * This shim returns that client env as a vendor "Object" whose invoke() is
 * ours, so QSEECom_start_app can call op=0 (UID122 -> gfpia service) on it.
 */
typedef unsigned long u64;
typedef unsigned int u32;
typedef int s32;
typedef long s64;

extern int open(const char *, int, ...);
extern int close(int);
extern int ioctl(int, unsigned long, ...);

struct object {
	void *invoke;
	void *context;
};

union hal_arg {
	struct object o;
	struct {
		void *addr;
		u64 size;
	} b;
};

struct drv_arg {
	u64 a, b, c;
};

struct drv_req {
	u32 op;
	u32 counts;
	s32 result;
	u32 argsize;
	u64 args;
	s64 reserved;
};

#define INVOKE_REQ	0xc0209801UL
#define ROOT_OP_REGISTER	5
#define ROOT_COUNTS	0x1100

static int my_invoke(void *ctx, u32 op, union hal_arg *args, u32 counts);

int TZCom_getClientEnvObject(struct object *out)
{
	struct drv_req rq;
	struct drv_arg a[2];
	s64 oo;
	int fd, rc;

	if (!out)
		return -1;

	fd = open("/dev/smcinvoke", 2);
	if (fd < 0)
		return -1;

	a[0].a = (u64)(s64)-1;
	a[0].b = 0;
	a[0].c = 0;
	a[1].a = (u64)(s64)-1;
	a[1].b = 0;
	a[1].c = 0;

	rq.op = ROOT_OP_REGISTER;
	rq.counts = ROOT_COUNTS;
	rq.result = 0;
	rq.argsize = 24;
	rq.args = (u64)(unsigned long)a;
	rq.reserved = 0;

	rc = ioctl(fd, INVOKE_REQ, &rq);
	close(fd);
	if (rc < 0 || rq.result)
		return -1;

	oo = (s64)a[1].a;
	if (oo < 0)
		return -1;

	out->invoke = (void *)my_invoke;
	out->context = (void *)(long)oo;
	return 0;
}

static int my_invoke(void *ctx, u32 op, union hal_arg *args, u32 counts)
{
	struct drv_req rq;
	struct drv_arg a[16];
	u32 bi = counts & 0xf;
	u32 bo = (counts >> 4) & 0xf;
	u32 oi = (counts >> 8) & 0xf;
	u32 oo = (counts >> 12) & 0xf;
	u32 n = bi + bo + oi + oo;
	u32 i;
	int fd = (int)(long)ctx;
	int rc;

	if (n > 16 || fd < 0)
		return -1;

	for (i = 0; i < bi + bo; i++) {
		a[i].a = (u64)(unsigned long)args[i].b.addr;
		a[i].b = args[i].b.size;
		a[i].c = 0;
	}
	for (i = bi + bo; i < bi + bo + oi; i++) {
		if (args[i].o.invoke == (void *)my_invoke && args[i].o.context)
			a[i].a = (u64)(long)args[i].o.context;
		else
			a[i].a = (u64)(s64)-1;
		a[i].b = 0;
		a[i].c = 0;
	}
	for (i = bi + bo + oi; i < n; i++) {
		a[i].a = 0;
		a[i].b = 0;
		a[i].c = 0;
	}

	rq.op = op;
	rq.counts = counts;
	rq.result = 0;
	rq.argsize = 24;
	rq.args = (u64)(unsigned long)a;
	rq.reserved = 0;

	rc = ioctl(fd, INVOKE_REQ, &rq);
	if (rc < 0)
		return -1;
	if (rq.result)
		return rq.result;

	for (i = 0; i < oo; i++) {
		u32 idx = bi + bo + oi + i;
		s64 ofd = (s64)a[idx].a;

		if (ofd >= 0) {
			args[idx].o.invoke = (void *)my_invoke;
			args[idx].o.context = (void *)(long)ofd;
		} else {
			args[idx].o.invoke = 0;
			args[idx].o.context = 0;
		}
	}
	return 0;
}
