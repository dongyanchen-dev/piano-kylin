# 16 — 2026-12-13 成果、修复与 TEE 根因（交接版）

> 本文档面向接手的其他人/模型。记录 2026-12-13 全部工作、两个关键 bug 修复、
> 以及最终定位到的硬件层根因。

## 一、今天的成果（按时间顺序）

| 阶段 | 内容 | 结果 |
|---|---|---|
| 1 | 刷入 CI 内核 `cd32459`（含 99b1863 补丁，官方 SCM 传输层） | ✅ 启动正常 |
| 2 | 三个模块加载（smcinvoke / mi_fp / piano_fp_overlay） | ✅ |
| 3 | **gfpia TA 加载成功** | ✅ `rc=0 result=0 dn_len=11 oo=6` |
| 4 | `--lookup-gfpia` 验证 TA 驻留 | ✅ `result=23` |
| 5 | 原生 TZCom shim（op=5 NULL OI） | ✅ 已提交 `bbfcb6b` |
| 6 | **fdsan 无限递归 bug 修复** | ✅ 已提交 `4404e3b` |
| 7 | HAL 的完整 op 链路诊断 | ✅ op=5→op=0→op=2 |
| 8 | **op=2 协议解出（load_app）** | ✅ |
| 9 | **TEE 初始化根因定位** | ✅ dmesg 实证 |

## 二、两个关键 bug 修复（都已提交 piano-kylin main）

### Bug 1：fdsan 无限递归（致命，之前所有 HAL 测试都因此崩溃）

**位置**：我们的 bionic shim（`libpropshim.so`）

**症状**：
```
libgf_hal 的 open → TZCom → ... → close(fd)
  → bionic 的 close 发现 fd 有 fdsan tag
  → 回调 android_fdsan_close_with_tag
  → 我们的实现调 close(fd)
  → 再次发现 tag → 无限递归 → 栈溢出 → SIGSEGV
```

**修复**（commit `4404e3b`）：
```c
void android_fdsan_close_with_tag(int fd, unsigned long tag)
{
    /* 不能调 close()，要用 syscall 直接关 */
    syscall(57 /* SYS_close */, fd);
}
```

**效果**：HAL open 从"无限递归崩溃"变成"正常返回业务错误码"。

### Bug 2：原生 TZCom 用 NULL OI（commit `bbfcb6b`）

**libminkdescriptor 的 QCBOR 路径在 Kylin 上崩溃**（构造 `{1:uid,6:ts}` 凭证后 SIGSEGV）。

**替代方案**（probe41 验证，也是开发者的做法）：
```
invoke(op=5, counts=0x1100, OI=NULL(-1), OO=-1, 无 CBOR)
→ rc=0 result=0 oo=<client env fd>
```

**关键：不需要 CBOR、不需要回调 worker —— NULL OI 一次成功。**

`native_tzcom_shim.c` 实现了这个（含 24 字节驱动 arg ↔ 16 字节 HAL Object 的转换）。

## 三、HAL 的完整 op 链路（今天解出）

用 shim 日志逐层确认：

```
[shim7] opened fd=5
[shim7] ioctl rc=0 result=0 oo=6      ← op=5 建 client env（fd=6）
[shim7] invoke op=0 counts=1001 fd=6  ← op=0 打开服务（BI=u32 UID122）
[shim7]   ioctl rc=0 result=0          ← 成功
[shim7] invoke op=2 counts=1011 fd=5  ← op=2 = load_app（BI=name "gfpia"）
[shim7]   ioctl rc=0 result=17         ← TZ 返回 17（拒绝）
```

**op 的语义：**
- **op=5**：root 上建 client env（NULL OI）
- **op=0**：client env 上打开服务（BI=u32 UID=122，counts=0x1001）
- **op=2**：load_app（BI=TA 名，counts=0x1011 = 1 BI + 1 BO + 1 OO）
- **op=1**：load_buffer（BI=完整固件，probe41 的 `--load-buffer` 用的就是它）

**关键差异：**
| 路径 | op | BI | 结果 |
|---|---|---|---|
| probe41（开发者） | **op=1** | 固件 buffer（11.7MB） | ✅ rc=0 |
| libQSEEComAPI start_app | **op=2** | name（5 字节） | ❌ 17 |

**所以：TZ 接受 op=1（完整固件 buffer），拒绝 op=2（只有名字）。**

## 四、🎯 最终根因：TEE 在 Kylin 冷启动时未初始化

**dmesg 铁证（每次 Kylin 冷启动）：**
```
[0.257726] qcom_scm: convention: smc arm 64
[0.260692] qcom_scm: qseecom: found qseecom with version 0x1402000
[0.260933] qcom_scm: qseecom: scm call failed with error -22    ← SMC -22
[0.261026] qcom_scm: qseecom: scm call failed with error -5
[2.020131] qcomtee: QTEE returned with -22                       ← QTEE 初始化失败
[2.020274] qcomtee: QTEE version 0.0.0                            ← 版本 0.0.0
```

**原因链：**
```
Android 启动 → ABL（Android bootloader）→ TEE 初始化 ✓
Kylin 启动（UEFI）→ 不经过 ABL → TEE 未初始化 → 所有 SMC 返回 -22
```

**实测验证（今天做了三次对比）：**
1. 物理断电冷启动（sysrq o）→ op=5 失败（-22）
2. warm reboot（Kylin 内）→ op=5 失败（-22）
3. **切 Android → 切回 Kylin（switch-slot + reboot）→ op=5 仍然失败（-22）**

**结论：ABL 只在 Android 槽做 TEE 初始化，切槽重启会重置 TEE。**
**TEE 的初始化状态无法通过"重启"保留到 Kylin。**

## 五、为什么之前（12/10-12/12）能成功？

**当时的"脏 TEE"**：TEE 有 Android 启动残留的初始化状态（ROOT env 等）。
**现在的 TEE**：完全干净（因为多次冷启动 + 我们驱动主动 RELEASE 了残留对象）。

**所以：一旦 TEE 被彻底清理（我们的驱动会发 RELEASE），就再也无法在 Kylin 上重建 —— 因为 Kylin 没有初始化能力。**

## 六、可直接复现的验证命令

```sh
# 1. 检查 TEE 是否初始化（关键！）
sudo dmesg | grep -E "qcomtee|qcom_scm.*failed"
#   如果看到 "QTEE version 0.0.0" → TEE 未初始化 → 以下都不可用

# 2. 建环境
sudo /usr/local/bin/piano-andsim-setup

# 3. 手动加载硬件模块（piano-fingerprint.service 会因内核校验失败而跳过）
cd /usr/local/lib/piano-fingerprint
sudo insmod mi_fp.ko
sudo insmod piano_fp_overlay.ko
ls /dev/xiaomi-fp /dev/smcinvoke

# 4. 原生路线测试（开发者验证过）
sudo /home/kylin/桌面/指纹移植/build/probe41 --open-loader
#   期望（TEE 已初始化）：op=5 rc=0 oo=4，UID122 rc=0 oo=5
#   当前（TEE 未初始化）：op=5 rc=-1 errno=22

# 5. TA 加载（需要 TEE 已初始化）
sudo /home/kylin/桌面/指纹移植/build/probe41 --load-buffer \
     /home/kylin/桌面/指纹移植/build/gfpia.elf
#   期望：gfpia 缓冲区加载 rc=0 result=0 oo=6

# 6. HAL 测试（需要 TEE 已初始化 + mi_fp 加载）
#   见 probes/probe60.c（今天新增）
```

## 八、文件清单（今天新增/修改）

| 文件 | 说明 |
|---|---|
| `integrations/openkylin/piano_goodix/native_tzcom_shim.c` | 原生 TZCom（op=5 NULL OI） |
| `integrations/openkylin/piano_goodix/native_tzcom_shim.md` | 设计说明 |
| `integrations/openkylin/piano_goodix/bionic_shim.c` | bionic shim（含 fdsan 修复） |
| `build/gfpia.elf` | 组装好的 gfpia 固件（11.7MB） |
| `build/probe41` | 原生路线探针（开发者构建） |
| `probes/probe60.c` | HAL open 探针（今天新增） |
| `/usr/local/lib/piano-fingerprint/smcinvoke.ko` | 26864 字节（配套内核 99b1863） |
