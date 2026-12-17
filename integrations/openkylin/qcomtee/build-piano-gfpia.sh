#!/bin/sh
# Build piano_gfpia.so (biometric-authentication driver plugin) on the tablet.
#
# Inputs (defaults assume the working layout used during bring-up):
#   SRC   - BigfootACA gfpia sources: gfpia.c gfpia-tee.c gfpia.h tee.h
#   INC   - the qcomtee / object-invoke headers (tee.h etc.)
#   BIO   - libbiometric headers (biometric_common.h, biometric_version.h)
#   GLIB  - glib-2.0 dev headers (only needed by biometric_common.h)
#
# On Kylin the libc6-dev/glib dev debs can be unpacked without installing:
#   apt-get download libc6-dev libglib2.0-dev
#   dpkg-deb -x libc6-dev_*.deb /tmp/hdr/libc && dpkg-deb -x libglib2.0-dev_*.deb /tmp/hdr/g
set -e
SRC="${SRC:-/tmp/gfpia}"
INC="${INC:-$SRC}"
BIO="${BIO:-/home/kylin/桌面/指纹移植/build/kylin-bio-abi/usr/include/libbiometric}"
GLIB="${GLIB:-/tmp/hdr/g/usr}"
LIBC="${LIBC:-/tmp/hdr/libc/usr}"
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${OUT:-/tmp/piano_gfpia.so}"

# stubs: the plugin does not use libusb; only the framework header mentions it
mkdir -p /tmp/pginc/linux
[ -f /tmp/pginc/libusb.h ] || echo 'typedef struct libusb_device_handle libusb_device_handle;' > /tmp/pginc/libusb.h

gcc -shared -fPIC -O2 -Wall -I"$SRC" -I"$INC" -I/tmp/pginc -I"$BIO" \
  -isystem "$LIBC/include" -isystem "$LIBC/include/aarch64-linux-gnu" \
  -I"$GLIB/include/glib-2.0" -I"$GLIB/include/gio-unix-2.0" \
  -I"$GLIB/lib/aarch64-linux-gnu/glib-2.0/include" \
  -B"$LIBC/lib/aarch64-linux-gnu" -L"$LIBC/lib/aarch64-linux-gnu" \
  "$HERE/piano_gfpia.c" "$SRC/gfpia.c" "$SRC/gfpia-tee.c" -o "$OUT"
echo "built $OUT"
