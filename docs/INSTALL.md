# 安装麒麟到 Xiaomi Pad 8 Pro

**会清空 Android 用户数据。** 只适用于已解锁 Bootloader 的 `piano`
（`25091RP04C`，SM8750P）。`ipados`（UniXNU）、`dtbo`、`vbmeta`、`persist`、
基带和标定分区一律不写。

## 0. 准备

- 平板电量 ≥ 40%，当前能正常进 Android。
- 主机有 `adb`、`fastboot`、`zstd`、`sha256sum`。
- **先备份 A 槽启动三件套**（刷坏了靠它回 Android）：

```bash
adb -s <SERIAL> shell su -c 'dd if=/dev/block/by-name/boot_a of=/sdcard/boot_a.img'
adb -s <SERIAL> shell su -c 'dd if=/dev/block/by-name/init_boot_a of=/sdcard/init_boot_a.img'
adb -s <SERIAL> shell su -c 'dd if=/dev/block/by-name/vendor_boot_a of=/sdcard/vendor_boot_a.img'
adb -s <SERIAL> pull /sdcard/boot_a.img .
adb -s <SERIAL> pull /sdcard/init_boot_a.img .
adb -s <SERIAL> pull /sdcard/vendor_boot_a.img .
```

## 1. 下载并还原 rootfs

从私有 Release 下载全部资产，然后：

```bash
cat root.sparse.img.zst.part-* > root.sparse.img.zst
sha256sum -c root.sparse.img.zst.sha256
zstd -d root.sparse.img.zst
sha256sum -c SHA256SUMS          # 只关心 root.sparse.img 那一行
```

## 2. 进 Fastboot

```bash
adb -s <SERIAL> reboot bootloader
fastboot -s <SERIAL> getvar product          # 必须是 piano
fastboot -s <SERIAL> getvar current-slot     # a 或 b
fastboot -s <SERIAL> getvar unlocked         # yes
```

## 3. 刷写

```bash
bash flash-piano.sh --serial <SERIAL> --dir . --yes
```

顺序：`boot` → `init_boot` → `vendor_boot` → `erase userdata` →
`flash userdata root.sparse.img`。**不修改 GPT**。

只换内核（rootfs 已经在平板上）：

```bash
bash flash-piano.sh --serial <SERIAL> --dir . --yes --boot-only
```

## 4. 首次启动

- 1–2 分钟进 LightDM，自动登录 `kylin`（默认密码 `kylin`，请立刻 `passwd`）。
- 首启 `piano-grow` 把 16 GiB 的 rootfs 扩到整个 `userdata`（198.9 GiB）。
- 触屏：`piano-thp-calibrate` 从 `odm` 分区提取标定到
  `/etc/piano/thp-calibration.json`，随后 `piano-thp.service` 输出触摸事件。
  没有触屏时先用 USB/磁吸键盘鼠标：

```bash
systemctl status piano-thp-calibrate piano-thp
ls /sys/class/misc/nvt-thp-*/device/panel_vendor
journalctl -b -u piano-thp-calibrate -u piano-thp --no-pager
```

- Wi-Fi/蓝牙：`dmesg | grep -i ath12k`；固件在 `/lib/firmware/ath12k/`。
- 声音：`systemctl status piano-audio-routing`；`aplay -l`；`alsamixer`。
- 图形：`journalctl -b | grep -iE 'msm|freedreno|glx'`；Mesa 26 在
  `/opt/piano/mesa-26.2.6`，失败时回退系统 Mesa 20。
- SSH：`systemctl status ssh`，首次启动生成主机密钥。

## 5. 回 Android

```bash
fastboot -s <SERIAL> flash boot boot_a.img
fastboot -s <SERIAL> flash init_boot init_boot_a.img
fastboot -s <SERIAL> flash vendor_boot vendor_boot_a.img
fastboot -s <SERIAL> erase userdata
fastboot -s <SERIAL> reboot
```

数据已经没了，恢复的是可重新初始化的 Android。

## 6. 排障

| 现象 | 处理 |
|---|---|
| 黑屏 | 长按电源 15 s，再电源+音量下进 Fastboot；确认刷的是本次 `boot.img` |
| 卡 initramfs | cmdline 必须是 `root=PARTLABEL=userdata`；确认 `userdata` 已写入 |
| 只有软件渲染/很卡 | `journalctl -b \| grep -i msm`；检查 `/opt/piano/mesa-26.2.6` |
| 没触屏 | 看第 4 节；确认 `/dev/piano-touch`、标定 JSON 与原厂 `odm` 可读 |
| 没声音 | `systemctl status piano-audio-routing`；`amixer -c 0 controls` |
| Wi-Fi 不出现 | `dmesg \| grep ath12k`；确认固件在 `/lib/firmware/ath12k/WCN7860/` |
| 充电慢/不识别 | `dmesg \| grep -E 'mca\|MiPPS\|PD_PPS'`；`systemctl status piano-charging` |
