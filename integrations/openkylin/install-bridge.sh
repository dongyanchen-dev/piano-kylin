#!/bin/sh
# Install bridge artifacts and enable the helper without starting an operation.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
artifacts=${1:-$root}
prefix=/usr/local/lib/piano-fingerprint
unit=/etc/systemd/system/piano-goodix-helper.service

if [ "$(id -u)" -ne 0 ]; then
    echo "请用 root 安装" >&2
    exit 1
fi
for file in piano-goodix-helper libpiano_goodix_bridge.so; do
    if [ ! -s "$artifacts/$file" ]; then
        echo "缺少构建产物: $artifacts/$file" >&2
        exit 1
    fi
done

install -d -m 0700 "$prefix"
install -m 0755 "$artifacts/piano-goodix-helper" "$prefix/piano-goodix-helper"
install -m 0755 "$artifacts/libpiano_goodix_bridge.so" "$prefix/libpiano_goodix_bridge.so"
install -Dm 0644 "$root/piano-goodix-helper.service" "$unit"
systemctl daemon-reload 2>/dev/null || true
if ! systemctl enable piano-goodix-helper.service 2>/dev/null; then
    install -d -m 0755 /etc/systemd/system/multi-user.target.wants
    ln -sf "$unit" /etc/systemd/system/multi-user.target.wants/piano-goodix-helper.service
fi
echo "已安装桥接服务。未自动启动，也未改动已有指纹或认证数据。"
