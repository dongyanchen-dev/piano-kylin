#!/bin/bash
# Flash Kylin Desktop V10 onto a Xiaomi Pad 8 Pro (piano) from the bootloader.
#   ./flash-piano.sh --serial <SERIAL> --dir . --yes [--slot a|b|current]
#                    [--boot-only]
#
# 双系统：Android 仍在 `userdata`，Linux 在 `linux_rootfs`（mainline 安装器从
# 原 userdata 范围里切出来的分区；512 GB 机型 60 GiB）。本脚本只写当前槽的
# boot/init_boot/vendor_boot 和 `linux_rootfs`，**绝不擦写 `userdata`**，也不改
# GPT。`ipados`（UniXNU）、`linux_data`、`dtbo`、`vbmeta`、`persist`、基带和
# 标定分区同样不动。
#
# --boot-only：只写 boot（换内核时用）。vendor_boot 里是 DTB + vendor ramdisk，
# 换内核不需要动它；2026-11-23 就是因为顺手刷了 vendor_boot，连能启动的内核也起不来。
#
# Writes the A/B slot the device is currently booting by default. Units updated
# to newer HyperOS builds may be running from slot B, so the slot is detected
# and printed instead of hard-coded.
set -euo pipefail

SERIAL=''
DIR='.'
SLOT='current'
YES=0
BOOT_ONLY=0
PARTITION=linux_rootfs
ALLOW_USERDATA=0
while (($#)); do
    case "$1" in
        --serial) SERIAL=$2; shift 2 ;;
        --dir) DIR=$2; shift 2 ;;
        --slot) SLOT=$2; shift 2 ;;
        --partition) PARTITION=$2; shift 2 ;;
        --allow-userdata) ALLOW_USERDATA=1; shift ;;
        --yes) YES=1; shift ;;
        --boot-only) BOOT_ONLY=1; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

[[ -n "$SERIAL" ]] || {
    echo 'usage: flash-piano.sh --serial <SERIAL> [--dir DIR] [--slot current|a|b] [--boot-only] --yes' >&2
    exit 2
}
cd "$DIR"

if [[ "$PARTITION" == userdata && $ALLOW_USERDATA -eq 0 ]]; then
    cat >&2 <<'EOF'
refusing: `userdata` is the Android partition in the dual-boot layout.
This image is meant for `linux_rootfs`; writing userdata would destroy Android.
If you really want a single-system install, pass --partition userdata --allow-userdata.
EOF
    exit 1
fi

product=$(fastboot -s "$SERIAL" getvar product 2>&1 | sed -n 's/^product: //p' | head -n 1)
[[ "$product" == piano ]] || { echo "refusing: product is '$product', expected 'piano'" >&2; exit 1; }
current=$(fastboot -s "$SERIAL" getvar current-slot 2>&1 | sed -n 's/^current-slot: //p' | head -n 1)
[[ "$SLOT" == current ]] && SLOT=$current
case "$SLOT" in a|b) ;; *) echo "cannot determine slot (got '$SLOT')" >&2; exit 1 ;; esac
echo "product: $product   current slot: $current   writing slot: $SLOT"

part_size() {
    fastboot -s "$SERIAL" getvar "partition-size:$1" 2>&1 \
        | sed -n "s/^partition-size:$1: //p" | head -n 1
}

size=$(part_size "$PARTITION")
if [[ -z "$size" ]]; then
    cat >&2 <<EOF
refusing: partition '$PARTITION' does not exist on the device.
Run the mainline installer (or bring over the Kali layout) first: it splits the
old userdata range into userdata (Android), linux_rootfs (Linux) and linux_data,
without touching Android. This script does not edit the GPT.
EOF
    exit 1
fi
echo "root partition: $PARTITION ($size)"
android=$(part_size userdata)
echo "android userdata: ${android:-absent} (never written by this script)"

NEEDED='boot.img'
(( BOOT_ONLY )) || NEEDED="$NEEDED init_boot.img vendor_boot.img root.sparse.img"
for f in $NEEDED; do
    [[ -f "$f" ]] || { echo "missing $f in $PWD" >&2; exit 1; }
done

if (( ! YES )); then
    echo "This writes boot_$SLOT/init_boot_$SLOT/vendor_boot_$SLOT"
    if (( BOOT_ONLY )); then
        echo "and only replaces the kernel; the existing root filesystem stays."
    else
        echo "and ERASES + rewrites $PARTITION with the Kylin root filesystem."
        echo "Android in userdata stays as it is."
    fi
    echo "Keep a copy of the current boot set first: adb pull before leaving Android."
    read -r -p "Type ERASE to continue: " answer
    [[ "$answer" == ERASE ]] || { echo 'aborted'; exit 1; }
fi

ipados=$(part_size ipados)
echo "ipados partition size: ${ipados:-unknown} (never written by this script)"

fastboot -s "$SERIAL" --slot "$SLOT" flash boot boot.img
if (( BOOT_ONLY )); then
    echo '--boot-only: 保留现有 vendor_boot（DTB）与 rootfs，只换了内核。'
else
    fastboot -s "$SERIAL" --slot "$SLOT" flash init_boot init_boot.img
    fastboot -s "$SERIAL" --slot "$SLOT" flash vendor_boot vendor_boot.img
    if ! fastboot -s "$SERIAL" erase "$PARTITION"; then
        echo "warn: erase $PARTITION failed; flashing the sparse image over it" >&2
    fi
    fastboot -s "$SERIAL" flash "$PARTITION" root.sparse.img
fi
fastboot -s "$SERIAL" reboot
echo "Kylin is booting from slot $SLOT with root=PARTLABEL=$PARTITION."
echo "First boot grows the 16 GiB root filesystem to the whole $PARTITION partition."
echo "Android (userdata) was not touched; UniXNU (ipados) was not touched."
