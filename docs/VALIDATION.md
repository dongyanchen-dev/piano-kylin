# 验证

构建成功 ≠ 真机可用。这里分开记录“流水线已验证”和“需要在平板上验证”。

## 流水线内自动验证

每次构建都会检查：

- ISO SHA-256 = `1cd8691ec80c9c7c62222c4061c1420f6558654f63c89640aa8e9be1c0f4fd3c`
- `casper/filesystem.squashfs` 大小 = 3,173,494,784 B
- rootfs 能写入 ext4、`e2fsck` 无致命错误、`img2simg` 成功
- `/boot/initrd.img-7.4.0-rc3-piano9` 存在，且 `MODULES=list` + GPU 固件 hook 生效
- `boot.img` header v4，cmdline 为 `root=PARTLABEL=linux_rootfs`（`userdata` 留给 Android）
- 所有产物有 SHA-256（`SHA256SUMS`）与 `manifest.json`

## 真机检查（未验证）

| 项目 | 检查方法 | 状态 |
|---|---|---|
| 能进 initramfs / 挂根 | 串口或 `console=ttyMSM0`；`journalctl -b` | 未验证 |
| LightDM / UKUI | 自动登录 `kylin`，桌面出现 | 未验证 |
| 触摸 | `evtest /dev/input/event*`，`/dev/piano-touch` | 未验证 |
| GPU | `glxinfo -B` 应显示 `FD830`/`freedreno` | 未验证 |
| Wi-Fi | `nmcli device`，`dmesg \| grep ath12k` | 未验证 |
| 蓝牙 | `bluetoothctl show` | 未验证 |
| 音频 | `aplay -l`，四扬声器 | 未验证 |
| 充电 | `cat /sys/class/power_supply/*/status` | 未验证 |
| 摄像头 | `systemctl status piano-camerad`，`v4l2-ctl -d /dev/video40 --all` | 未验证 |
| 电池保养 | 桌面图标切“开启”，`cat /sys/class/power_supply/bq27z561-*/charge_control_end_threshold` 应为 80 | 未验证 |
| 休眠/唤醒 | 合盖、电源键 | 未验证 |
| 双系统 | 写回 A 槽 Android 三件套后 `userdata` 仍在、Android 可启动 | 未验证 |
| 扩容 | `df -h /` 应为整个 `linux_rootfs`（512 GB 机型 ~60 GiB） | 未验证 |

## 现场排查

```bash
# 内核与启动
uname -a
cat /proc/cmdline
dmesg | grep -iE 'ufs|msm|drm|panel|ath12k|nvt'

# 触摸
ls -l /dev/piano-touch /dev/nvt-thp-*
cat /sys/class/misc/nvt-thp-*/device/panel_vendor
systemctl status piano-thp piano-thp-calibrate
ls -l /etc/piano/thp-calibration.json

# 图形
ls /opt/piano/mesa-26.2.6/lib/aarch64-linux-gnu/dri
LIBGL_DEBUG=verbose glxinfo -B
journalctl -b -u lightdm --no-pager

# 网络/音频/电源
nmcli device
aplay -l
systemctl status piano-audio-routing piano-charging

# 摄像头 / 视频解码 / 电池保养
lsmod | grep -E 'v4l2loopback|venus|s5kjn1|ov32d40'
ls -l /dev/video40 /dev/video41
systemctl status piano-camerad
v4l2-ctl -d /dev/video40 --list-formats
piano-charge-limit status
```

记录结果时请写清内核版本、槽位（a/b）、面板厂商（csot/boe）和是否改了 Mesa。
