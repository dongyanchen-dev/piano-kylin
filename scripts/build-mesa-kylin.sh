#!/bin/bash
# Build Python 3.10 (Mesa 26 needs >=3.10), libdrm 2.4.124 and a minimal
# Mesa 26.2.6 (freedreno + X11/GLX/EGL) inside the Kylin chroot.
set -euo pipefail

STAGE=/tmp/piano-build
PREFIX=/opt/piano/mesa-26.2.6
PY_PREFIX=/opt/python3.10
BUILD=/tmp/piano-mesa
JOBS=${JOBS:-$(nproc)}
export PATH="$PY_PREFIX/bin:/usr/local/bin:$PATH"
export PKG_CONFIG_PATH="/usr/local/lib/pkgconfig:/usr/local/lib/aarch64-linux-gnu/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export LD_LIBRARY_PATH="/usr/local/lib:/usr/local/lib/aarch64-linux-gnu:$PY_PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

mkdir -p "$BUILD"
cd "$BUILD"

step() { printf '\n--- mesa: %s\n' "$*"; }

step "Python 3.10.14"
if [ ! -x "$PY_PREFIX/bin/python3.10" ]; then
    tar xf "$STAGE/Python-3.10.14.tgz" -C "$BUILD"
    cd "$BUILD/Python-3.10.14"
    ./configure --prefix="$PY_PREFIX" --with-ensurepip=install
    make -j"$JOBS"
    make install
    ldconfig
    cd "$BUILD"
fi
"$PY_PREFIX/bin/python3" -m pip install --no-cache-dir --quiet "meson>=1.4" mako pyyaml packaging

step "libdrm 2.4.124"
if [ ! -f /usr/local/lib/pkgconfig/libdrm.pc ]; then
    tar xf "$STAGE/libdrm-2.4.124.tar.xz" -C "$BUILD"
    cd "$BUILD/libdrm-2.4.124"
    meson setup build --prefix=/usr/local --libdir=lib --buildtype=release \
        -Dtests=false -Dman-pages=disabled
    ninja -C build
    ninja -C build install
    ldconfig
    cd "$BUILD"
fi

step "Mesa 26.2.6"
if [ ! -d "$BUILD/mesa-26.2.6" ]; then
    tar xf "$STAGE/mesa-26.2.6.tar.xz" -C "$BUILD"
fi
cd "$BUILD/mesa-26.2.6"
if [ ! -d .git ]; then
    git init -q
    for patch in "$STAGE"/vendor/mesa/*.patch; do
        if ! git apply --check "$patch" 2>/dev/null; then
            echo "WARN: patch does not apply: $(basename "$patch")" >&2
            continue
        fi
        git apply "$patch"
    done
fi

if [ ! -d build ]; then
    meson setup build \
        --prefix="$PREFIX" --libdir=lib/aarch64-linux-gnu --buildtype=release \
        -Dplatforms=x11 \
        -Dgallium-drivers=freedreno \
        -Dvulkan-drivers= \
        -Dglx=dri -Degl=enabled -Dgles2=enabled \
        -Dllvm=disabled -Dvideo-codecs= -Dbuild-tests=false
fi
ninja -C build -j"$JOBS"

step "install"
DESTDIR="$BUILD/stage" ninja -C build install
mkdir -p "$PREFIX"
cp -a "$BUILD/stage$PREFIX/." "$PREFIX/"

step "select Mesa 26 for the desktop"
ING=/etc/ld.so.conf.d/90-piano-mesa.conf
echo "$PREFIX/lib/aarch64-linux-gnu" > "$ING"
grep -q 'piano-mesa-env' /etc/environment 2>/dev/null || cat >> /etc/environment <<EOF
# piano-mesa-env
LD_LIBRARY_PATH=$PREFIX/lib/aarch64-linux-gnu
LIBGL_DRIVERS_PATH=$PREFIX/lib/aarch64-linux-gnu/dri
GBM_BACKENDS_PATH=$PREFIX/lib/aarch64-linux-gnu/gbm
__EGL_VENDOR_LIBRARY_FILENAMES=$PREFIX/share/glvnd/egl_vendor.d/50_mesa.json
MESA_LOADER_DRIVER_OVERRIDE=msm
EOF
ldconfig || true

ls "$PREFIX/lib/aarch64-linux-gnu/dri" | head
echo "mesa installed: $PREFIX"
