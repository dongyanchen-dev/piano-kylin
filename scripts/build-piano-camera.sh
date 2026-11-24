#!/bin/bash
# Rebuild piano-camerad from the sources vendored in device/camera/ and install
# it over the packaged binary.
#
#   scripts/build-piano-camera.sh <rootfs>     image build (called from the chroot)
#   scripts/build-piano-camera.sh --local      on the tablet, as root
#
# Kylin ships no piano-camera deb, so this script also provides the pieces the
# deb used to: the daemon, the torch cleanup helper and the v4l2loopback module
# options.  The CAMSS/venus drivers and v4l2loopback itself come from the pinned
# kernel tree.
set -euo pipefail

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SRC="$PROJECT/device/camera"
CC=${CC:-$(command -v gcc-10 || command -v gcc)}
OUT="$PROJECT/.work/camera"

TARGET=${1:?usage: build-piano-camera.sh <rootfs>|--local}

step() { echo; echo "===== CAMERA: $* ====="; }

step "build piano-camerad from the vendored upstream source"
mkdir -p "$OUT"
"$CC" -O2 -Wall -Wextra -o "$OUT/piano-camerad" \
    "$SRC/piano-camerad.c" "$SRC/photo-timing.c" -lm
ls -l "$OUT/piano-camerad"

install_into() {
    local root=$1
    install -Dm 0755 "$OUT/piano-camerad" "$root/usr/lib/piano/piano-camerad"
    install -Dm 0755 "$SRC/piano-camera-light-off" "$root/usr/lib/piano/piano-camera-light-off"
    install -Dm 0644 "$SRC/v4l2loopback.conf" \
        "$root/usr/lib/modprobe.d/piano-camera-loopback.conf"
    # Harmless on PulseAudio systems; needed if Kylin is switched to PipeWire.
    install -Dm 0644 "$SRC/50-piano-camera.conf" \
        "$root/etc/wireplumber/wireplumber.conf.d/50-piano-camera.conf"
}

if [[ $TARGET == --local ]]; then
    [[ $(id -u) -eq 0 ]] || { echo '--local needs root' >&2; exit 1; }
    install_into ""
    systemctl restart piano-camerad
    step "installed locally; piano-camerad restarted"
else
    install_into "$TARGET"
    step "installed into $TARGET"
fi
