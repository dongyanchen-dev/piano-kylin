# 构建

## 主机

- **CI**：GitHub Actions `ubuntu-24.04`（x86_64），用 `qemu-user-static` 跑麒麟
  arm64 chroot。私有仓库 + 免费账户用不了 `ubuntu-24.04-arm`，所以默认走 qemu。
- **本地**：Linux arm64 最快；x86_64 需要 `qemu-user-static`、`binfmt-support`。

```bash
sudo apt-get install -y \
  qemu-user-static binfmt-support squashfs-tools xorriso p7zip-full \
  rsync e2fsprogs android-sdk-libsparse-utils aria2 curl \
  ca-certificates xz-utils zstd python3 file mkbootimg
sudo update-binfmts --enable qemu-aarch64
```

## 输入

`scripts/fetch-inputs.sh` 全部下载并校验：

| 文件 | 来源 | 用途 |
|---|---|---|
| `kylin.iso` | 本仓库 Release 的 `kylin.iso.part-*`（256 MiB 分片），缺失时才回退麒麟官方地址 | 4,368,766,976 B，SHA-256 `1cd8691e…` |
| `piano-kernel-7.4.0-rc3-piano9.tar.gz` | 本仓库 Release | `Image`、`piano-boot.dtb`、模块 |
| `piano-local-firmware_*.deb` | 本仓库 Release | Wi-Fi/BT/GPU/触屏/音频固件 |
| `piano-npu-firmware_*.deb` | 本仓库 Release | NPU 固件（本镜像未启用） |
| `kernel/vendor_boot/piano-vendor-boot-1.0.payload` | 仓库内（不是下载） | 已知可启动的 DTB + vendor ramdisk，构建时补 96 MiB + AVB hash |
| `boot-ram-maintenance.img` | 本仓库 Release | 改 GPT / 维护用，可选 |
| `mesa-26.2.6.tar.xz` | mesa3d.org | Adreno 830 图形栈 |
| `libdrm-2.4.124.tar.xz` | freedesktop.org | Mesa 26 依赖 |
| `Python-3.10.14.tgz` | python.org | Mesa 26 要求 Python ≥ 3.10 |
| `glslang-14.0.0.tar.gz` | KhronosGroup/glslang 14.0.0 | turnip 编译期需要的 GLSL/SPIR-V 前端（Mesa 传 `--no-link`，需 13+；Kylin 源只有 8.13） |
| `json.hpp` | nlohmann/json 3.11.3 | `piano-thp` 需要 |

Release 资产在私有仓库里，需要 `GH_TOKEN`（CI 用 `github.token`）。
ISO 分片在 `kernel-7.4.0-rc3-piano9` Release 中；`fetch-inputs.sh` 把它们拼接后
校验完整 SHA-256。本地已经有校验过的 ISO 时，直接放到 `inputs/kylin.iso` 就会跳过下载。
GitHub 的上传网关会掐断超过约 20 分钟的单文件上传，所以分片固定为 256 MiB。

## 一条命令

```bash
GH_TOKEN=... bash scripts/fetch-inputs.sh
sudo bash scripts/build-kylin.sh
```

常用开关（环境变量）：

| 变量 | 默认 | 说明 |
|---|---|---|
| `WITH_MESA` | `1` | 编 Mesa 26；失败自动回退 Mesa 20 |
| `WITH_THP` | `1` | 编触屏守护进程 |
| `ROOT_SIZE` | `16G` | ext4 初始大小，首启扩到整个 `linux_rootfs`（512 GB 机型 60 GiB） |
| `RECREATE` | `0` | `1` 强制重建 root.img |
| `OUT_DIR` / `WORK_DIR` | `out` / `.work` | 产物 / 临时目录 |

## 阶段

1. 校验输入 SHA-256。
2. `xorriso` 取出 `/casper/filesystem.squashfs`，`unsquashfs` 展开。
3. 建 16 GiB ext4，`rsync -aHAX` 写入原版 rootfs。
4. chroot（qemu）：装 `g++-10`/X11/Mesa 依赖，装内核模块与固件，写 fstab/用户/
   LightDM，装 udev 与 systemd 服务。
5. 编 `piano-thp`（gcc-10，C++20；`std::bit_cast` 已换成 memcpy 兼容实现）。
   编 `piano-camerad`（`device/camera`，C；失败只告警，不影响启动）。
6. 编 Python 3.10 → libdrm 2.4.124 → Mesa 26.2.6（只开 freedreno + X11/GLX/EGL）。
7. `mkinitramfs`：`MODULES=list` + `zram`（UFS/MSM/EXT4 都是 built-in），hook 只带
   `qcom/gen80000_*` GPU 固件，initrd 很小。
8. `mkbootimg` 拼 `boot.img` / `init_boot.img`；`vendor_boot.img` 用已知可启动原件。
9. `img2simg` 生成 sparse rootfs，写 `SHA256SUMS` / `manifest.json`。

## 产物

```
root.sparse.img.zst.part-*   麒麟 rootfs（Release 分成 1.8 GB 分片）
boot.img                     7.4.0-rc3-piano9 + 麒麟 initramfs（root=linux_rootfs）
init_boot.img                空 ramdisk
vendor_boot.img              known-good DTB + vendor ramdisk
boot-ram-maintenance.img     维护镜像（可选）
initrd.img-7.4.0-rc3-piano9  单独保留，便于排查
SHA256SUMS / manifest.json
flash-piano.sh / INSTALL.md
```

## 换内核

改 `configs/piano.json` 的 `kernel.release` / `asset` / `sha256`，把新内核 tar.gz
传到同名 Release（或改 `scripts/fetch-inputs.sh` 的 `KERNEL_TAG`）。**不要**把新编
DTB 直接塞进 `vendor_boot`；换内核只刷 `boot`（`flash-piano.sh --boot-only`）。

## 在平板上重编 Mesa

系统里带了构建脚本和补丁：`/opt/piano/tools/build-mesa-kylin.sh` 与
`/opt/piano/tools/vendor/mesa/`。脚本会：

- 用 `gcc-10`（麒麟源的 `cc` 是 9.3，Mesa 26 在 9.3 上没跑过）；
- 检测 bison 版本；麒麟自带 3.5.1，自动去掉 Mesa 26 里只有 bison ≥ 3.6 才支持的
  `-Wcounterexamples`（否则报 `invalid argument 'counterexamples' for '--warning'`）；
- 源码包缺失时按 `configs/piano.json` 的固定 URL 下载并校验 sha256；
- 缺 `x11-xcb.pc` 时只从 deb 里取头文件和 pkg-config 文件，不降级 `libx11-xcb1`，
  并补上 `libX11-xcb.so` 链接名（否则 GLX/EGL 最后链接时报 `cannot find -lX11-xcb`）；
- 去掉 freedreno 开发工具用的 libarchive/libxml2 fallback，省掉从 wrapdb 下载并
  编译这两个 subproject 的十几分钟；
- 同时编 turnip（`-Dvulkan-drivers=freedreno`），把
  `share/vulkan/icd.d/freedreno_icd.aarch64.json` 注册到 `/etc/vulkan/icd.d/`，
  桌面本身用 OpenGL（`glxinfo -B`），Vulkan 应用用 `vulkaninfo` 验证。

```bash
sudo apt install -y gcc-10 g++-10 make pkg-config git curl xz-utils python3 \
    ninja-build bison flex libssl-dev zlib1g-dev libffi-dev libbz2-dev \
    libreadline-dev libsqlite3-dev liblzma-dev libncurses-dev uuid-dev \
    libglvnd-dev libx11-dev libxext-dev libxrandr-dev libxi-dev libxfixes-dev \
    libxxf86vm-dev libxcb1-dev libxcb-glx0-dev libxcb-shm0-dev libxcb-dri2-0-dev \
    libxcb-dri3-dev libxcb-present-dev libxcb-sync-dev libxcb-xfixes0-dev \
    libxcb-randr0-dev libxshmfence-dev libudev-dev libexpat1-dev libzstd-dev
sudo bash /opt/piano/tools/build-mesa-kylin.sh
```

装到 `/opt/piano/mesa-26.2.6`，同时写好 `/etc/ld.so.conf.d/90-piano-mesa.conf` 和
`/etc/environment`（`LIBGL_DRIVERS_PATH`、`MESA_LOADER_DRIVER_OVERRIDE=msm`）。
重登或重启后 `glxinfo -B` 应显示 `msm`，`/opt/piano/mesa-26.2.6/lib/aarch64-linux-gnu/dri`
里应有 `msm_dri.so`。构建中途失败可原样重跑：已编好的目标会复用，只重来失败的部分。