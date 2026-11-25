#!/bin/bash
# Turn our own kernel artifacts into an Android-format boot image set.
#
#   mk-bootimg.sh <kernel-artifact-dir> <out-dir> [cmdline]
#
# <kernel-artifact-dir> is what .github/workflows/kernel.yml uploads:
#     Image                 arch/arm64/boot/Image
#     sm8750-piano.dtb      arch/arm64/boot/dts/qcom/sm8750-piano.dtb
#     modules/lib/modules/<ver>/...
#     kernel-release        one line, e.g. 7.3.4-piano
#     config                the .config that produced it
#
# Produces boot.img + vendor_boot.img with header v4 (the format the piano
# bootloader expects, see docs/KERNEL-TRUTH.md §1.2/§1.4). No AVB signing: the
# device is unlocked (verifiedbootstate=orange) and the factory boot chain is
# not re-signed by us.
set -euo pipefail

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SRC=${1:?usage: mk-bootimg.sh <kernel-artifact-dir> <out-dir> [cmdline]}
OUT=${2:?}
CMDLINE=${3:-"root=PARTLABEL=linux_rootfs rootwait ro console=tty0 fbcon=map:0 console=ttyMSM0,115200n8"}

KREL=$(tr -d '[:space:]' < "$SRC/kernel-release")
[[ -n $KREL ]] || { echo "no kernel-release in $SRC" >&2; exit 1; }

mkdir -p "$OUT"
IMG="$SRC/Image"
DTB="$SRC/sm8750-piano.dtb"
[[ -f $DTB ]] || DTB="$SRC/dtb-prepared/piano-boot.dtb"
[[ -f $IMG ]] || { echo "missing $IMG" >&2; exit 1; }
[[ -f $DTB ]] || { echo "missing $DTB" >&2; exit 1; }

# initramfs: prefer what build-kali.sh generated inside the rootfs (it has the
# matching modules and Kali's udev-based PARTLABEL handling), fall back to a
# stock one if the caller passes INITRD.
INITRD=${INITRD:-}
RAMDISK_ARGS=()
if [[ -n $INITRD && -f $INITRD ]]; then
    RAMDISK_ARGS=(--ramdisk "$INITRD")
fi

python3 - "$IMG" > "$OUT/kernel-size.txt" <<'PY'
import os, sys
print(os.path.getsize(sys.argv[1]))
PY

# Always prefer the vendored AOSP tool. Ubuntu's mkbootimg package imports a
# 'gki' module that is not shipped, prints a traceback, and still exits 0
# without writing the image.
mkb() {
    if [ -f "$PROJECT/tools/mkbootimg.py" ]; then
        python3 "$PROJECT/tools/mkbootimg.py" "$@"
    elif command -v mkbootimg >/dev/null 2>&1; then
        mkbootimg "$@"
    else
        echo "mkbootimg not found (keep tools/mkbootimg.py)" >&2
        exit 1
    fi
}

# header v4 moved the generic ramdisk into init_boot and the vendor ramdisk into
# vendor_boot; mkbootimg therefore never writes a ramdisk payload for a v4 boot
# image, and passing --ramdisk silently produces ramdisk_size=0. The kernel then
# probes qcom_q6v5_pas before the root filesystem exists, cannot reach
# /lib/firmware, and ADSP/CDSP stay deferred forever - which in turn leaves
# PMIC glink unbound, the panel rails unclaimed, and the screen black about
# 30 s into boot while the system itself is alive.
#
# Upstream builds this image with header v2 for exactly the same reason
# (tools/build-boot.py passes --header_version 2 together with --ramdisk):
# v2 carries the ramdisk inside boot.img. Match it, and stay on v4 when there
# is no initramfs to pack.
BOOT_HEADER_VERSION=4
if [[ ${#RAMDISK_ARGS[@]} -gt 0 ]]; then
    BOOT_HEADER_VERSION=2
fi

# v2 also embeds the DTB inside boot.img; mkbootimg rejects an empty one.
DTB_ARGS=()
if [[ $BOOT_HEADER_VERSION -lt 3 ]]; then
    DTB_ARGS=(--dtb "$DTB")
fi

echo "== boot.img (kernel $KREL, header v$BOOT_HEADER_VERSION, ramdisk ${INITRD:-none})"
mkb \
    --header_version "$BOOT_HEADER_VERSION" \
    --kernel "$IMG" \
    "${RAMDISK_ARGS[@]}" \
    "${DTB_ARGS[@]}" \
    --cmdline "$CMDLINE" \
    --output "$OUT/boot.img"
[ -s "$OUT/boot.img" ] || { echo "mkbootimg produced no $OUT/boot.img" >&2; exit 1; }

# Never ship a boot image whose ramdisk we meant to include but lost: ADSP comes
# up from that initramfs, and a system that boots to a black screen is much
# harder to diagnose than a build that stops here.
if [[ ${#RAMDISK_ARGS[@]} -gt 0 ]]; then
    packed=$(python3 - "$OUT/boot.img" "$IMG" "$INITRD" "$BOOT_HEADER_VERSION" "$DTB" <<'PY'
import math, os, struct, sys
img, kernel, ramdisk, hver = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
dtb = sys.argv[5]

with open(img, 'rb') as fh:
    head = fh.read(0x2000)
ksize = struct.unpack('<I', head[8:12])[0]
rsize = struct.unpack('<I', head[16:20])[0]
page = struct.unpack('<I', head[36:40])[0]

# The header is authoritative: it says how much ramdisk the bootloader will
# read. Anything else is a heuristic about how mkbootimg pads sections.
if rsize == 0:
    sys.exit('boot.img header reports ramdisk_size 0 - the initramfs was dropped')
want_k, want_r = os.path.getsize(kernel), os.path.getsize(ramdisk)
if ksize != want_k or rsize != want_r:
    sys.exit(f'boot.img header has kernel={ksize} ramdisk={rsize}, '
             f'expected {want_k}/{want_r}')
actual = os.path.getsize(img)
if actual < page * (1 + math.ceil(ksize / page) + math.ceil(rsize / page)):
    sys.exit(f'boot.img is {actual} bytes, too small to contain the ramdisk')
print(rsize)
PY
) || exit 1
    echo "   ramdisk packed: $packed bytes"
fi

echo "== vendor_boot.img"
if [[ -f $OUT/vendor_boot.img ]]; then
    echo "   using the prebuilt known-good vendor_boot.img"
else
# 优先用仓库里那份**已知可启动**的载荷（kernel/vendor_boot/piano-vendor-boot-1.0.payload）：
# 它含参考项目 DTB + 极简 initramfs，是 2026-11-18 起实机验证过的那份。
# 拿产物里的新 DTB 现场拼一份是没验证过的——2026-11-23 就是这么把 vendor_boot_b
# 刷坏、连能启动的内核也起不来的。
KNOWN_GOOD="$PROJECT/kernel/vendor_boot/piano-vendor-boot-1.0.payload"
if [[ -f $KNOWN_GOOD ]]; then
    bash "$PROJECT/scripts/build-vendor-boot.sh" "$OUT/vendor_boot.img" >/dev/null
    echo "   using the known-good payload from kernel/vendor_boot/"
else
    echo "   WARN: kernel/vendor_boot/piano-vendor-boot-1.0.payload missing; building from the artifact DTB (unverified on hardware)"
    EMPTY=$(mktemp -d)
    (cd "$EMPTY" && printf '' | cpio -o -H newc 2>/dev/null | gzip -9) > "$OUT/vendor_ramdisk_empty.gz"
    mkb \
        --header_version 4 \
        --vendor_boot "$OUT/vendor_boot.img" \
        --dtb "$DTB" \
        --vendor_ramdisk "$OUT/vendor_ramdisk_empty.gz" \
        --vendor_cmdline "androidboot.hardware=qcom androidboot.memcg=1" \
        --pagesize 4096
    rm -f "$OUT/vendor_ramdisk_empty.gz"
    rmdir "$EMPTY" 2>/dev/null || true
fi
fi

# init_boot on Android 13+ carries the *generic* ramdisk and is concatenated
# with boot.img's ramdisk by the bootloader. We ship our initramfs in boot.img,
# so this one must be a valid but empty image — otherwise Android's /init would
# race ours.
echo "== init_boot.img (empty, valid header v4)"
EMPTY2=$(mktemp -d)
(cd "$EMPTY2" && printf '' | cpio -o -H newc 2>/dev/null | gzip -9) > "$OUT/init_boot_ramdisk.gz"
mkb \
    --header_version 4 \
    --ramdisk "$OUT/init_boot_ramdisk.gz" \
    --output "$OUT/init_boot.img"
[ -s "$OUT/init_boot.img" ] || { echo "mkbootimg produced no $OUT/init_boot.img" >&2; exit 1; }
rm -f "$OUT/init_boot_ramdisk.gz"
rmdir "$EMPTY2" 2>/dev/null || true

echo "== result"
for f in boot.img init_boot.img vendor_boot.img; do
    printf '%-18s %10s bytes\n' "$f" "$(stat -c %s "$OUT/$f")"
done
unpack_bootimg --boot_img "$OUT/boot.img" 2>/dev/null | sed -n '1,8p' || true