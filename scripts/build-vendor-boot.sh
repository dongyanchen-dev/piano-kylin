#!/bin/bash
# 把仓库里那份已知可启动的 vendor_boot 载荷补成整分区镜像并加 AVB 哈希尾。
#
#   scripts/build-vendor-boot.sh [输出路径]
#
# 参数取自 2026-11-18 那份能启动的 vendor_boot_b（复现后分区 sha256 =
# b10ac27121a2a81f…）：
#   partition_size 100663296
#   algorithm      NONE（原厂对 vendor_boot 只做 hash，不做签名）
#   rollback index 0
#
# 只在**确实要换 DTB**时才刷它；换内核只刷 boot（flash-piano.sh --boot-only）。
set -euo pipefail

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
PAYLOAD="$PROJECT/kernel/vendor_boot/piano-vendor-boot-1.0.payload"
OUT=${1:-"$PROJECT/out/vendor_boot-known-good.img"}
PARTITION_SIZE=100663296
PAYLOAD_SHA256=7ccf0cd268c5807427b755660a0e5f5c85982f053638cfe84adc3f4534eadc7f

[[ -f $PAYLOAD ]] || { echo "missing $PAYLOAD" >&2; exit 1; }

mkdir -p "$(dirname "$OUT")"
cp "$PAYLOAD" "$OUT"
if command -v avbtool >/dev/null 2>&1; then
    avbtool add_hash_footer \
        --image "$OUT" \
        --partition_size "$PARTITION_SIZE" \
        --partition_name vendor_boot \
        --algorithm NONE \
        --rollback_index 0
else
    python3 "$PROJECT/tools/avbtool.py" add_hash_footer \
        --image "$OUT" \
        --partition_size "$PARTITION_SIZE" \
        --partition_name vendor_boot \
        --algorithm NONE \
        --rollback_index 0
fi

echo "built $OUT ($(stat -c%s "$OUT") bytes)"
PAYLOAD_SHA=$(head -c 1142784 "$OUT" | sha256sum | cut -d' ' -f1)
echo "载荷 sha256: $PAYLOAD_SHA"
echo "预期载荷:    $PAYLOAD_SHA256"
# 整分区 sha 会因 avbtool 每次生成新 salt 而不同；比对依据是载荷 sha 与 header 字段。
[[ $PAYLOAD_SHA == "$PAYLOAD_SHA256" ]] || { echo '载荷与预期不符，停下' >&2; exit 1; }
