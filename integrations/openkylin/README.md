# OpenKylin 侧边指纹接入

该目录只做 OpenKylin 生物识别框架接入，不改 PAM、认证开关或已有指纹模板。

## 为什么管理工具看不到侧边传感器

管理工具通过 `org.ukui.Biometric` 获取设备。服务读取
`/etc/biometric-auth/biometric-drivers.conf`，用 `dlopen()` 加载每一项的 `Driver`，
再调用插件的 `ops_configure()` 和 `ops_discover()`。当前系统里的 USB 驱动不会发现
Piano 的 TEE 侧边传感器，所以列表中只有 USB 和微信认证设备。

## 插件边界

`piano_goodix.c` 是 OpenKylin 驱动插件。它通过
`/usr/local/lib/piano-fingerprint/libpiano_goodix_bridge.so` 使用 Goodix 厂商 HAL；
桥接库再与 Bionic 辅助进程通信。这样 glibc 的认证服务不会直接加载 Bionic 厂商库。

桥接库不存在、API 版本不符或探测失败时，`ops_discover()` 返回 0，不显示设备。
只有厂商 HAL 能真实打开并完成录入/验证后才允许它返回连接状态。

## 配置

配置文件加入：

```ini
[piano_goodix]
Enable=true
Driver=/usr/lib/biometric-authentication/drivers/piano_goodix.so
```

安装时先备份原配置，不覆盖已有用户数据：

```sh
sudo sh integrations/openkylin/install.sh /path/to/piano_goodix.so
```

安装脚本不自动重启服务。需要重新加载插件时，应先确认没有正在进行的指纹操作。

## 云端检查

`.github/workflows/openkylin-fingerprint.yml` 下载固定版本的 OpenKylin rc20 开发头文件，
编译插件并检查 `ops_configure` 导出符号。产物是 ARM64 `.so`。

## 验收门槛

1. `GetDrvList` 出现唯一 `piano_goodix`，且 `GetDevList` 显示已连接。
2. 管理工具中真实录入手指出新模板，重新打开后仍存在。
3. 同一手指验证返回 `OPS_VERIFY_MATCH`。
4. 未录入的另一根手指返回 `OPS_VERIFY_NO_MATCH`。
5. 用户取消后停止采集，并重新验证成功。

设备节点存在、中断计数增加、固件加载成功都不能替代以上结果。
