#!/usr/bin/env bash
# Fetching verifies the archive. Re-check before staging it, even when a
# previous build with the same kernel release left a populated module tree.
set -euo pipefail
archive=${1:?kernel archive}
expected=${2:?sha256}
release=${3:?kernel release}
inputs=${4:?input directory}
[[ "$expected" =~ ^[a-f0-9]{64}$ ]]
[[ "$release" =~ ^[A-Za-z0-9._+-]+$ ]]
[[ -d "$inputs" && ! -L "$inputs/kernel" ]]
actual=$(sha256sum -- "$archive")
[[ "${actual%% *}" == "$expected" ]] || { echo 'kernel digest mismatch' >&2; exit 1; }
stage=$(mktemp -d "$inputs/.kernel.XXXXXXXX")
previous="$stage/previous"
trap 'if [ -d "$previous" ] && [ ! -e "$inputs/kernel" ]; then mv -- "$previous" "$inputs/kernel"; fi; if [ ! -e "$previous" ]; then rm -rf -- "$stage"; fi' EXIT
mkdir "$stage/unpacked"
tar -xzf "$archive" --no-same-owner -C "$stage/unpacked"
(
    cd "$stage/unpacked"
    [[ $(cat kernel-release) == "$release" && -s Image && -s config &&
       -s kernel-build-manifest.json && -d "modules/lib/modules/$release" ]]
    printf '%s\n' "$expected" > .source-sha256
)
if [[ -e "$inputs/kernel" ]]; then
    [[ -d "$inputs/kernel" ]]
    mv -- "$inputs/kernel" "$previous"
fi
mv -- "$stage/unpacked" "$inputs/kernel"
if [[ -d "$previous" ]]; then rm -rf -- "$previous"; fi
echo "== refreshed $release from $expected"
