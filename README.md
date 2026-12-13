# Kylin Desktop V10 ARM64 for Xiaomi Pad 8 Pro (`piano`)

在小米平板 8 Pro（`piano` / `25091RP04C`，骁龙 8 至尊版 SM8750P）上运行
**银河麒麟桌面操作系统 V10 GFB ARM64（UKUI）**。

用户态**不重编、不重构**：直接使用麒麟 ISO 里的 `casper/filesystem.squashfs`，
也就是安装器会写进硬盘的那份原版系统。只替换启动内核（麒麟自带的 5.4 是飞腾
专用，在 piano 上起不来），并补上 piano 的设备层。

| 层 | 来源 | 说明 |
|---|---|---|
| 用户态 | 麒麟 V10 GFB 2207 ARM64 ISO | squashfs 原样写入 `linux_rootfs`；Ubuntu 20.04 / glibc 2.31 / systemd 245 / UKUI 3.1 |
| 内核 | 本仓库云端构建的 7.4.0-rc4-piano9 | Linux v7.4-rc4 + `linux-sm8750-piano` + GPU reclaim 补丁 |
| 启动 | Android boot image | `boot.img`（内核 + 麒麟 initramfs）、空 `init_boot`、由仓库内已知可启动载荷生成的 `vendor_boot` |
| 固件 | `piano-local-firmware` 0.7+os3.0.303.0 | Kali 钉的同一个 deb（出自上游 `xiaomipad-8pro-mainline` v1.3.1 的 `packages.zip`）；Wi-Fi/BT/GPU/触屏/音频 DSP 固件 |
| 图形 | Mesa 26.2.6（可选） | Adreno 830；编不出来时回退麒麟 Mesa 20 + llvmpipe |
| 触屏 | `device/piano-thp` | NT36532E THP 用户态处理，标定首启从原厂 `odm` 提取 |
| 摄像头 | `device/camera` | 上游 camerad 源码重编，CAMSS → v4l2loopback（`/dev/video40/41`） |
| 电源 | `device/power-management` | 电池保养（80% 上限）开关，桌面图标一键切换 |
| 指纹 | `integrations/openkylin` | 侧边 Goodix HAL 桥接、OpenKylin 驱动插件和生物特征管理工具接入 |

## 状态

- 流水线：`.github/workflows/build.yml`，ARM64 云端跑者；下载固定输入、解 squashfs、
  在麒麟 chroot 里装内核/固件/设备服务、编 Mesa/触屏，产出可刷镜像并发布到私有 Release。
- 内核：`.github/workflows/kernel.yml` 固定为 Linux `v7.4-rc4`，发布
  `7.4.0-rc4-piano9` 及对应模块。
- 真机：基础系统已运行；侧边指纹仍在按真实录入、匹配、异指拒绝和取消恢复四项验收。
  设备节点、固件加载或中断计数不能替代这些验收。
- 刷机前请备份，见 [docs/INSTALL.md](docs/INSTALL.md) 与 [docs/VALIDATION.md](docs/VALIDATION.md)。

## 安装（双系统，不影响 Android）

前提：`piano`、Bootloader 已解锁、电量 ≥ 40%、主机有 `adb` / `fastboot` / `zstd`，
且已经用 mainline 安装器（或原来的 Kali 安装）把 `userdata` 范围切成
`userdata`（Android）/ `linux_rootfs`（Linux）/ `linux_data`。

本镜像只覆盖 `linux_rootfs`，安卓数据留在 `userdata`，不擦不写。

1. 从 Release 下载 `root.sparse.img.zst.part-*`、`boot.img`、`init_boot.img`、
   `vendor_boot.img`、`SHA256SUMS`、`flash-piano.sh`。
2. 拼接并解压 rootfs：
   ```bash
   cat root.sparse.img.zst.part-* > root.sparse.img.zst
   sha256sum -c root.sparse.img.zst.sha256
   zstd -d root.sparse.img.zst
   ```
3. 进 Fastboot，确认 `fastboot getvar product` 是 `piano`，然后：
   ```bash
   bash flash-piano.sh --serial <SERIAL> --dir . --yes
   ```

脚本只写当前槽的 `boot` / `init_boot` / `vendor_boot`，然后擦写 `linux_rootfs`
并写入麒麟 rootfs。**不改 GPT**，cmdline 固定为 `root=PARTLABEL=linux_rootfs`。
`userdata`（Android）、`linux_data`、`ipados`（UniXNU）、`dtbo`、`vbmeta`、
`persist`、基带/标定分区都不碰。

## 云端构建

GitHub Actions 负责全部编译：

```bash
gh workflow run kernel.yml
gh workflow run openkylin-bridge.yml
gh workflow run build.yml
```

内核固定使用 `v7.4-rc4`；根文件系统的 ISO/固件输入仍从已校验的
`kernel-7.4.0-rc3-piano9` 资产包读取，内核单独使用 rc4，避免重复搬运大文件。

产物在 `out/`。ISO 已按 256 MiB 分片放在私有 Release，`fetch-inputs.sh` 优先从
那里拼接并校验；详见 [docs/BUILD.md](docs/BUILD.md)。

## 改了哪些“安装器本该做的事”

- 写 `/etc/fstab`（`PARTLABEL=linux_rootfs`），root 由 initramfs 按 cmdline 挂载
- 设置主机名、用户、密码、LightDM 自动登录
- 生成与 7.4 内核匹配的 initramfs，去掉 casper/live 配置
- 安装内核模块、固件、udev 规则、触屏/充电/扩容服务
- 首启 `resize2fs` 把 16 GiB 镜像扩到整个 `linux_rootfs`（512 GB 机型 60 GiB）

## 已知限制

- 触屏标定依赖原厂 `odm` 分区里的 `piano_nova_*_thp_config.ini`；提取失败时只能用
  USB/磁吸键盘鼠标。
- Mesa 26 在云端构建较慢，失败会自动回退到麒麟 Mesa 20（软件渲染）。
- 摄像头只有 camerad 守护进程（`/dev/video40` 后置、`/dev/video41` 前置）；自带 GTK4
  拍照应用没装，麒麟 V10 是 GTK3。
- 侧边指纹正在接入 OpenKylin 生物特征管理工具，尚未完成真机四项验收。
- 音量键、磁吸键盘、手写笔尚未逐项适配。
- 电池保养默认关闭（充电上限 100%）；桌面“电池保养”图标可切到 80%。
- 不是小米、麒麟软件或任何上游项目的官方支持版本。

## 许可

内核 GPL-2.0-only；本项目脚本 GPL-2.0-only（见 `LICENSE`）。麒麟 ISO
不随仓库分发，构建时从官方地址下载并校验 SHA-256；固件、Mesa 等保留各自许可。
