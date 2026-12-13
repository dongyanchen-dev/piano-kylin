# 安装麒麟到 Xiaomi Pad 8 Pro（双系统，保留 Android）

Linux 写在 `linux_rootfs`，Android 留在 `userdata`。本镜像**只覆盖 Linux 根分区**，
不擦 `userdata`，不改 GPT，也不碰 `linux_data`、`ipados`（UniXNU）、`dtbo`、
`vbmeta`、`persist`、基带和标定分区。

只适用于已解锁 Bootloader 的 `piano`（`25091RP04C`，SM8750P），且已经用
mainline 安装器（或原来的 Kali 安装）把原 `userdata` 范围切成：

| 分区 | 512 GB 机型 | 256 GB 机型 | 用途 |
|---|---|---|---|
| `userdata` | 200 GiB | 110 GiB | Android，**本镜像不写** |
| `linux_rootfs` | 60 GiB | 同左 | Linux `/`，本镜像覆盖这里 |
| `linux_data` | 约 201 GiB | 约 61 GiB | 原 Linux 的 `/home`，不写 |

> 原 Kali 的 `/home` 如果在 `linux_data` 上，换装后数据仍在，但麒麟不会自动挂载；
> 需要的话手动 `mount /dev/disk/by-partlabel/linux_data /mnt` 再拷贝。

## 0. 准备

- 平板电量 ≥ 40%，当前能进 Android 或 Linux。
- 主机有 `adb`、`fastboot`、`zstd`、`sha256sum`。
- **先备份 A 槽启动三件套**（切回 Android 就靠它，`userdata` 里的 Android 数据不受影响）：

```bash
adb -s <SERIAL> shell su -c 'dd if=/dev/block/by-name/boot_a of=/sdcard/boot_a.img'
adb -s <SERIAL> shell su -c 'dd if=/dev/block/by-name/init_boot_a of=/sdcard/init_boot_a.img'
adb -s <SERIAL> shell su -c 'dd if=/dev/block/by-name/vendor_boot_a of=/sdcard/vendor_boot_a.img'
adb -s <SERIAL> pull /sdcard/boot_a.img .
adb -s <SERIAL> pull /sdcard/init_boot_a.img .
adb -s <SERIAL> pull /sdcard/vendor_boot_a.img .
```

Android 和 Linux 都从 A 槽启动，切换就是替换 A 槽的 `boot` / `init_boot` /
`vendor_boot` 镜像组；活动槽始终是 A，不执行 `--set-active`。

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
fastboot -s <SERIAL> getvar partition-size:linux_rootfs   # 必须存在，512 GB 机型约 60 GiB
```

## 3. 刷写

```bash
bash flash-piano.sh --serial <SERIAL> --dir . --yes
```

脚本会打印：

```text
root partition: linux_rootfs (0x...)
android userdata: 0x... (never written by this script)
```

顺序：`boot` → `init_boot` → `vendor_boot` → `erase linux_rootfs` →
`flash linux_rootfs root.sparse.img`。`boot.img` 的 cmdline 固定为
`root=PARTLABEL=linux_rootfs`。**不修改 GPT，不写 `userdata`。**

只换内核（rootfs 已经在平板上）：

```bash
bash flash-piano.sh --serial <SERIAL> --dir . --yes --boot-only
```

`--boot-only` 只写 `boot`，保留现有 `vendor_boot`（DTB）和根文件系统。

## 4. 首次启动

- 1–2 分钟进 LightDM，自动登录 `kylin`（默认密码 `kylin`，请立刻 `passwd`）。
- 首启 `piano-grow` 按当前挂载点找到根分区，把 16 GiB 镜像扩到整个
  `linux_rootfs`（512 GB 机型 60 GiB）。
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
- 摄像头：`systemctl status piano-camerad`；后置 `/dev/video40`、前置
  `/dev/video41`，`v4l2-ctl -d /dev/video40 --list-formats` 应看到 NV12。
- 视频硬解：`lsmod | grep venus`，`venus_dec` 由 `/etc/modules-load.d/90-piano-video.conf`
  在开机时加载。
- 电池保养：桌面“电池保养”图标，或 `piano-charge-limit on|off|status`
  （开 = 充电上限 80%，关 = 100%）。
- 图形：`journalctl -b | grep -iE 'msm|freedreno|glx'`；Mesa 26 在
  `/opt/piano/mesa-26.2.6`，失败时回退系统 Mesa 20。
- SSH：`systemctl status ssh`，首次启动生成主机密钥。

## 5. 回 Android

把第 0 步备份的三件套写回 A 槽即可，**不要擦 `userdata`**，Android 数据原样保留：

```bash
fastboot -s <SERIAL> flash boot boot_a.img
fastboot -s <SERIAL> flash init_boot init_boot_a.img
fastboot -s <SERIAL> flash vendor_boot vendor_boot_a.img
fastboot -s <SERIAL> reboot
```

Linux 的 `linux_rootfs` 不会被改动，下次想回麒麟再把发布里的 `boot.img` /
`init_boot.img` / `vendor_boot.img` 刷回 A 槽。

## 6. 排障

| 现象 | 处理 |
|---|---|
| 黑屏 | 长按电源 15 s，再电源+音量下进 Fastboot；确认刷的是本次 `boot.img` |
| 卡 initramfs | cmdline 必须是 `root=PARTLABEL=linux_rootfs`；确认 `linux_rootfs` 已写入 |
| 只有软件渲染/很卡 | `journalctl -b \| grep -i msm`；检查 `/opt/piano/mesa-26.2.6` |
| 没触屏 | 看第 4 节；确认 `/dev/piano-touch`、标定 JSON 与原厂 `odm` 可读 |
| 没声音 | `systemctl status piano-audio-routing`；`amixer -c 0 controls` |
| 没摄像头 | `lsmod \| grep -E 'v4l2loopback\|s5kjn1\|ov32d40'`；`journalctl -b -u piano-camerad`；确认 `/dev/video40` 存在 |
| 电池保养无效 | `cat /sys/class/power_supply/bq27z561-*/charge_control_end_threshold`；确认脚本是 root 经 sudo 运行 |
| Wi-Fi 不出现 | `dmesg \| grep ath12k`；确认固件在 `/lib/firmware/ath12k/WCN7860/` |
| 充电慢/不识别 | `dmesg \| grep -E 'mca\|MiPPS\|PD_PPS'`；`systemctl status piano-charging` |
| 分区不存在 | `linux_rootfs` 还没建：先跑 mainline 安装器的分区步骤；本脚本不改 GPT |
