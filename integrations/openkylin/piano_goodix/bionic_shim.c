/*
 * libbionic-shim.so — header-free build.
 *
 * The Kylin rootfs has no libc development headers, so every libc function
 * this file needs is declared by hand instead of #include'ing anything.  That
 * keeps `gcc -shared -fPIC` happy without a sysroot.
 */

typedef unsigned long size_t;
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap) __builtin_va_end(ap)

extern int close(int);
extern long syscall(long, ...);
extern int dladdr(const void *, void *);
struct dli { const char *fname; void *fbase; const char *sname; void *saddr; };
extern int open(const char *, int, ...);
extern long write(int, const void *, size_t);
extern int vsnprintf(char *, size_t, const char *, va_list);
extern int snprintf(char *, size_t, const char *, ...);
extern size_t strlen(const char *);
extern int strcmp(const char *, const char *);
extern char *strcpy(char *, const char *);
extern void *memcpy(void *, const void *, size_t);
extern void *memset(void *, int, size_t);
extern void *memmove(void *, const void *, size_t);
extern void abort(void);

static int g_verbose;

/* ---- logging ------------------------------------------------------- */

int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	int n;

	(void)prio;
	if (!g_verbose)
		return 0;
	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0)
		snprintf(buf + (n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1),
			 sizeof(buf) - (n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1),
			 "\n");
	if (tag) {
		write(2, tag, strlen(tag));
		write(2, ": ", 2);
	}
	write(2, buf, strlen(buf));
	return n;
}

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap)
{
	char buf[1024];
	int n;

	(void)prio;
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	if (n > 0) {
		if (tag) {
			write(2, tag, strlen(tag));
			write(2, ": ", 2);
		}
		write(2, buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
		write(2, "\n", 1);
	}
	return n;
}

int __android_log_write(int prio, const char *tag, const char *text)
{
	(void)prio;
	if (!g_verbose)
		return 0;
	if (tag) {
		write(2, tag, strlen(tag));
		write(2, ": ", 2);
	}
	write(2, text, strlen(text));
	write(2, "\n", 1);
	return (int)strlen(text);
}

/* ---- system properties --------------------------------------------- */

static int my_strncmp(const char *a, const char *b, unsigned long n)
{
	unsigned long i;
	for (i = 0; i < n; i++) {
		if (a[i] != b[i]) return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
		if (!a[i]) break;
	}
	return 0;
}

int __system_property_get(const char *name, char *value)
{
	const char *v = "";
	unsigned long lr = (unsigned long)__builtin_return_address(0);

	/* trace every property the vendor libraries ask for, with the caller */
	if (name) {
		char lbuf[40];
		char tmp[20];
		unsigned long l = lr;
		int n = 0, t = 0;

		lbuf[n++] = ' ';
		lbuf[n++] = '@';
		lbuf[n++] = ' ';
		if (!l)
			tmp[t++] = '0';
		while (l) {
			tmp[t++] = "0123456789abcdef"[l & 0xf];
			l >>= 4;
		}
		while (t)
			lbuf[n++] = tmp[--t];
		lbuf[n++] = '\n';
		write(2, "[prop] ", 7);
		write(2, name, strlen(name));
		write(2, lbuf, n);
	}

	if (name && strcmp(name, "ro.arch") == 0)
		v = "arm64";
	if (name && strcmp(name, "ro.product.cpu.abi") == 0)
		v = "arm64-v8a";
	if (name && strcmp(name, "ro.product.cpu.abilist") == 0)
		v = "arm64-v8a,armeabi-v7a,armeabi";
	if (name && strcmp(name, "ro.hardware") == 0)
		v = "qcom";
	if (name && strcmp(name, "ro.board.platform") == 0)
		v = "sun";
	if (name && strcmp(name, "ro.product.device") == 0)
		v = "piano";
	if (name && strcmp(name, "ro.build.version.sdk") == 0)
		v = "34";
	if (name && strcmp(name, "ro.debuggable") == 0)
		v = "1";
	if (name && strcmp(name, "persist.vendor.sys.fp.vendor") == 0)
		v = "goodix";
	if (name && strcmp(name, "ro.boot.product.hardware.sku") == 0)
		v = "";
	if (name && my_strncmp(name, "vendor.qti.qseecomd", 19) == 0)
		v = "1";
	if (value)
		strcpy(value, v);
	return (int)strlen(v);
}

/* ---- fdsan / CFI / abort message ----------------------------------- */

unsigned long android_fdsan_create_owner_tag(int type, unsigned long tag)
{
	return ((unsigned long)type << 56) | (tag & 0x00ffffffffffffffUL);
}

void android_fdsan_close_with_tag(int fd, unsigned long tag)
{
	static unsigned long depth;
	unsigned long n = ++depth;

	(void)tag;
	if (n > 10 && n < 40) {
		unsigned long lr = (unsigned long)__builtin_return_address(0);
		char b[24];
		int i = 0;
		unsigned long v;

		write(2, "[fdsan] #", 9);
		v = n;
		if (!v) b[i++] = '0';
		while (v) { b[i++] = "0123456789abcdef"[v & 0xf]; v >>= 4; }
		while (i) write(2, &b[--i], 1);
		write(2, " fd=", 4);
		v = (unsigned long)(long)fd;
		i = 0;
		if (!v) b[i++] = '0';
		while (v) { b[i++] = "0123456789abcdef"[v & 0xf]; v >>= 4; }
		while (i) write(2, &b[--i], 1);
		{
			struct dli di;
			int k;

			for (k = 0; k < (int)sizeof(di); k++)
				((char *)&di)[k] = 0;
			if (dladdr((void *)lr, &di) && di.fname) {
				write(2, " ", 1);
				write(2, di.fname, strlen(di.fname));
				write(2, "+", 1);
				v = lr - (unsigned long)di.fbase;
			} else {
				write(2, " lr=", 4);
				v = lr;
			}
		}
		i = 0;
		if (!v) b[i++] = '0';
		while (v) { b[i++] = "0123456789abcdef"[v & 0xf]; v >>= 4; }
		while (i) write(2, &b[--i], 1);
		write(2, "\n", 1);
	}
	syscall(57 /* SYS_close */, fd);
}

void android_fdsan_exchange_owner_tag(int fd, unsigned long expected,
				      unsigned long tag)
{
	(void)fd; (void)expected; (void)tag;
}

void __cfi_slowpath(unsigned long id, void *ptr) { (void)id; (void)ptr; }
void __cfi_slowpath_diag(unsigned long id, void *ptr, void *diag)
{ (void)id; (void)ptr; (void)diag; }

void android_set_abort_message(const char *msg)
{
	if (msg) {
		write(2, "abort: ", 7);
		write(2, msg, strlen(msg));
		write(2, "\n", 1);
	}
}

/* ---- bionic libc extras -------------------------------------------- */

/* bionic exports __errno(); glibc-style code references __errno_location() */
extern int *__errno(void);
int *__errno_location(void) { return __errno(); }

extern int strerror_r(int, char *, size_t);
int __gnu_strerror_r(int err, char *buf, size_t len)
{
	return strerror_r(err, buf, len);
}

/* ---- fortified helpers --------------------------------------------- */

void *__memcpy_chk(void *dst, const void *src, size_t n, size_t dstlen)
{
	if (n > dstlen) abort();
	return memcpy(dst, src, n);
}

void *__memset_chk(void *dst, int c, size_t n, size_t dstlen)
{
	if (n > dstlen) abort();
	return memset(dst, c, n);
}

void *__memmove_chk(void *dst, const void *src, size_t n, size_t dstlen)
{
	if (n > dstlen) abort();
	return memmove(dst, src, n);
}

char *__strcpy_chk(char *dst, const char *src, size_t dstlen)
{
	size_t n = strlen(src) + 1;

	if (n > dstlen) abort();
	return memcpy(dst, src, n);
}

int __open_2(const char *path, int flags) { return open(path, flags, 0); }

void __libcpp_verbose_abort(const char *fmt, ...)
{
	va_list ap;
	char buf[512];
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0)
		write(2, buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
	write(2, "\n", 1);
	abort();
}

/* bionic's property_set opens /dev/__properties__, which we do not have.
 * qseecomd publishes vendor.sys.listeners.registered through it; accepting the
 * write is enough for the local daemon to consider itself registered. */
int property_set(const char *name, const char *value)
{
	(void)name;
	(void)value;
	return 0;
}

int __system_property_set(const char *name, const char *value)
{
	return property_set(name, value);
}

/* bionic's property_get falls back to find+read when the area is missing.
 * Returning NULL here makes libbase's GetProperty spin (32 reads of ro.arch
 * before it gives up), so hand out a private, never-dereferenced stub and
 * answer every accessor ourselves. */
struct prop_info;
static char g_fake_pi[256];

struct prop_info *__system_property_find(const char *name)
{
	if (name && (strcmp(name, "ro.arch") == 0 ||
		     strcmp(name, "ro.product.cpu.abi") == 0 ||
		     strcmp(name, "ro.product.cpu.abilist") == 0 ||
		     strcmp(name, "ro.hardware") == 0 ||
		     strcmp(name, "ro.board.platform") == 0 ||
		     strcmp(name, "ro.product.device") == 0 ||
		     strcmp(name, "ro.build.version.sdk") == 0))
		return (struct prop_info *)g_fake_pi;
	return 0;
}

int __system_property_read(const struct prop_info *pi, char *name, char *value)
{
	(void)pi;
	if (name)
		strcpy(name, "ro.arch");
	if (value)
		strcpy(value, "arm64");
	return 0;
}

void __system_property_read_callback(const struct prop_info *pi,
				     void (*callback)(void *, const char *,
						      const char *, unsigned int),
				     void *cookie)
{
	(void)pi;
	if (callback)
		callback(cookie, "ro.arch", "arm64", 1);
}

/* --- openat trace: shows exactly which files the vendor libs touch ----- */
extern long syscall(long, ...);

int openat(int dirfd, const char *path, int flags, ...)
{
	long r = syscall(56 /* SYS_openat */, dirfd, path, flags, 0);

	if (path) {
		char hb[24];
		char tmp[20];
		unsigned long v = (unsigned long)r;
		int n = 0, t = 0;

		hb[n++] = '=';
		hb[n++] = ' ';
		if (!v)
			tmp[t++] = '0';
		while (v) {
			tmp[t++] = "0123456789abcdef"[v & 0xf];
			v >>= 4;
		}
		while (t)
			hb[n++] = tmp[--t];
		hb[n++] = '\n';
		write(2, "[openat] ", 9);
		write(2, path, strlen(path));
		write(2, " ", 1);
		write(2, hb, n);
	}
	return (int)r;
}

/* --- trace the TZCom entry points libminkdescriptor exports -------------- */
extern void *dlsym(void *, const char *);

extern void *dlopen(const char *, int);

int TZCom_getClientEnvObject(void *out)
{
	static int (*real)(void *);

	if (!real) {
		void *h = dlopen("libminkdescriptor.so", 2);
		if (h)
			real = dlsym(h, "TZCom_getClientEnvObject");
	}
	write(2, "[TZCom] called\n", 15);
	if (real) {
		int r = real(out);
		write(2, "[TZCom] real returned\n", 22);
		return r;
	}
	write(2, "[TZCom] no real\n", 16);
	return -1;
}

int TZCom_getRootEnvObject(void *out)
{
	static int (*real)(void *);

	if (!real)
		real = dlsym((void *)-1, "TZCom_getRootEnvObject");
	write(2, "[TZCom_getRootEnvObject] called\n", 32);
	if (real)
		return real(out);
	return -1;
}

/* --- trace pthread_create: MinkCBContext spawns 4 workers -------------- */
typedef int (*pc_fn)(void *, const void *, void *(*)(void *), void *);

int pthread_create(void *thread, const void *attr, void *(*start)(void *), void *arg)
{
	static pc_fn real;
	void *h;

	if (!real) {
		h = dlopen("libc.so", 2);
		if (h)
			real = dlsym(h, "pthread_create");
	}
	if (!real) {
		write(2, "[pthread_create] no real\n", 25);
		return 11;
	}
	{
		int r = real(thread, attr, start, arg);
		char b[24];
		int n = 0;
		unsigned long v = (unsigned long)(long)r;

		b[n++] = '[';
		b[n++] = 'p';
		b[n++] = 'c';
		b[n++] = ']';
		b[n++] = ' ';
		b[n++] = '=';
		b[n++] = ' ';
		if (!v) b[n++] = '0';
		{
			char t[16];
			int k = 0;
			while (v) { t[k++] = "0123456789abcdef"[v & 0xf]; v >>= 4; }
			while (k) b[n++] = t[--k];
		}
		b[n++] = '\n';
		write(2, b, n);
		return r;
	}
}

/* --- trace clock_gettime: the CBOR timestamp is built from it ---------- */
typedef int (*cg_fn)(int, void *);

int clock_gettime(int clk, void *tp)
{
	static cg_fn real;

	if (!real) {
		void *h = dlopen("libc.so", 2);
		if (h)
			real = dlsym(h, "clock_gettime");
	}
	if (!real)
		return -1;
	{
		int r = real(clk, tp);
		long sec = ((long *)tp)[0];
		long nsec = ((long *)tp)[1];

		char b[64];
		int n = 0;
		unsigned long v;

		b[n++] = '[';
		b[n++] = 'c';
		b[n++] = 'g';
		b[n++] = 't';
		b[n++] = ']';
		b[n++] = ' ';
		v = (unsigned long)clk;
		{ char t[16]; int k = 0; if (!v) t[k++] = '0'; while (v) { t[k++] = "0123456789abcdef"[v & 0xf]; v >>= 4; } while (k) b[n++] = t[--k]; }
		b[n++] = ' ';
		v = (unsigned long)sec;
		{ char t[20]; int k = 0; if (!v) t[k++] = '0'; while (v) { t[k++] = "0123456789abcdef"[v & 0xf]; v >>= 4; } while (k) b[n++] = t[--k]; }
		b[n++] = '.';
		v = (unsigned long)nsec;
		{ char t[20]; int k = 0; if (!v) t[k++] = '0'; while (v) { t[k++] = "0123456789abcdef"[v & 0xf]; v >>= 4; } while (k) b[n++] = t[--k]; }
		b[n++] = '\n';
		write(2, b, n);
		return r;
	}
}
