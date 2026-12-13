# 摄像头：camerad 源码（麒麟侧重编）

麒麟镜像里没有 `piano-camera*` deb，所以这里直接收上游源码，构建时编出
`piano-camerad` 并装成 systemd 服务。内核侧用的是同一套 7.4.0-rc3-piano9：
`CONFIG_VIDEO_QCOM_CAMSS=m`、`s5kjn1`/`ov32d40`/`dw9768` 模块和
`extra/v4l2loopback.ko` 都在模块树里。

数据流：

```
S5KJN1 / OV32D40 -> CAMSS (msm_vfe*_video3) -> piano-camerad -> v4l2loopback
                                                              /dev/video40 后置
                                                              /dev/video41 前置
```

## 内容

| 文件 | 作用 |
|---|---|
| `piano-camerad.c` + `photo.h` / `photo-timing.c` / `manual-controls.h` / `nv12-bgrx.h` | camerad 本体（MIT），纯 libc + libm，不依赖 libcamera |
| `piano-camera-light-off` | 停流后清 LED 亮度，systemd 的 `ExecStopPost` 调它 |
| `50-piano-camera.conf` | WirePlumber：关掉 libcamera 监控、屏蔽 CAMSS 节点；麒麟 V10 用 PulseAudio 时无副作用 |
| `v4l2loopback.conf` | 模块参数：`video_nr=40,41`、`exclusive_caps=1`、`card_label="Rear Camera,Front Camera"` |
| `piano-camera.py` + `.desktop` | 上游 GTK4 拍照界面；麒麟 V10 只有 GTK3，**不安装**，留作以后移植 |
| `source.json` | 上游出处、提交、各文件 sha256（含修改说明） |

来源：`yzddmr6/xiaomipad-8pro-mainline@HEAD:device/camera/`，camerad 上游仓库
`blu-sharky/debian-piano@a75f8c5d5fa099d65c171ac839c2e3bb6c63ec45`，MIT。
相机补丁来自 `piano-kali` 的 `9a9160ec`。

## 构建

```bash
scripts/build-piano-camera.sh <rootfs>   # 镜像构建时由 chroot-setup.sh 调用
scripts/build-piano-camera.sh --local    # 真机上覆盖安装（要 root）
```

编译命令（aarch64 上 NEON 默认启用）：

```bash
gcc-10 -O2 -o piano-camerad piano-camerad.c photo-timing.c -lm
```

装好后 `systemctl status piano-camerad`；`v4l2-ctl -d /dev/video40 --list-formats`
应能看到 NV12（`PIANO_CAMERA_OUTPUT=bgrx` 可切 BGRx）。普通 V4L2 应用（Cheese、
ffmpeg、浏览器）直接用 `/dev/video40`/`41` 即可。
