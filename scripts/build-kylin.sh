#!/usr/bin/env bash
# Build a bootable Kylin Desktop V10 (GFB 2207, arm64) image for Xiaomi Pad 8 Pro.
#
# The Kylin root filesystem is the ISO's own casper/filesystem.squashfs, written
# out unchanged. Only what an installer would do (hostname/user/fstab/initramfs)
# and the piano device layer (kernel, firmware, touch daemon, GPU stack) are
# added, so the userland stays the original distribution.
#
#   sudo bash scripts/build-kylin.sh
#   sudo WITH_MESA=0 WITH_THP=0 bash scripts/build-kylin.sh   # fast boot test
set -euo pipefail

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CONFIG="$PROJECT/configs/piano.json"
INPUTS=${INPUTS:-"$PROJECT/inputs"}
OUT=${OUT_DIR:-"$PROJECT/out"}
WORK=${WORK_DIR:-"$PROJECT/.work"}
ROOT_IMG="$WORK/root.img"
ROOTFS="$WORK/rootfs"
MNT="$WORK/mnt"
STAGE="$MNT/tmp/piano-build"
SQ="$WORK/filesystem.squashfs"

ROOT_SIZE=${ROOT_SIZE:-$(python3 - "$CONFIG" <<'PY'
import json,sys; print(json.load(open(sys.argv[1]))['images']['root_size'])
PY
)}
WITH_MESA=${WITH_MESA:-1}
WITH_THP=${WITH_THP:-1}
KYLIN_USER=${KYLIN_USER:-}
KYLIN_PASSWORD=${KYLIN_PASSWORD:-kylin}
RECREATE=${RECREATE:-0}

KREL=$(tr -d '[:space:]' < "$INPUTS/kernel/kernel-release")
[ -n "$KREL" ] || { echo 'missing inputs; run scripts/fetch-inputs.sh' >&2; exit 1; }

SUDO=''
[ "$(id -u)" -ne 0 ] && SUDO=sudo
command -v mkfs.ext4 >/dev/null || { echo 'e2fsprogs missing' >&2; exit 1; }
command -v unsquashfs >/dev/null || { echo 'squashfs-tools missing' >&2; exit 1; }
command -v img2simg >/dev/null || { echo 'img2simg missing (android-sdk-libsparse-utils)' >&2; exit 1; }

step() { printf '\n===== %s =====\n' "$*"; }
mkdir -p "$OUT" "$WORK" "$MNT"

cleanup() {
    set +e
    for m in "$MNT/dev/pts" "$MNT/dev" "$MNT/proc" "$MNT/sys" "$MNT"; do
        $SUDO umount "$m" >/dev/null 2>&1
    done
}
trap cleanup EXIT

step "inputs"
for f in kylin.iso kernel/Image kernel/config "kernel/modules/lib/modules/$KREL" \
         firmware/usr/lib/firmware json.hpp boot-ram-maintenance.img; do
    [ -e "$INPUTS/$f" ] || { echo "missing inputs/$f (run scripts/fetch-inputs.sh)" >&2; exit 1; }
done

if [ -f "$ROOT_IMG" ] && [ "$RECREATE" != 1 ]; then
    step "reusing existing root image $ROOT_IMG"
else
    step "extract casper/filesystem.squashfs from the ISO"
    if [ ! -s "$SQ" ]; then
        xorriso -osirrox on -indev "$INPUTS/kylin.iso" \
            -extract /casper/filesystem.squashfs "$SQ" >/dev/null
    fi
    [ "$(stat -c %s "$SQ")" -gt 3000000000 ] || { echo 'squashfs extraction looks wrong' >&2; exit 1; }

    step "unsquashfs (original Kylin userland)"
    if [ ! -d "$ROOTFS" ]; then
        unsquashfs -no-progress -d "$ROOTFS" "$SQ" >/dev/null
    fi

    step "create ext4 root image ($ROOT_SIZE)"
    rm -f "$ROOT_IMG"
    truncate -s "$ROOT_SIZE" "$ROOT_IMG"
    mkfs.ext4 -F -L kylin-piano -O '^metadata_csum_seed,^orphan_file' "$ROOT_IMG" >/dev/null
    $SUDO mount -o loop "$ROOT_IMG" "$MNT"
    $SUDO rsync -aHAX --numeric-ids "$ROOTFS"/ "$MNT"/
    $SUDO umount "$MNT"
    # The extracted tree is only needed for the copy; reclaim ~8 GB.
    rm -rf "$ROOTFS" "$SQ"
fi

step "mount image and prepare chroot"
$SUDO mount -o loop "$ROOT_IMG" "$MNT"
$SUDO mount --bind /dev "$MNT/dev"
$SUDO mount -t devpts devpts "$MNT/dev/pts" 2>/dev/null || true
$SUDO mount -t proc proc "$MNT/proc"
$SUDO mount -t sysfs sysfs "$MNT/sys"
# 127.0.0.53 is systemd-resolved on the *host*; inside the chroot it is dead.
# The Kylin rootfs ships /etc/resolv.conf as a symlink to
# /run/systemd/resolve/resolv.conf; writing through it would hit the host file.
$SUDO rm -f "$MNT/etc/resolv.conf"
dns=/etc/resolv.conf
if grep -q '127\.0\.0\.53' "$dns" 2>/dev/null && [ -s /run/systemd/resolve/resolv.conf ]; then
    dns=/run/systemd/resolve/resolv.conf
fi
if ! grep -qE '^nameserver [0-9]' "$dns" 2>/dev/null || grep -q '127\.0\.0\.53' "$dns" 2>/dev/null; then
    $SUDO sh -c "printf 'nameserver 1.1.1.1\nnameserver 8.8.8.8\n' > '$MNT/etc/resolv.conf'"
else
    $SUDO cp -L "$dns" "$MNT/etc/resolv.conf"
fi

if [ "$(uname -m)" != aarch64 ]; then
    QEMU=$(command -v qemu-aarch64-static || true)
    [ -n "$QEMU" ] || { echo 'qemu-aarch64-static missing; apt install qemu-user-static binfmt-support' >&2; exit 1; }
    $SUDO install -m 0755 "$QEMU" "$MNT/usr/bin/qemu-aarch64-static"
fi

$SUDO rm -rf "$STAGE"
$SUDO mkdir -p "$STAGE/kernel" "$STAGE/firmware" "$STAGE/nlohmann"
$SUDO cp -a "$INPUTS/kernel/." "$STAGE/kernel/"
$SUDO cp -a "$INPUTS/firmware/usr/lib/firmware/." "$STAGE/firmware/"
$SUDO cp -a "$PROJECT/device" "$STAGE/device"
$SUDO cp -a "$PROJECT/vendor" "$STAGE/vendor"
$SUDO cp "$PROJECT/scripts/chroot-setup.sh" "$PROJECT/scripts/build-mesa-kylin.sh" "$STAGE/"
# The camera script derives the project root from its own path (scripts/..),
# so keep that layout inside the staging tree.
$SUDO mkdir -p "$STAGE/scripts"
$SUDO cp "$PROJECT/scripts/build-piano-camera.sh" "$STAGE/scripts/"
$SUDO cp "$INPUTS/json.hpp" "$STAGE/nlohmann/json.hpp"
if [ "$WITH_MESA" = 1 ]; then
    $SUDO cp "$INPUTS/$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["inputs"]["mesa"]["asset"])' "$CONFIG")" "$STAGE/"
    $SUDO cp "$INPUTS/$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["inputs"]["libdrm"]["asset"])' "$CONFIG")" "$STAGE/"
    $SUDO cp "$INPUTS/$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["inputs"]["python"]["asset"])' "$CONFIG")" "$STAGE/"
    $SUDO cp "$INPUTS/$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["inputs"]["glslang"]["asset"])' "$CONFIG")" "$STAGE/"
fi

step "chroot: Kylin install + piano device layer"
$SUDO chroot "$MNT" /usr/bin/env -i \
    PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    HOME=/root TERM=xterm LC_ALL=C DEBIAN_FRONTEND=noninteractive \
    KREL="$KREL" WITH_MESA="$WITH_MESA" WITH_THP="$WITH_THP" \
    KYLIN_USER="$KYLIN_USER" KYLIN_PASSWORD="$KYLIN_PASSWORD" \
    /bin/bash /tmp/piano-build/chroot-setup.sh

[ -s "$MNT/boot/initrd.img-$KREL" ] || { echo 'initramfs was not generated' >&2; exit 1; }
$SUDO cp "$MNT/boot/initrd.img-$KREL" "$OUT/initrd.img-$KREL"

step "unmount and check filesystem"
cleanup
trap - EXIT
$SUDO e2fsck -fy "$ROOT_IMG" >/dev/null 2>&1 || true

step "root.sparse.img"
rm -f "$OUT/root.sparse.img"
img2simg "$ROOT_IMG" "$OUT/root.sparse.img"
rm -f "$ROOT_IMG"

step "boot images"
# Always build vendor_boot from the in-repo known-good payload: the 2026-11-23
# incident was a freshly assembled DTB + 44-byte ramdisk that bricked boot.
bash "$PROJECT/scripts/build-vendor-boot.sh" "$OUT/vendor_boot.img"
cp "$INPUTS/boot-ram-maintenance.img" "$OUT/boot-ram-maintenance.img"
# Dual boot: Android keeps `userdata`; Linux lives in `linux_rootfs`.
CMDLINE=${CMDLINE:-"root=PARTLABEL=linux_rootfs rootwait ro console=tty0 fbcon=map:0 console=ttyMSM0,115200n8 systemd.gpt_auto=0"}
INITRD="$OUT/initrd.img-$KREL" bash "$PROJECT/scripts/mk-bootimg.sh" "$INPUTS/kernel" "$OUT" "$CMDLINE"
for f in boot.img init_boot.img vendor_boot.img; do
    [ -s "$OUT/$f" ] || { echo "boot image $f missing after mk-bootimg.sh" >&2; exit 1; }
done
[ "$(stat -c %s "$OUT/vendor_boot.img")" -eq 100663296 ] || {
    echo "vendor_boot.img is not a full 96 MiB partition image" >&2; exit 1; }
[ "$(stat -c %s "$OUT/boot.img")" -gt 1000000 ] || {
    echo "boot.img looks too small" >&2; exit 1; }

step "manifest"
cp "$INPUTS/kernel/kernel-build-manifest.json" "$OUT/kernel-build-manifest.json"
cp "$PROJECT/scripts/flash-piano.sh" "$OUT/flash-piano.sh"
if [ -f "$PROJECT/docs/INSTALL.md" ]; then cp "$PROJECT/docs/INSTALL.md" "$OUT/INSTALL.md"; fi
python3 - "$OUT" "$KREL" "$ROOT_SIZE" "$WITH_MESA" "$WITH_THP" <<'PY'
import hashlib, json, os, sys, time
out, krel, size, mesa, thp = sys.argv[1:]
files = {}
for name in sorted(os.listdir(out)):
    path = os.path.join(out, name)
    if not os.path.isfile(path) or name in ('SHA256SUMS', 'manifest.json'):
        continue
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(8 << 20), b''):
            h.update(block)
    files[name] = {'size': os.path.getsize(path), 'sha256': h.hexdigest()}
with open(os.path.join(out, 'SHA256SUMS'), 'w', encoding='utf-8') as f:
    for name, meta in files.items():
        f.write(f"{meta['sha256']}  {name}\n")
json.dump({'built': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
           'kernel': krel, 'root_size': size, 'with_mesa': mesa == '1',
           'with_thp': thp == '1', 'files': files},
          open(os.path.join(out, 'manifest.json'), 'w', encoding='utf-8'), indent=2)
PY

step "done"
ls -lh "$OUT"
