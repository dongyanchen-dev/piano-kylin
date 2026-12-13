# Piano 侧边 Goodix 指纹接入

分支基线：`kylin`。测试分支：`fix/kylin-fingerprint`。

## OpenKylin 生物识别框架

管理工具通过 `org.ukui.Biometric` 展示设备。服务读取
`/etc/biometric-auth/biometric-drivers.conf`，用 `dlopen` 加载驱动 `.so`，再调用
`ops_configure` 注册操作集合。设备只有在 `ops_discover` 报告连接后才会出现在管理工具中。

现有通用 USB 驱动找不到侧边设备，因为该传感器不是 USB 指纹仪，而是经 QTEE/SCM 通道访问的
Goodix 安全应用。接入需要单独的 `piano_goodix` 插件，不能把中断计数或固定返回值当作指纹结果。

## 接入边界

1. 驱动负责电源、复位、中断通知和 QTEE/SCM 传输。
2. 厂商 HAL 负责与 Goodix TA 建立会话、采集、录入和匹配。
3. `piano_goodix` 只桥接这些正式接口到 OpenKylin 的 `bio_dev` 操作集合。
4. 不修改 PAM、认证开关或已有模板；不伪造 `OPS_ENROLL_SUCCESS`、`OPS_VERIFY_MATCH`。
5. 验收必须通过管理工具真实录入，同一手指匹配，另一未录入手指明确不匹配。

## 当前状态

- 测试分支已建立。
- 侧边驱动和 SCM/QTEE 修复需要迁入该分支并经过云端构建。
- 插件源码、云端模块构建和管理工具 ABI 检查仍待完成。
- 平板只用于最终指纹实测。
