// SPDX-License-Identifier: GPL-2.0-only
/* ARM64 Bionic diagnostic for the stock piano HAL. Device tests never select
 * an active group, enumerate templates, or start enrollment/authentication.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/mman.h>
#include <sys/file.h>
#include "gfpia_session.h"

#define HAL_PATH "/opt/andsim/fingerprint.goodix.so"
#define DEVICE_PATH "/dev/xiaomi-fp"
#define MODULE_TAG UINT32_C(0x48574d54)
#define DEVICE_TAG UINT32_C(0x48574454)
#define PIANO_API UINT16_C(0x0201)

/* Common libhardware ABI only. The vendor function table after the common
 * header has a different order from the public fingerprint_device_t.
 */
struct module;
struct device {
    uint32_t tag, version;
    const struct module *module;
    uint64_t reserved[12];
    int (*close)(struct device *);
};
struct module_methods {
    int (*open)(const struct module *, const char *, struct device **);
};
struct module {
    uint32_t tag;
    uint16_t api, hal_api;
    const char *id, *name, *author;
    const struct module_methods *methods;
    void *dso;
    uint64_t reserved[25];
};

_Static_assert(sizeof(struct module) == 248, "unexpected module ABI");
_Static_assert(offsetof(struct device, close) == 112, "unexpected device ABI");

static int check_control_device(void)
{
    int fd = open(DEVICE_PATH, O_RDWR | O_CLOEXEC);
    if (fd == -1) {
        perror("xiaomi-fp open");
        return 1;
    }
    uint8_t route = 0, update = 0xff;
    int rc = 1;
    if (ioctl(fd, _IO('g', 37)) < 0)
        perror("request resource");
    else if (ioctl(fd, _IOR('g', 0, uint8_t), &route) < 0)
        perror("get event route");
    else if (ioctl(fd, _IOR('g', 11, uint8_t), &update) < 0)
        perror("get firmware update flag");
    else if (route != 25 || update != 0)
        fprintf(stderr, "unexpected route or firmware update required\n");
    else
        rc = 0;
    if (close(fd) != 0)
        rc = 1;
    return rc;
}

static int check_session(const struct module *module)
{
    struct device *device = NULL;
    errno = 0;
    int rc = module->methods->open(module, module->id, &device);
    if (rc || !device) {
        fprintf(stderr, "vendor HAL open failed: rc=%d errno=%d\n", rc, errno);
        return 4;
    }
    if (device->tag != DEVICE_TAG || device->module != module ||
        device->version != PIANO_API || !device->close) {
        fprintf(stderr, "unexpected hardware device ABI\n");
        return 5;
    }
    rc = device->close(device);
    if (rc) {
        fprintf(stderr, "vendor HAL close failed: rc=%d\n", rc);
        return 6;
    }
    puts("vendor HAL open and close succeeded");
    return 0;
}

#define BIONIC_DIR "/opt/andsim/bionic"
#define VENDOR_CLIENT BIONIC_DIR "/libminkdescriptor.so"
#define LEGACY_CLIENT "/opt/andsim/libminkdescriptor.so"
static const char *client_library;
#define STOCK_ELF "/usr/local/lib/piano-fingerprint/gfpia.elf"
#define EXPECTED_SIZE 11681880u

static const struct module *stock;
static void *mapping;
static int open_and_close(void) { return check_session(stock); }

/* Files in the root-owned runtime must be provisioned separately. The TEE
 * checks the vendor signature. Do not assemble firmware or mount partitions. */
static int trusted_file(const char *path, mode_t kind)
{
    struct stat st;
    if (lstat(path, &st))
        return 0;
    return (st.st_mode & S_IFMT) == kind && st.st_uid == 0 && !(st.st_mode & 0022);
}

static int stock_image(const void **addr, size_t *size)
{
    struct stat st;
    if (!trusted_file("/usr/local/lib/piano-fingerprint", S_IFDIR) ||
        !trusted_file(STOCK_ELF, S_IFREG))
        return -EACCES;
    int fd = open(STOCK_ELF, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return -errno;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 0022) ||
        st.st_size != EXPECTED_SIZE) {
        close(fd);
        return -EINVAL;
    }
    void *file = mmap(NULL, EXPECTED_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
    int err = errno;
    close(fd);
    if (file == MAP_FAILED)
        return -err;
    mapping = file;
    if (memcmp(mapping, "\177ELF", 4))
        return -EINVAL;
    *addr = mapping;
    *size = EXPECTED_SIZE;
    return 0;
}

static int require_trusted(const char *stage, const char *path, mode_t kind)
{
    if (trusted_file(path, kind))
        return 1;
    fprintf(stderr, "stage=%s missing-or-unsafe\n", stage);
    return 0;
}

static int preflight(void)
{
    struct utsname u;
    char models[1024] = {0};
    FILE *dt = fopen("/sys/firmware/devicetree/base/compatible", "re");
    if (!dt)
        return -ENODEV;
    size_t len = fread(models, 1, sizeof(models)-1, dt);
    fclose(dt);
    int piano = 0;
    for (size_t i = 0; i < len; i += strlen(models+i)+1)
        if (!strcmp(models+i, "xiaomi,piano"))
            piano = 1;
    if (!piano || uname(&u) || strcmp(u.release, "7.4.0-rc4-piano9"))
        return -ENODEV;
    const char *path = getenv("LD_LIBRARY_PATH");
    if (geteuid() || getenv("LD_PRELOAD") ||
        (path && strcmp(path, BIONIC_DIR) &&
         strcmp(path, BIONIC_DIR ":/opt/andsim"))) {
        fputs("stage=runtime-environment unsafe\n", stderr);
        return -EACCES;
    }
    if (!require_trusted("runtime", "/opt/andsim", S_IFDIR) ||
        !require_trusted("bionic", BIONIC_DIR, S_IFDIR) ||
        !require_trusted("hal-library", HAL_PATH, S_IFREG))
        return -EACCES;
    /* The original setup stages vendor libraries under bionic/. Only
     * consider the older layout if the primary path does not exist. */
    struct stat st;
    client_library = VENDOR_CLIENT;
    if (lstat(VENDOR_CLIENT, &st) && errno == ENOENT)
        client_library = LEGACY_CLIENT;
    if (!require_trusted("vendor-client-library", client_library, S_IFREG))
        return -EACCES;
    if (!require_trusted("sensor-node", DEVICE_PATH, S_IFCHR) ||
        !require_trusted("transport-node", "/dev/smcinvoke", S_IFCHR))
        return -ENXIO;
    if (access("/run/piano-fingerprint/goodix.sock", F_OK) == 0 ||
        access("/run/piano-fingerprint/goodix-v3.sock", F_OK) == 0) {
        fputs("stage=existing-bridge busy\n", stderr);
        return -EBUSY;
    }
    fprintf(stderr, "stage=stock-image available=%d\n", trusted_file(STOCK_ELF, S_IFREG));
    fprintf(stderr, "stage=dma-heap qseecom=%d qseecom-ta=%d\n",
            access("/dev/dma_heap/qcom,qseecom", F_OK) == 0,
            access("/dev/dma_heap/qcom,qseecom-ta", F_OK) == 0);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "--preflight") && strcmp(argv[1], "--check-once"))) {
        fprintf(stderr, "usage: piano-goodix-check --preflight|--check-once\n");
        return 64;
    }
    const struct rlimit lim = {0, 0};
    if (setrlimit(RLIMIT_CORE, &lim))
        return 1;
    int rc = preflight();
    fprintf(stderr, "stage=preflight rc=%d\n", rc);
    if (rc || !strcmp(argv[1], "--preflight"))
        return rc ? 1 : 0;

    int lock = open("/dev/smcinvoke", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (lock == -1 || flock(lock, LOCK_EX | LOCK_NB)) {
        fprintf(stderr, "stage=transport-lock errno=%d\n", errno);
        return 2;
    }
    if (check_control_device())
        return 2;
    alarm(45);
    fprintf(stderr, "stage=vendor-libraries begin\n");
    void *mink = dlopen(client_library, RTLD_NOW | RTLD_LOCAL);
    if (!mink) {
        fputs("stage=dlopen-client failed\n", stderr);
        return 3;
    }
    int (*client)(struct object *) = dlsym(mink, "TZCom_getClientEnvObject");
    if (!client) {
        fputs("stage=vendor-symbol failed\n", stderr);
        return 4;
    }
    void *lib = dlopen(HAL_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fputs("stage=dlopen-hal failed\n", stderr);
        return 4;
    }
    stock = dlsym(lib, "HMI");
    if (!stock || stock->tag != MODULE_TAG || stock->api != PIANO_API ||
        !stock->id || strcmp(stock->id, "fingerprint") ||
        !stock->author || strcmp(stock->author, "Goodix") ||
        !stock->methods || !stock->methods->open) {
        fputs("stage=hal-descriptor failed\n", stderr);
        return 5;
    }
    const struct vendor_session session = {client, stock_image, open_and_close};
    rc = check_session_once(&session);
    if (mapping)
        munmap(mapping, EXPECTED_SIZE);
    close(lock);
    fprintf(stderr, "stage=done rc=%d biometric_validation=NOT_PERFORMED\n", rc);
    return rc ? 6 : 0;
}
