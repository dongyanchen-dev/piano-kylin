#!/bin/bash
# Runs inside the Kylin arm64 root filesystem (native aarch64 or qemu-user).
# Turns the ISO's live userland into an installed system on piano.
set -euo pipefail

STAGE=/tmp/piano-build
KREL=${KREL:?}
WITH_MESA=${WITH_MESA:-1}
WITH_THP=${WITH_THP:-1}
KYLIN_PASSWORD=${KYLIN_PASSWORD:-kylin}
KYLIN_USER=${KYLIN_USER:-}

export DEBIAN_FRONTEND=noninteractive
export LC_ALL=C

log() { printf '\n--- %s\n' "$*"; }

log "apt configuration"
mkdir -p /etc/apt/apt.conf.d
cat > /etc/apt/apt.conf.d/99-piano-build <<'EOF'
Acquire::Check-Valid-Until "false";
Acquire::AllowInsecureRepositories "true";
Acquire::AllowReleaseInfoChange "true";
EOF
# The ISO ships sources for Kylin's build farm (1-archive-proxy.internal and
# friends); they are unreachable outside that network.
rm -f /etc/apt/sources.list.d/*.list /etc/apt/sources.list.d/*.sources 2>/dev/null || true
cat > /etc/apt/sources.list <<'EOF'
deb http://archive.kylinos.cn/kylin/KYLIN-ALL 10.1 main restricted universe multiverse
EOF
cat > /usr/sbin/policy-rc.d <<'EOF'
#!/bin/sh
exit 101
EOF
chmod 0755 /usr/sbin/policy-rc.d

apt-get update

log "base build dependencies"
apt-get install -y --no-install-recommends \
    ca-certificates curl xz-utils git python3 \
    gcc-10 g++-10 make pkg-config libsystemd-dev

if [ "$WITH_MESA" = 1 ]; then
    log "Mesa 26 build dependencies"
    apt-get install -y --no-install-recommends \
        libssl-dev zlib1g-dev libffi-dev libbz2-dev libreadline-dev \
        libsqlite3-dev liblzma-dev libncurses-dev uuid-dev ninja-build \
        libx11-dev libxext-dev libxrandr-dev libxi-dev libxfixes-dev \
        libxxf86vm-dev libxcb1-dev libxcb-glx0-dev libxcb-shm0-dev libxcb-dri2-0-dev \
        libxcb-dri3-dev libxcb-present-dev libxcb-sync-dev libxcb-xfixes0-dev \
        libxcb-randr0-dev libxshmfence-dev libudev-dev libexpat1-dev libzstd-dev \
        libglvnd-dev bison flex cmake

    # 10.1's libx11-xcb-dev depends on the older libx11-xcb1 and would downgrade
    # the GFB ISO's 1.7.5. Unpack only the header/pc file instead: the soname is
    # stable, and Mesa just needs the header plus -lX11-xcb.
    log "libx11-xcb headers (no runtime downgrade)"
    xdir=/tmp/piano-x11xcb
    rm -rf "$xdir" && mkdir -p "$xdir/root"
    (cd "$xdir" && apt-get download -qq libx11-xcb-dev)
    if dpkg-deb -x "$xdir"/libx11-xcb-dev_*.deb "$xdir/root"; then
        cp -a "$xdir/root/usr/include/." /usr/include/
        pc=$(find "$xdir/root/usr/lib" -name x11-xcb.pc | head -n 1)
        multi=$(gcc-10 -print-multiarch 2>/dev/null || echo aarch64-linux-gnu)
        [ -n "$pc" ] && install -D -m 0644 "$pc" "/usr/lib/$multi/pkgconfig/x11-xcb.pc"
        # libx11-xcb1 ships only libX11-xcb.so.1, but EGL links with
        # -lX11-xcb, which needs the unversioned dev name.
        if [ ! -e "/usr/lib/$multi/libX11-xcb.so" ]; then
            real=$(readlink -f "/usr/lib/$multi/libX11-xcb.so.1" 2>/dev/null || true)
            [ -n "$real" ] && ln -sf "$(basename "$real")" "/usr/lib/$multi/libX11-xcb.so"
        fi
        pkg-config --modversion x11-xcb || true
    else
        echo "WARN: could not unpack libx11-xcb-dev; Mesa may fail" >&2
    fi
    rm -rf "$xdir"
fi

log "remove live-media leftovers"
rm -f /etc/initramfs-tools/conf.d/default-boot-to-casper.conf \
      /etc/initramfs-tools/conf.d/live-build.conf \
      /etc/initramfs-tools/conf.d/resume \
      /etc/casper.conf 2>/dev/null || true
rm -f /etc/lightdm/lightdm.conf.d/*casper* /etc/lightdm/lightdm.conf.d/*live* 2>/dev/null || true
sed -i 's/^MODULES=.*/MODULES=list/' /etc/initramfs-tools/initramfs.conf
sed -i 's/^COMPRESS=.*/COMPRESS=gzip/' /etc/initramfs-tools/initramfs.conf
# zram: useful early swap, and it makes mkinitramfs copy at least one real
# module (Kylin's hidden_dep_add_modules() scans the temporary kernel/ dir).
printf 'zram\n' > /etc/initramfs-tools/modules
mkdir -p /etc/initramfs-tools/hooks
cat > /etc/initramfs-tools/hooks/piano-firmware <<'HOOK'
#!/bin/sh
PREREQ=""
prereqs() { echo "$PREREQ"; }
case "$1" in prereqs) prereqs; exit 0 ;; esac
. /usr/share/initramfs-tools/hook-functions
mkdir -p "${DESTDIR}/lib/firmware/qcom"
cp -a /lib/firmware/qcom/gen80000_* "${DESTDIR}/lib/firmware/qcom/" 2>/dev/null || true
HOOK
chmod 0755 /etc/initramfs-tools/hooks/piano-firmware

log "identity and fstab"
printf 'kylin-piano\n' > /etc/hostname
sed -i '/kylin-piano/d' /etc/hosts
printf '127.0.0.1 localhost\n127.0.1.1 kylin-piano\n::1 localhost ip6-localhost ip6-loopback\n' > /etc/hosts
cat > /etc/fstab <<'EOF'
# Xiaomi Pad 8 Pro (piano), dual boot: Android keeps `userdata`, Linux lives in
# `linux_rootfs` (60 GiB on the 512 GB model, carved out of the old userdata
# range by the mainline installer).  The initramfs mounts root from the kernel
# cmdline; this entry is for tools that read fstab.
PARTLABEL=linux_rootfs / ext4 defaults,noatime 0 1
EOF

log "kernel modules and firmware"
mkdir -p /lib/firmware
cp -a "$STAGE/firmware/." /lib/firmware/
mkdir -p "/lib/modules/$KREL"
cp -a "$STAGE/kernel/modules/lib/modules/$KREL/." "/lib/modules/$KREL/"
install -m 0644 "$STAGE/kernel/config" "/boot/config-$KREL"
# The pinned kernel artifact carries kernel/ and extra/ only.  depmod rebuilds
# modules.dep/alias/symbols, but modules.builtin and modules.order come from
# the kernel build and are missing; Kylin's mkinitramfs copies them and its
# hidden_dep_add_modules() reads them.  Empty files are valid here because the
# drivers this initramfs needs (UFS, ext4, MSM) are built into the kernel.
for meta in modules.builtin modules.order; do
    [ -e "/lib/modules/$KREL/$meta" ] || : > "/lib/modules/$KREL/$meta"
done
depmod -a "$KREL"
cat > /etc/modules-load.d/piano.conf <<'EOF'
uinput
v4l2loopback
EOF

log "device support (udev, services, scripts)"
install -d /etc/udev/rules.d /usr/libexec/piano /usr/lib/piano /etc/piano
for rule in 60-piano-input-video.rules 70-piano-input-uaccess.rules 71-piano.rules \
            80-piano-charging.rules 90-piano-internal-storage.rules 90-piano-ipados.rules; do
    [ -f "$STAGE/device/$rule" ] && install -m 0644 "$STAGE/device/$rule" "/etc/udev/rules.d/$rule"
done

install -m 0755 "$STAGE/device/piano-grow" /usr/libexec/piano/piano-grow
install -m 0644 "$STAGE/device/piano-grow.service" /etc/systemd/system/piano-grow.service
install -m 0755 "$STAGE/device/piano-thp-calibrate" /usr/libexec/piano/piano-thp-calibrate
install -m 0644 "$STAGE/device/piano-thp-calibrate.service" /etc/systemd/system/piano-thp-calibrate.service
install -m 0644 "$STAGE/device/piano-thp.service" /etc/systemd/system/piano-thp.service
install -m 0755 "$STAGE/vendor/extract-thp-calibration.py" /usr/lib/piano/extract-thp-calibration.py
install -m 0755 "$STAGE/device/piano-audio-routing" /usr/libexec/piano/piano-audio-routing
install -m 0755 "$STAGE/device/piano-usbotg" /usr/local/bin/piano-usbotg
install -m 0644 "$STAGE/device/piano-usbotg.service" /etc/systemd/system/piano-usbotg.service
install -m 0644 "$STAGE/device/90-piano-altmode.conf" /etc/modules-load.d/90-piano-altmode.conf
install -m 0644 "$STAGE/device/90-piano-video.conf" /etc/modules-load.d/90-piano-video.conf
if [ -f "$STAGE/device/50-piano-sleep.conf" ]; then
    install -d /etc/systemd/sleep.conf.d
    install -m 0644 "$STAGE/device/50-piano-sleep.conf" /etc/systemd/sleep.conf.d/50-piano-sleep.conf
fi
if [ -f "$STAGE/device/piano-charging.service" ]; then
    install -m 0644 "$STAGE/device/piano-charging.service" /etc/systemd/system/piano-charging.service
fi

cat > /etc/systemd/system/piano-audio-routing.service <<'EOF'
[Unit]
Description=Piano speaker routing
After=sound.target
ConditionPathExists=/proc/asound/cards
[Service]
Type=oneshot
ExecStart=/usr/libexec/piano/piano-audio-routing
RemainAfterExit=yes
[Install]
WantedBy=multi-user.target
EOF

install -d /usr/share/alsa/ucm2 /etc/alsa/conf.d
cp -a "$STAGE/vendor/audio/ucm2/." /usr/share/alsa/ucm2/
chmod -R a+rX /usr/share/alsa/ucm2
if [ -f "$STAGE/device/99-piano-stereo.conf" ]; then
    install -m 0644 "$STAGE/device/99-piano-stereo.conf" /etc/alsa/conf.d/99-piano-stereo.conf
fi

log "user account"
USER_NAME=$KYLIN_USER
if [ -z "$USER_NAME" ] && id kylin >/dev/null 2>&1; then
    USER_NAME=kylin
fi
if [ -z "$USER_NAME" ]; then
    USER_NAME=$(awk -F: '$3 >= 1000 && $3 < 60000 { print $1; exit }' /etc/passwd)
fi
[ -n "$USER_NAME" ] || USER_NAME=kylin
if ! id "$USER_NAME" >/dev/null 2>&1; then
    useradd -m -s /bin/bash "$USER_NAME"
fi
for group in sudo adm audio video plugdev netdev dialout render; do
    getent group "$group" >/dev/null && usermod -aG "$group" "$USER_NAME" || true
done
# Kylin's pam_pwquality rejects the short default password through chpasswd.
# Write the SHA-512 hash directly; the account still works with `passwd` later.
hash=$(openssl passwd -6 "$KYLIN_PASSWORD")
if ! printf '%s:%s\n' "$USER_NAME" "$hash" | chpasswd -e; then
    usermod -p "$hash" "$USER_NAME"
fi
install -d -o "$USER_NAME" -g "$USER_NAME" "/home/$USER_NAME" 2>/dev/null || true

install -d /etc/lightdm/lightdm.conf.d
cat > /etc/lightdm/lightdm.conf.d/60-piano-autologin.conf <<EOF
[Seat:*]
autologin-user=$USER_NAME
autologin-user-timeout=0
EOF

log "battery care switch"
install -m 0755 "$STAGE/device/power-management/piano-charge-limit" /usr/local/bin/piano-charge-limit
install -m 0755 "$STAGE/device/power-management/piano-charge-limit-show" /usr/local/bin/piano-charge-limit-show
install -Dm 0440 "$STAGE/device/power-management/50-piano-charge-limit.sudoers" \
    /etc/sudoers.d/50-piano-charge-limit
install -Dm 0644 "$STAGE/device/power-management/piano-charge-limit.desktop" \
    /usr/share/applications/piano-charge-limit.desktop
install -d -o "$USER_NAME" -g "$USER_NAME" "/home/$USER_NAME/Desktop"
install -m 0755 -o "$USER_NAME" -g "$USER_NAME" \
    "$STAGE/device/power-management/piano-charge-limit.desktop" \
    "/home/$USER_NAME/Desktop/piano-charge-limit.desktop"

log "enable services"
systemctl enable ssh lightdm piano-grow piano-thp-calibrate piano-usbotg piano-audio-routing 2>/dev/null || true
systemctl enable lightdm 2>/dev/null || true
ln -sf /etc/systemd/system/piano-charging.service /etc/systemd/system/multi-user.target.wants/piano-charging.service 2>/dev/null || true
systemctl set-default graphical.target 2>/dev/null || true
systemctl disable ufw xrdp 2>/dev/null || true
DEBIAN_FRONTEND=noninteractive dpkg-reconfigure openssh-server >/dev/null 2>&1 || true
install -d /etc/ssh/sshd_config.d
printf 'PermitRootLogin no\n' > /etc/ssh/sshd_config.d/10-piano.conf
cat > /etc/systemd/system/piano-ssh-keys.service <<'EOF'
[Unit]
Description=Generate SSH host keys on first boot
Before=ssh.service
ConditionPathExists=!/etc/ssh/ssh_host_ed25519_key
[Service]
Type=oneshot
ExecStart=/usr/bin/ssh-keygen -A
[Install]
WantedBy=multi-user.target
EOF
systemctl enable piano-ssh-keys 2>/dev/null || true

log "piano-thp userspace (touch)"
if [ "$WITH_THP" = 1 ]; then
    if ! make -C "$STAGE/device/piano-thp" -j"$(nproc)" \
            CXX=g++-10 OUT=build JSON_INCLUDE="$STAGE"             CXXFLAGS="-O2 -std=c++20 -Wall -Wextra -MMD -MP"; then
        echo "WARN: piano-thp build failed; touch will not work" >&2
    else
        install -m 0755 "$STAGE/device/piano-thp/build/piano-thp-live" /usr/libexec/piano/piano-thp-live
    fi
else
    echo "WITH_THP=0: touch daemon not built"
fi

log "camera (CAMSS -> v4l2loopback)"
if [ -f "$STAGE/device/camera/piano-camerad.c" ] && [ -f "$STAGE/scripts/build-piano-camera.sh" ]; then
    if CC=gcc-10 bash "$STAGE/scripts/build-piano-camera.sh" /; then
        install -m 0644 "$STAGE/device/piano-camerad.service" /etc/systemd/system/piano-camerad.service
        systemctl enable piano-camerad 2>/dev/null || true
    else
        echo "WARN: piano-camerad build failed; camera stays unavailable" >&2
    fi
else
    echo "WARN: camera sources missing from the staging tree" >&2
fi

log "graphics"
if [ "$WITH_MESA" = 1 ]; then
    if ! bash "$STAGE/build-mesa-kylin.sh"; then
        echo "WARN: Mesa 26 build failed; keeping Kylin Mesa 20 (llvmpipe fallback)" >&2
    fi
else
    echo "WITH_MESA=0: keeping Kylin Mesa 20 (llvmpipe fallback)"
fi

# Keep the Mesa build script and its patches on the installed system, so the
# GPU stack can be rebuilt on the tablet itself (see docs/BUILD.md).
install -d -m 0755 /opt/piano/tools
install -m 0755 "$STAGE/build-mesa-kylin.sh" /opt/piano/tools/
if [ -d "$STAGE/vendor/mesa" ]; then
    install -d -m 0755 /opt/piano/tools/vendor/mesa
    cp -a "$STAGE/vendor/mesa/." /opt/piano/tools/vendor/mesa/
fi

log "initramfs"
rm -rf "/var/lib/initramfs-tools/$KREL" 2>/dev/null || true
mkinitramfs -o "/boot/initrd.img-$KREL" "$KREL"

log "cleanup"
apt-get clean
rm -rf /var/lib/apt/lists/* /var/cache/apt/* /tmp/piano-build /tmp/piano-mesa \
       /root/.cache /usr/sbin/policy-rc.d /etc/apt/apt.conf.d/99-piano-build
rm -f /etc/resolv.conf
ln -sf /run/NetworkManager/resolv.conf /etc/resolv.conf
truncate -s 0 /etc/machine-id
rm -f /var/lib/dbus/machine-id
ln -s /etc/machine-id /var/lib/dbus/machine-id
rm -f /etc/ssh/ssh_host_*
rm -f /var/lib/piano-root-grown
echo "chroot setup complete: user=$USER_NAME kernel=$KREL"
