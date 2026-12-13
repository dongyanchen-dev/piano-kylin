#!/bin/sh
# Install the OpenKylin Goodix adapter without touching templates or PAM.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
plugin=/usr/lib/biometric-authentication/drivers/piano_goodix.so
conf=/etc/biometric-auth/biometric-drivers.conf
source_so=${1:-$root/piano_goodix.so}

if [ "$(id -u)" -ne 0 ]; then
    echo "请用 root 安装" >&2
    exit 1
fi
if [ ! -s "$source_so" ]; then
    echo "缺少构建产物: $source_so" >&2
    exit 1
fi

install -d -m 0755 /etc/biometric-auth /usr/lib/biometric-authentication/drivers
if ! grep -qx '\[piano_goodix\]' "$conf" 2>/dev/null; then
    backup="$conf.bak-piano-$(date +%Y%m%d%H%M%S)"
    [ ! -f "$conf" ] || cp -a "$conf" "$backup"
    cat "$root/biometric-drivers.conf.snippet" >> "$conf"
fi
install -Dm 0644 "$source_so" "$plugin"
echo "已安装 $plugin"
echo "桥接库未就绪时插件会保持设备未连接。重启 biometric-authentication.service 后才会加载新插件。"
