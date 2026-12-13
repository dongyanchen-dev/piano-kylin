# 开发约定

本仓库把麒麟 V10 ARM64 用户态适配到 Xiaomi Pad 8 Pro（`piano`，SM8750P）。

- 先读 `README.md`、`docs/BUILD.md`、`docs/INSTALL.md`、`docs/VALIDATION.md`。
- Windows 只用于主机侧准备/刷写；rootfs、内核模块、Mesa 的构建在 Linux arm64 上做。
- 不把序列号、蓝牙/Wi-Fi MAC、触屏标定、分区备份、SSH 私钥写入提交或镜像。
- 内核与 DTB 不在本仓库重编，默认使用 Release 里固定的 `7.4.0-rc3-piano9`；
  换内核必须同时换 `configs/piano.json` 的 release 与 SHA-256。
- 不修改 `ipados`、`dtbo`、`vbmeta`、`persist`、基带/标定分区。
- 任何会清空 `userdata` 的刷写都要用户明确授权；构建本身不碰设备。
- 构建成功只代表镜像自洽；真机能力逐项记录在 `docs/VALIDATION.md`，未测就写“未验证”。
