#!/bin/bash
# Build Python 3.10 (Mesa 26 needs >=3.10), libdrm 2.4.124 and a minimal
# Mesa 26.2.6 (freedreno + X11/GLX/EGL) inside the Kylin chroot.
#
# CI stages the tarballs in /tmp/piano-build.  The same script also runs on an
# installed piano (after boot): anything missing is fetched from the pinned
# URLs and checked against the sha256 the ISO build verified.
set -euo pipefail

STAGE=${MESA_INPUTS:-/tmp/piano-build}
PREFIX=/opt/piano/mesa-26.2.6
PY_PREFIX=/opt/python3.10
GLS_PREFIX=/opt/piano/glslang
BUILD=${MESA_BUILD:-/tmp/piano-mesa}
JOBS=${JOBS:-$(nproc)}

# Kylin V10 ships gcc 9.3 as cc but also packages gcc-10; Mesa 26 upstream is
# built with a far newer compiler, so prefer the newest one the distro has.
if [ -z "${CC:-}" ] && command -v gcc-10 >/dev/null 2>&1; then
    export CC=gcc-10
fi
if [ -z "${CXX:-}" ] && command -v g++-10 >/dev/null 2>&1; then
    export CXX=g++-10
fi

export PATH="$PY_PREFIX/bin:$GLS_PREFIX/bin:/usr/local/bin:$PATH"
export PKG_CONFIG_PATH="/usr/local/lib/pkgconfig:/usr/local/lib/aarch64-linux-gnu/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export LD_LIBRARY_PATH="/usr/local/lib:/usr/local/lib/aarch64-linux-gnu:$PY_PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

mkdir -p "$BUILD"
cd "$BUILD"

step() { printf '\n--- mesa: %s\n' "$*"; }

fetch() {
    local asset=$1 url=$2 sha=$3
    if [ -f "$STAGE/$asset" ] && echo "$sha  $STAGE/$asset" | sha256sum -c --status - >/dev/null 2>&1; then
        return
    fi
    echo "== fetching $asset"
    mkdir -p "$STAGE"
    rm -f "$STAGE/$asset.part"
    curl -fL --retry 8 --retry-all-errors --retry-delay 3 -o "$STAGE/$asset.part" "$url"
    if ! echo "$sha  $STAGE/$asset.part" | sha256sum -c --status - >/dev/null 2>&1; then
        rm -f "$STAGE/$asset.part"
        echo "sha256 mismatch: $asset" >&2
        exit 1
    fi
    mv "$STAGE/$asset.part" "$STAGE/$asset"
}

step "toolchain"
for tool in make pkg-config ninja bison flex curl git cmake; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "missing build tool: $tool (package list in docs/BUILD.md)" >&2
        exit 1
    fi
done
cc_ver=$("${CC:-cc}" --version 2>/dev/null || true)
bison_ver=$(bison --version 2>/dev/null || true)
flex_ver=$(flex --version 2>/dev/null || true)
echo "CC=${CC:-cc}: ${cc_ver%%$'\n'*}"
echo "bison: ${bison_ver%%$'\n'*} at $(command -v bison)"
echo "flex: ${flex_ver%%$'\n'*}"

step "Python 3.10.14"
if [ ! -x "$PY_PREFIX/bin/python3.10" ]; then
    fetch Python-3.10.14.tgz https://www.python.org/ftp/python/3.10.14/Python-3.10.14.tgz cefea32d3be89c02436711c95a45c7f8e880105514b78680c14fe76f5709a0f6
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
    fetch libdrm-2.4.124.tar.xz https://dri.freedesktop.org/libdrm/libdrm-2.4.124.tar.xz ac36293f61ca4aafaf4b16a2a7afff312aa4f5c37c9fbd797de9e3c0863ca379
    tar xf "$STAGE/libdrm-2.4.124.tar.xz" -C "$BUILD"
    cd "$BUILD/libdrm-2.4.124"
    meson setup build --prefix=/usr/local --libdir=lib --buildtype=release \
        -Dtests=false -Dman-pages=disabled
    ninja -C build
    ninja -C build install
    ldconfig
    cd "$BUILD"
fi

step "libx11-xcb headers"
if ! pkg-config --exists x11-xcb 2>/dev/null; then
    # Installing libx11-xcb-dev from the Kylin 10.1 repo would downgrade the
    # ISO's libx11-xcb1, so take only the header and .pc out of the deb.
    if [ -z "$(ls -A /var/lib/apt/lists 2>/dev/null)" ]; then
        apt-get update -qq || true
    fi
    xdir=$(mktemp -d)
    (cd "$xdir" && apt-get download -qq libx11-xcb-dev)
    if dpkg-deb -x "$xdir"/libx11-xcb-dev_*.deb "$xdir/root"; then
        cp -a "$xdir/root/usr/include/." /usr/include/
        pc=$(find "$xdir/root/usr/lib" -name x11-xcb.pc | head -n 1)
        multi=$(gcc -print-multiarch 2>/dev/null || echo aarch64-linux-gnu)
        [ -n "$pc" ] && install -D -m 0644 "$pc" "/usr/lib/$multi/pkgconfig/x11-xcb.pc"
        if [ ! -e "/usr/lib/$multi/libX11-xcb.so" ]; then
            real=$(readlink -f "/usr/lib/$multi/libX11-xcb.so.1" 2>/dev/null || true)
            [ -n "$real" ] && ln -sf "$(basename "$real")" "/usr/lib/$multi/libX11-xcb.so"
        fi
    else
        echo "WARN: could not unpack libx11-xcb-dev" >&2
    fi
    rm -rf "$xdir"
fi

# EGL is the last thing Mesa links; without -lX11-xcb the whole build dies
# after ~2 h, so refuse to start instead.
if ! printf 'int main(void) { return 0; }\n' | "${CC:-cc}" -x c - -lX11-xcb -o /tmp/piano-x11xcb-check 2>/dev/null; then
    echo "-lX11-xcb does not link; refusing to build Mesa" >&2
    exit 1
fi
rm -f /tmp/piano-x11xcb-check

step "glslang 14.0.0"
# Mesa 26's turnip generates GLSL/SPIR-V helpers at build time and its custom
# commands pass --no-link, which only glslang 13+ understands. glslang 14 also
# needs cmake >= 3.17.2 while Kylin V10 ships 3.16.3, so pull a current cmake
# into the local Python prefix (it wins because that bin dir is first in PATH).
if ! "$GLS_PREFIX/bin/glslangValidator" -h 2>&1 | grep -q -- '--no-link'; then
    "$PY_PREFIX/bin/python3" -m pip install --no-cache-dir --quiet "cmake>=3.20,<4"
    hash -r
    echo "cmake: $(cmake --version | head -n1) at $(command -v cmake)"
    fetch glslang-14.0.0.tar.gz https://github.com/KhronosGroup/glslang/archive/refs/tags/14.0.0.tar.gz 80bbb916a23e94ea9cbfb1acb5d1a44a7e0c9613bcf5b5947c03f2273bdc92b0
    rm -rf "$BUILD/glslang-14.0.0" "$BUILD/glslang-14.0.0-build" "$GLS_PREFIX"
    tar xf "$STAGE/glslang-14.0.0.tar.gz" -C "$BUILD"
    cmake -S "$BUILD/glslang-14.0.0" -B "$BUILD/glslang-14.0.0-build" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$GLS_PREFIX" \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DENABLE_OPT=OFF -DENABLE_CTEST=OFF -DBUILD_EXTERNAL=OFF
    cmake --build "$BUILD/glslang-14.0.0-build" --parallel "$JOBS"
    cmake --install "$BUILD/glslang-14.0.0-build"
fi
glslang_ver=$(glslangValidator --version 2>&1 || true)
echo "${glslang_ver%%$'\n'*}"

step "Mesa 26.2.6"
fetch mesa-26.2.6.tar.xz https://archive.mesa3d.org/mesa-26.2.6.tar.xz b9436b3e1a8be76fbd4823dc884f90596ab7c6ac5e1867a305e66ffccfb31a92
if [ ! -d "$BUILD/mesa-26.2.6" ]; then
    tar xf "$STAGE/mesa-26.2.6.tar.xz" -C "$BUILD"
fi
cd "$BUILD/mesa-26.2.6"
# Patches live next to the staged inputs in CI and next to this script on an
# installed system (/opt/piano/tools/vendor/mesa).
PATCH_DIR="$STAGE/vendor/mesa"
[ -d "$PATCH_DIR" ] || PATCH_DIR="$(cd "$(dirname "$0")" && pwd)/vendor/mesa"
if [ ! -d .git ]; then
    git init -q
    for patch in "$PATCH_DIR"/*.patch; do
        [ -f "$patch" ] || continue
        if ! git apply --check "$patch" 2>/dev/null; then
            echo "WARN: patch does not apply: $(basename "$patch")" >&2
            continue
        fi
        git apply "$patch"
    done
fi

# Mesa 26 passes -Wcounterexamples to bison.  That warning only exists in
# bison >= 3.6; Kylin V10 (like Ubuntu 20.04) ships 3.5.1, where bison aborts
# with "invalid argument 'counterexamples' for '--warning'".  Drop only that
# flag: -Werror stays, so genuine grammar conflicts still fail the build.
bison_mm=$(printf '%s\n' "$bison_ver" | sed -n 's/.* \([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')
if [ -z "$bison_mm" ] || [ "$(printf '%s\n3.6\n' "$bison_mm" | sort -V | head -n1)" != 3.6 ]; then
    sed -i "s/ *, *'-Wcounterexamples'//" src/freedreno/ir3/meson.build
    if grep -q -- '-Wcounterexamples' src/freedreno/ir3/meson.build; then
        echo "could not drop -Wcounterexamples from src/freedreno/ir3/meson.build" >&2
        exit 1
    fi
    echo "bison ${bison_mm:-unknown} < 3.6: dropped -Wcounterexamples"
fi

# The only consumers of libarchive/libxml2 are the freedreno developer tools
# (decode/rnn), which are not built here.  With allow_fallback meson still
# downloads both from wrapdb and compiles them, so drop the fallback: they
# resolve to not-found and the tools are simply skipped.
if grep -q 'allow_fallback: true' src/freedreno/meson.build; then
    sed -i 's/allow_fallback: true, //' src/freedreno/meson.build
    if grep -q 'allow_fallback: true' src/freedreno/meson.build; then
        echo "could not drop libarchive/libxml2 fallbacks" >&2
        exit 1
    fi
    echo "dropped libarchive/libxml2 subproject fallbacks"
fi

# A previously failed run can leave a build dir configured for another
# compiler, and meson refuses to switch compilers in place.
cc_stamp="$BUILD/mesa-26.2.6/.piano-cc"
if [ -d build ] && [ "$(cat "$cc_stamp" 2>/dev/null || echo cc)" != "${CC:-cc}" ]; then
    echo "== compiler changed to ${CC:-cc}: reconfiguring Mesa"
    rm -rf build
fi
printf '%s\n' "${CC:-cc}" > "$cc_stamp"

if [ ! -d build ]; then
    meson setup build \
        --prefix="$PREFIX" --libdir=lib/aarch64-linux-gnu --buildtype=release \
        -Dplatforms=x11 \
        -Dgallium-drivers=freedreno \
        -Dvulkan-drivers=freedreno \
        -Dglx=dri -Degl=enabled -Dgles2=enabled \
        -Dllvm=disabled -Dvideo-codecs= -Dbuild-tests=false
fi
# -k 0: keep going after a broken translation unit so a single CI run surfaces
# every Mesa error instead of one per two-hour build.
ninja -C build -j"$JOBS" -k 0

step "install"
DESTDIR="$BUILD/stage" ninja -C build install
mkdir -p "$PREFIX"
cp -a "$BUILD/stage$PREFIX/." "$PREFIX/"

step "register the turnip (Vulkan) ICD"
ICD="$PREFIX/share/vulkan/icd.d/freedreno_icd.aarch64.json"
if [ -f "$ICD" ]; then
    install -d -m 0755 /etc/vulkan/icd.d
    ln -sf "$ICD" /etc/vulkan/icd.d/piano-freedreno_icd.aarch64.json
    echo "vulkan ICD: $ICD"
else
    echo "WARN: turnip ICD not installed; Vulkan will be unavailable" >&2
fi

step "select Mesa 26 for the desktop"
# 00- so the cache lists this directory before /usr/lib: every process, not
# just PAM sessions with /etc/environment, resolves libEGL_mesa/libGLX_mesa,
# libgbm and friends from Mesa 26.
ING=/etc/ld.so.conf.d/00-piano-mesa.conf
rm -f /etc/ld.so.conf.d/90-piano-mesa.conf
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
