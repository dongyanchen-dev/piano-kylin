# 构建

## 主机

- **CI**：GitHub Actions `ubuntu-24.04-arm`，全部编译在云端完成。
- **本地**：只用于查看或刷机，不是本项目当前的工作路径。

## 输入

`scripts/fetch-inputs.sh` 全部下载并校验：

| 文件 | 来源 | 用途 |
|---|---|---|
| `kylin.iso` | 本仓库 Release 的 `kylin.iso.part-*`（256 MiB 分片），缺失时才回退麒麟官方地址 | 4,368,766,976 B，SHA-256 `1cd8691e…` |
| `piano-kernel-7.4.0-rc4-piano9.tar.gz` | 本仓库 Release `kernel-7.4.0-rc4-piano9-b49058513686` | `Image`、DTB、rc4 模块 |
| `piano-local-firmware_*.deb` | 固定输入 Release | Wi-Fi/BT/GPU/触屏/音频固件 |
| `piano-npu-firmware_*.deb` | 固定输入 Release | NPU 固件（本镜像未启用） |
| `kernel/vendor_boot/piano-vendor-boot-1.0.payload` | 仓库内（不是下载） | 已知可启动的 DTB + vendor ramdisk，构建时补 96 MiB + AVB hash |
| `boot-ram-maintenance.img` | 固定输入 Release | 改 GPT / 维护用，可选 |
| `mesa-26.2.6.tar.xz` | mesa3d.org | Adreno 830 图形栈 |
| `libdrm-2.4.124.tar.xz` | freedesktop.org | Mesa 26 依赖 |
| `Python-3.10.14.tgz` | python.org | Mesa 26 要求 Python ≥ 3.10 |
| `glslang-14.0.0.tar.gz` | KhronosGroup/glslang 14.0.0 | turnip 编译期需要的 GLSL/SPIR-V 前端（Mesa 传 `--no-link`，需 13+；Kylin 源只有 8.13） |
| `json.hpp` | nlohmann/json 3.11.3 | `piano-thp` 需要 |

Release 资产在私有仓库里，需要 `GH_TOKEN`（CI 用 `github.token`）。
ISO 分片、固件和维护镜像仍从 `kernel-7.4.0-rc3-piano9` 输入 Release 读取；
内核已经单独切到 rc4。大文件不重复搬运，两个 Release 的用途由 `scripts/fetch-inputs.sh`
中的 `INPUT_TAG` 与 `configs/piano.json` 的 `kernel.tag` 明确区分。

## 云端一条命令

```bash
gh workflow run openkylin-bridge.yml
gh workflow run kernel.yml
gh workflow run build.yml
```

常用开关（`build.yml` 的 workflow dispatch 输入）：

| 变量 | 默认 | 说明 |
|---|---|---|
| `with_mesa` | `true` | 编 Mesa 26；失败自动回退 Mesa 20 |
| `with_thp` | `true` | 编触屏守护进程 |
| `root_size` | `16G` | ext4 初始大小，首启扩到整个 `linux_rootfs`（512 GB 机型 60 GiB） |
| `publish` | `true` | 发布可刷镜像 |

## 阶段

1. 校验输入 SHA-256，并硬性检查内核 release 必须是 `7.4.0-rc4-piano9`。
2. `xorriso` 取出 `/casper/filesystem.squashfs`，`unsquashfs` 展开。
3. 建 16 GiB ext4，`rsync -aHAX` 写入原版 rootfs。
4. chroot（ARM64 原生）：装 `g++-10`/X11/Mesa 依赖，装内核模块与固件，写 fstab/用户/
   LightDM，装 udev 与 systemd 服务。
5. 编 `piano-thp`（gcc-10，C++20；`std::bit_cast` 已换成 memcpy 兼容实现）。
   编 `piano-camerad`（`device/camera`，C；失败只告警，不影响启动）。
6. 编 Python 3.10 → libdrm 2.4.124 → Mesa 26.2.6（只开 freedreno + X11/GLX/EGL）。
7. `mkinitramfs`：`MODULES=list` + `zram`，hook 只带 `qcom/gen80000_*` GPU 固件。
8. `mkbootimg` 拼 `boot.img` / `init_boot.img`；`vendor_boot.img` 用已知可启动原件。
9. `img2simg` 生成 sparse rootfs，写 `SHA256SUMS` / `manifest.json`。

## 产物

```text
root.sparse.img.zst.part-*   麒麟 rootfs（Release 分成 1.8 GB 分片）
boot.img                     7.4.0-rc4-piano9 + 麒麟 initramfs（root=linux_rootfs）
init_boot.img                空 ramdisk
vendor_boot.img              known-good DTB + vendor ramdisk
boot-ram-maintenance.img     维护镜像（可选）
initrd.img-7.4.0-rc4-piano9  单独保留，便于排查
SHA256SUMS / manifest.json
flash-piano.sh / INSTALL.md
```

## 换内核

改 `configs/piano.json` 的 `kernel.release` / `asset` / `sha256` / `tag` / `repo`，
再更新 `scripts/fetch-inputs.sh` 的默认 `INPUT_TAG` 仅在需要一起更换固件输入时调整。
**不要**把新编 DTB 直接塞进 `vendor_boot`；换内核只刷 `boot`
（`flash-piano.sh --boot-only`）。

## 在平板上重编 Mesa

系统里带了构建脚本和补丁：`/opt/piano/tools/build-mesa-kylin.sh` 与
`/opt/piano/tools/vendor/mesa/`。日常开发不在平板重编；只有现场排障才使用该脚本。
