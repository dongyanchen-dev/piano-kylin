#!/usr/bin/env bash
# Download and verify every pinned input for the Kylin-on-piano build.
#
# Local:  GH_TOKEN=... bash scripts/fetch-inputs.sh
# CI:     runs with GH_TOKEN=${{ github.token }} so release assets come from
#         the private dongyanchen-dev/piano-kylin releases.
set -euo pipefail

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CONFIG="$PROJECT/configs/piano.json"
INPUTS=${INPUTS:-"$PROJECT/inputs"}
INPUT_REPO=${INPUT_REPO:-${GITHUB_REPOSITORY:-dongyanchen-dev/piano-kylin}}
INPUT_TAG=${INPUT_TAG:-kernel-7.4.0-rc3-piano9}
GH=${GH:-gh}

mkdir -p "$INPUTS"

cfg() {
    python3 - "$CONFIG" "$1" <<'PY'
import json, sys
value = json.load(open(sys.argv[1], encoding='utf-8'))
for key in sys.argv[2].split('.'):
    value = value[key] if not key.isdigit() else value[int(key)]
print(value)
PY
}

KERNEL_TAG=$(cfg kernel.tag)
KERNEL_REPO=$(cfg kernel.repo)

verify() {
    local file=$1 sha=$2
    [ -f "$file" ] || return 1
    echo "$sha  $file" | sha256sum -c --status - >/dev/null 2>&1
}

download() {
    local url=$1 out=$2 sha=$3
    if verify "$out" "$sha"; then
        echo "== $(basename "$out"): already present"
        return
    fi
    echo "== downloading $(basename "$out")"
    rm -f "$out.part"
    curl -fL --retry 8 --retry-all-errors --retry-delay 3 -o "$out.part" "$url"
    mv "$out.part" "$out"
    verify "$out" "$sha" || { echo "sha256 mismatch: $out" >&2; exit 1; }
}

release_asset() {
    local tag=$1 repo=$2 asset=$3 sha=$4

    if verify "$INPUTS/$asset" "$sha"; then
        echo "== $asset: already present"
        return
    fi
    echo "== release asset $repo@$tag/$asset"
    "$GH" release download "$tag" -R "$repo" -p "$asset" -D "$INPUTS" --clobber
    verify "$INPUTS/$asset" "$sha" || { echo "sha256 mismatch: $asset" >&2; exit 1; }
}

# ---------------------------------------------------------------- Kylin ISO
ISO="$INPUTS/kylin.iso"
ISO_URL=$(cfg kylin.iso_url)
ISO_SHA=$(cfg kylin.iso_sha256)
if ! verify "$ISO" "$ISO_SHA"; then
    rm -f "$ISO"
    # The private release keeps the ISO in <2 GB parts. Prefer that: the
    # Kylin server is far away from GitHub's runners and multi-range
    # downloads there have produced silently corrupt files.
    # 256 MiB parts: the GitHub upload gateway drops longer single uploads, and
    # small parts can be re-uploaded without restarting the whole ISO.
    from_release=0
    if command -v "$GH" >/dev/null 2>&1; then
        echo "== ISO parts in $INPUT_REPO@$INPUT_TAG (if any)"
        if "$GH" release download "$INPUT_TAG" -R "$INPUT_REPO" \
                -p 'kylin.iso.part-*' -D "$INPUTS" --clobber 2>/dev/null; then
            from_release=1
        fi
    fi
    if [ "$from_release" = 1 ]; then
        echo "== joining ISO parts"
        cat "$INPUTS"/kylin.iso.part-* > "$ISO"
        rm -f "$INPUTS"/kylin.iso.part-*
    fi
    if ! verify "$ISO" "$ISO_SHA"; then
        echo "== release parts unavailable; downloading with torrent piece hashes"
        python3 "$PROJECT/tools/verified_iso_dl.py" \
            --torrent "$PROJECT/configs/kylin.iso.torrent" \
            --url "$ISO_URL" --out "$ISO" \
            --threads "${ISO_THREADS:-8}" --sha256 "$ISO_SHA"
    fi
    verify "$ISO" "$ISO_SHA" || {
        echo "Kylin ISO sha256 mismatch or download incomplete: $ISO" >&2
        echo "expected: $ISO_SHA" >&2
        [ -f "$ISO" ] && echo "actual:   $(sha256sum "$ISO" | cut -d' ' -f1)" >&2
        exit 1
    }
fi
echo "== Kylin ISO ok ($(stat -c %s "$ISO") bytes)"

# ------------------------------------------------------------- kernel + deb
release_asset "$KERNEL_TAG" "$KERNEL_REPO" \
    "$(cfg kernel.asset)" "$(cfg kernel.sha256)"
release_asset "$INPUT_TAG" "$INPUT_REPO" \
    "$(cfg inputs.firmware.asset)" "$(cfg inputs.firmware.sha256)"
release_asset "$INPUT_TAG" "$INPUT_REPO" \
    "$(cfg inputs.npu_firmware.asset)" "$(cfg inputs.npu_firmware.sha256)"
release_asset "$INPUT_TAG" "$INPUT_REPO" \
    "$(cfg inputs.boot_ram.asset)" "$(cfg inputs.boot_ram.sha256)"

KERNEL_TAR="$INPUTS/$(cfg kernel.asset)"
if [ ! -f "$INPUTS/kernel/kernel-release" ] || \
   [ "$(tr -d '[:space:]' < "$INPUTS/kernel/kernel-release")" != "$(cfg kernel.release)" ]; then
    echo "== unpacking kernel $(cfg kernel.release)"
    rm -rf "$INPUTS/kernel"
    mkdir -p "$INPUTS/kernel"
    tar -xzf "$KERNEL_TAR" -C "$INPUTS/kernel"
fi
[ "$(tr -d '[:space:]' < "$INPUTS/kernel/kernel-release")" = "$(cfg kernel.release)" ] || {
    echo "kernel-release mismatch" >&2; exit 1; }
echo "== kernel $(cfg kernel.release) ok"

if [ ! -f "$INPUTS/firmware/usr/lib/firmware/.fetched" ]; then
    echo "== unpacking firmware debs"
    rm -rf "$INPUTS/firmware"
    mkdir -p "$INPUTS/firmware"
    for deb in "$INPUTS/$(cfg inputs.firmware.asset)" "$INPUTS/$(cfg inputs.npu_firmware.asset)"; do
        dpkg-deb -x "$deb" "$INPUTS/firmware"
    done
    touch "$INPUTS/firmware/usr/lib/firmware/.fetched"
fi
echo "== firmware ok"

# --------------------------------------------------------- source tarballs
download "$(cfg inputs.nlohmann_json.url)" "$INPUTS/json.hpp" "$(cfg inputs.nlohmann_json.sha256)"
download "$(cfg inputs.mesa.url)" "$INPUTS/$(cfg inputs.mesa.asset)" "$(cfg inputs.mesa.sha256)"
download "$(cfg inputs.libdrm.url)" "$INPUTS/$(cfg inputs.libdrm.asset)" "$(cfg inputs.libdrm.sha256)"
download "$(cfg inputs.python.url)" "$INPUTS/$(cfg inputs.python.asset)" "$(cfg inputs.python.sha256)"
download "$(cfg inputs.glslang.url)" "$INPUTS/$(cfg inputs.glslang.asset)" "$(cfg inputs.glslang.sha256)"

echo
echo "All inputs verified in $INPUTS"
ls -lh "$INPUTS" | sed -n '1,30p'
