# 2026-12-16: 指纹走通（qcomtee + gfpia，OpenKylin 生物特征管理已可用）

结论：采用 BigfootACA 的 mainline `qcomtee` 路线替代 smcinvoke 路线，在 Kylin 上
完成 gfpia TA 加载、录入、验证，并接入系统「生物特征管理」(biometric-authentication)。

## 结果

* `/dev/tee0` (impl_id=4 QTEE, OBJREF cap) + `qcomtee` 模块（含 SHM DMA32/CMA 补丁）
* `gfpia-test enrol` → `enrolled group 0, finger 3102691606` → `stored` → `after: 1 finger(s)`
* `gfpia-test verify` → `matched finger 3102691606 in group 0`
* 生物特征管理（biometric-authenticationd）里出现设备 **piano_gfpia**（驱动 id 125）
  → GUI 录入成功 → D-Bus GetFeatureList 返回 uid=1000 / index=1 / name=1

## 改了什么（相对上游）

1. 内核
   * `kernel/patches/0021-tee-qcomtee-shm-dma32-cma.patch`（commit 5839935）
     qcomtee 的 SHM 原来从高地址分配（kprobe 抓到 outbuf paddr=0x9_9cc9a000），
     QTEE 对 >=4GiB 的物理地址返回 -22。补丁让 SHM 用 DMA32 + CMA fallback。
   * `kernel/configs/kylin.config`：`CONFIG_UIO=y`（commit 8133be3）
2. 模块 / overlay
   * `kernel/fp-driver/xiaomi-fp-uio.c`（BigfootACA 的 UIO 驱动）经 piano-kali module
     workflow 编译为 xiaomi-fp-uio.ko（commit 9e7e1e3 在 piano-kali fix/piano-fingerprint）
   * `piano_fp_overlay.ko` 的 compatible 字符串在二进制里打补丁：
     `xiaomi,piano-fingerprint` → `goodix,gf3656zs1`（bytes 同长），使 UIO 驱动能 bind
3. 用户态
   * `/usr/lib/firmware/qcom/sm8750/xiaomi/piano-fp/`：gfpia.mdt + b00..b08（modem 分区）
     + 20 个 request/payload（goodix-gfpia-gen.py 从 libgf_hal.so 两个模型生成）
   * `qcomtee-fs-supplicant`（TA storage listener 10/0x7000）→ /opt/piano-gfpia/
4. 新增 OpenKylin 插件 `integrations/openkylin/qcomtee/piano_gfpia.c`
   * 把 gfpia.c/gfpia-tee.c 的 API 映射到 biometric `bio_dev` ops
     (ops_configure/open/close/enroll/verify/identify/search/clean/get_feature_list/...)
   * 关键坑：`ops_get_dev_status_mesg` / `ops_get_ops_result_mesg` / `ops_get_notify_mid_mesg`
     必须非 NULL（返回 NULL 走框架默认文案）—— 设成 NULL 会让 daemon 段错误 → GUI 闪退
   * 进度提示：`bio_set_notify_abs_mid(dev, NOTIFY_COMM_IDLE)` + 回调返回自己的缓冲文字
   * `enroll.map` (`/var/lib/piano-gfpia/enroll.map`) 映射 uid/index ↔ TA group/finger
5. systemd
   * `piano-gfpia-modules.service`（insmod overlay + uio）
   * `piano-gfpia-supplicant.service`（qcomtee-fs-supplicant --state-root /var/lib/xiaomi-fingerprint）
   * `biometric-authentication.service.d/piano-gfpia.conf`（排序）

## 安装

见 `integrations/openkylin/qcomtee/README.md` 与 `install-qcomtee-fingerprint.sh`。

## 备注

* 旧的 smcinvoke 路线（integrations/openkylin/piano_goodix）仍保留但未通：
  HAL 需要 dma-buf OI (mem_object) 与 IClientEnv listener (op=0 0x1101 返回 10)。
* 两条路线共用同一个 gfpia TA，但硬件驱动 (mi_fp vs xiaomi-fp-uio) 互斥 —— 当前 DT overlay
  是 `goodix,gf3656zs1`，即 qcomtee 路线生效。
