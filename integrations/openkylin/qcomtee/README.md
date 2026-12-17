# OpenKylin 生物特征管理接入（qcomtee + gfpia，已验证可用）

这是让 Kylin 的「生物特征管理」(biometric-authentication) 认出并驱动
Xiaomi Pad 8 Pro 侧边 Goodix (gf3656zs1 / gfpia TA) 指纹的接入包。

走的是 mainline `qcomtee` 传输（`/dev/tee0`）+ BigfootACA 的 gfpia TA 协议，
**不是** `integrations/openkylin/piano_goodix/` 那条 smcinvoke/bionic 路线 ——
那条路线没有跑通（HAL 的 dma-buf OI / listener 没解决）。

## 组成

| 文件 | 作用 |
|---|---|
| `piano_gfpia.c` | biometric-authentication 驱动插件（`ops_configure` ... `ops_verify`），后端直接调 gfpia.c/gfpia-tee.c（BigfootACA 的 `xiaomi-piano-libfprint-gfpia`） |
| `piano-gfpia-modules.service` | 开机 insmod `piano_fp_overlay_uio.ko`（改过 compatible 的 DT overlay）+ `xiaomi-fp-uio.ko`（UIO 传感器驱动） |
| `piano-gfpia-supplicant.service` | 开机起 `qcomtee-fs-supplicant`（服务 TA 的 storage listener 10 / 0x7000） |
| `biometric-authentication.service.d/piano-gfpia.conf` | 让 biometric-authenticationd 排在 supplicant 之后 |
| `install-qcomtee-fingerprint.sh` | 安装脚本（假定 BigfootACA 的产物已编好放在 $SRC） |
| `build-piano-gfpia.sh` | 在平板上编译 `piano_gfpia.so` 的参考命令 |

## 前提（内核 + 固件）

* 内核含 `CONFIG_QCOMTEE=m` 且 `qcomtee` SHM 补丁（本仓库 `kernel/patches/` 下的
  `tee-qcomtee-shm-dma32-cma.patch`）—— QTEE 拒收 >=4GiB 物理地址的 SHM
* `CONFIG_UIO=y`（`kernel/configs/kylin.config`）
* `/usr/lib/firmware/qcom/sm8750/xiaomi/piano-fp/`：`gfpia.mdt` + `gfpia.b00..b08`
  （来自 modem 分区 `/firmware/image/`）+ 20 个 `request-NNNN.bin`/`payload-NNNN.bin`
  （由 BigfootACA 的 `goodix-gfpia-gen.py` 从厂商 `libgf_hal.so` 中两个模型生成）
* `qcomtee-fs-supplicant`、`xiaomi-fp-uio.ko`、`piano_fp_overlay_uio.ko`、`gfpia.c/gfpia-tee.c/gfpia.h`
  来自 BigfootACA/xiaomi-piano-libfprint-gfpia（另见本仓库 `kernel/fp-driver/xiaomi-fp-uio.c`）

## 安装

```
sudo ./install-qcomtee-fingerprint.sh /path/to/bigfoot-build-artifacts
```

脚本做的事：装插件 + systemd 服务 + `/etc/biometric-auth/biometric-drivers.conf`
加 `[piano_gfpia]` 段（并禁用 `piano_goodix`）、重启 biometric-authentication。

## 已验证结果（2026-12-16）

* 「生物特征管理」设备列表出现 `piano_gfpia`（驱动 ID 125，已连接）
* 在 GUI 里录入成功（D-Bus GetFeatureList 返回 1 条 uid=1000 / index=1）
* `gfpia-test verify` 匹配成功：`matched finger ... in group 0`

## 踩过的坑

* 插件里 `ops_get_*_mesg` 三个回调**必须非 NULL**（返回 NULL 也 OK），否则框架调 NULL 崩 → 系统反复重启 daemon → GUI 闪退
* 不要把 `dev_status_mesg` 写成固定字符串 "OK"：自定义提示要配合 `bio_set_notify_abs_mid(dev, ...)` 才显示
* 录入/验证进度用 `bio_set_notify_abs_mid` + `ops_get_notify_mid_mesg` 返回自己的缓冲文字
