#!/bin/sh
# Install the qcomtee-based Goodix gfpia fingerprint stack into OpenKylin.
#
# Usage: sudo ./install-qcomtee-fingerprint.sh <artifact-dir>
#
# <artifact-dir> is expected to contain (built from BigfootACA's
# xiaomi-piano-libfprint-gfpia + this repo):
#   qcomtee-fs-supplicant        - TA storage listener ("qcomtee-fs-supplicant" build)
#   xiaomi-fp-uio.ko             - UIO sensor driver (kernel/fp-driver/xiaomi-fp-uio.c)
#   piano_fp_overlay_uio.ko      - DT overlay with compatible "goodix,gf3656zs1"
#   piano_gfpia.so               - this dir's piano_gfpia.c, built by build-piano-gfpia.sh
#   firmware/                    - optional: gfpia.mdt gfpia.b00..b08 request-*.bin payload-*.bin
set -e
SRC="${1:?usage: $0 <artifact-dir>}"
HERE="$(cd "$(dirname "$0")" && pwd)"
O=/opt/piano-gfpia

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }

mkdir -p "$O" /var/lib/xiaomi-fingerprint /var/lib/piano-gfpia
install -m 755 "$SRC/qcomtee-fs-supplicant" "$O/"
install -m 644 "$SRC/xiaomi-fp-uio.ko" "$SRC/piano_fp_overlay_uio.ko" "$O/"

FW=/usr/lib/firmware/qcom/sm8750/xiaomi/piano-fp
if [ -d "$SRC/firmware" ]; then
    mkdir -p "$FW"
    cp -n "$SRC/firmware"/* "$FW"/ 2>/dev/null || true
fi
[ -f "$FW/gfpia.mdt" ] || echo "WARN: $FW/gfpia.mdt missing - copy gfpia.* from the modem partition + generated payloads" >&2

install -m 755 "$SRC/piano_gfpia.so" /usr/lib/biometric-authentication/drivers/piano_gfpia.so

install -m 644 "$HERE/piano-gfpia-modules.service" /etc/systemd/system/
install -m 644 "$HERE/piano-gfpia-supplicant.service" /etc/systemd/system/
mkdir -p /etc/systemd/system/biometric-authentication.service.d
install -m 644 "$HERE/biometric-authentication.service.d/piano-gfpia.conf" \
        /etc/systemd/system/biometric-authentication.service.d/piano-gfpia.conf

CONF=/etc/biometric-auth/biometric-drivers.conf
if [ -f "$CONF" ]; then
    cp -n "$CONF" "$CONF.bak.$(date +%s)"
    if grep -q '^\[piano_goodix\]' "$CONF"; then
        sed -i '/^\[piano_goodix\]/,/^$/ s/^Enable=true/Enable=false/' "$CONF"
    fi
    if ! grep -q '^\[piano_gfpia\]' "$CONF"; then
        printf '\n[piano_gfpia]\nEnable=true\nDriver=/usr/lib/biometric-authentication/drivers/piano_gfpia.so\n' >> "$CONF"
    fi
fi

pkill -f qcomtee-fs-supplicant 2>/dev/null || true
systemctl daemon-reload
systemctl enable piano-gfpia-modules.service piano-gfpia-supplicant.service >/dev/null 2>&1 || true
systemctl start piano-gfpia-supplicant.service
systemctl restart biometric-authentication
sleep 2
systemctl is-active piano-gfpia-supplicant.service biometric-authentication.service || true
echo "installed. Check device list: gdbus call --system --dest org.ukui.Biometric --object-path /org/ukui/Biometric --method org.ukui.Biometric.GetDevList"
