# native_tzcom_shim.c — 原生 op=5 替代 libminkdescriptor 的 QCBOR 路径

## 背景（2026-12-13 实测）

`libminkdescriptor.so` 的 `TZCom_getClientEnvObject` 在 Kylin 上
（内核 7.4.0-rc4-piano9 + 官方 SCM 传输层）会在 `QCBOREncode_Finish2`
之后崩溃（SIGSEGV，栈溢出）。同样的调用换成原生 ioctl 则完全正常。

## 实测成功的调用（probe41）

```
open("/dev/smcinvoke")
invoke(op=5, counts=0x1100, OI=NULL(-1), OO=-1, 无 CBOR)
-> rc=0 result=0 oo=<fd>
```

注意与库路径的差别：

| | OI | CBOR | 结果 |
|---|---|---|---|
| libminkdescriptor | 回调对象 | `{1:uid,6:ts}` | SIGSEGV |
| 原生（本 shim） | **NULL(-1)** | **无** | rc=0 |

## 本 shim 做什么

实现 `TZCom_getClientEnvObject(struct object *out)`：

1. 原生 ioctl 建 client env（如上）
2. 返回 `out = { invoke = my_invoke, context = client_env_fd }`
3. `my_invoke` 把 HAL 的 16 字节 Object ABI 转成驱动的 24 字节 arg，
   转发 ioctl，把 OO 的 fd 包装回 Object

## 已验证

- op=5 建 client env：`rc=0 result=0 oo=9`（helper journal 实测）
- TA 加载（probe41 原生路线）：client env → UID122 服务 → gfpia 固件
  `rc=0 result=0 oo=6`，`--lookup-gfpia` result=23（TA 驻留）

## 未解决（阻塞 HAL）

`libQSEEComAPI` 的 `QSEECom_start_app` 在拿到 client env 后：

1. `TimedRetryForwarder_new(419488, 5, invoke, context, &wrapped)`
2. **CFI 检查**：`cmp invoke, 0xf470`（`CListenerCBO_open` thunk），不等则跳错误
3. 在 wrapped 上调 `op=0, counts=0x1001`（打开 UID122 服务）

`0xf470` 对应的是 `CListenerCBO_open`，它只完成 op=0 的固定序列，
不是通用 invoke，所以本 shim 的 Object 通过不了这条路径。

绕过尝试（3 处 CFI `b.ne` patch 成 nop）之后仍在
`TimedRetryForwarder` 路径内崩溃 —— 说明该路径依赖完整的
CListenerCBO 语义（dma-buf + 328 字节对象 + 生命周期）。

## 结论

- 原生路径（本 shim + probe41）已能建立 client env、打开 UID122 服务、
  加载 gfpia TA —— 内核与驱动侧是好的。
- HAL（libgf_ca → libQSEEComAPI）需要 CListenerCBO；要么修
  libminkdescriptor 的 QCBOR 崩溃，要么实现完整的 CListenerCBO。
