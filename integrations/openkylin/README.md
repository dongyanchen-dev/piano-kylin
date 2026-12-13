# 小米平板 8 Pro 麒麟侧边 Goodix

**目前只有诊断候选，不能用于登录。** 旧版 fingerprint-bridge-latest 未验证私有函数表和真实匹配，勿安装或启用。新的诊断包不含安装器、后台服务、厂商库、固件、指纹或认证配置。不要把诊断程序放到旧服务的 ExecStart。

## 如何区分这些返回值

| 位置 | 观察到的值 | 能得出的结论 |
| --- | --- | --- |
| 厂商客户端或驱动 | -22 或 errno 22 | 需看错误阶段。还没取得客户端时，不能归因于固件。 |
| UID 122 的 op 2 | 17 | lookupTA 没找到内嵌镜像。 |
| UID 122 的 op 2 | 23 | 应用未加载。关闭控制句柄后再查，无法验证上一个会话是否保持。 |
| UID 122 的 op 1 | 0 且有控制对象 | loadFromBuffer 本次成功。仍须在持有对象时查询，再打开 HAL。 |
| QTEE 版本 | 0.0.0 | 版本查询失败可能留下初值，单凭此行无法认定引导失败。 |

依据为 [AppLoader 接口](https://github.com/yzddmr6/xiaomipad-8pro-mainline/blob/main/device/keyboard/auth/include/IQSEEComCompatAppLoader.h) 和 [Linux rc4 的客户端检查、版本查询和探测](https://github.com/torvalds/linux/blob/v7.4-rc4/drivers/tee/qcomtee/call.c#L636-L764)。
[空凭据只供内核使用](https://github.com/torvalds/linux/blob/v7.4-rc4/drivers/tee/qcomtee/call.c#L359-L386)。历史 shim 在云端隔离，不链接、不预加载。使用厂商自己的凭据、fdsan、CFI 和签名验证。

## 一次诊断的边界

只有设备主人另外同意真机测试后，才可在 B 槽麒麟进行。先核对候选包摘要、内核 notes、模块和当前设备树。相同的 7.4.0-rc4-piano9 字符串不足以确认兼容。保留原启动保护。内建指纹节点和旧动态 overlay 不能叠加使用。不要把 desktop DTB 当成 vendor_boot 刷入。

* `piano-goodix-check --preflight` 只检查运行条件和 DMA 堆节点，不调用 TEE。需要受信的 /opt/andsim 运行环境、原厂 libminkdescriptor.so 与 fingerprint.goodix.so。工具不处理用户提供的任意库路径，运行环境不能预加载旧 shim。先从 /opt/andsim/bionic 核对 libminkdescriptor.so，只有该路径不存在时才检查 /opt/andsim。仅允许这两个目录按上述顺序提供动态库。路径和权限检查不能替代原厂文件完整性核验。缺少 qcom,qseecom 堆可能影响后续 HAL 分配，不能用普通堆冒充。
* `--check-once` 最多执行一次厂商客户端初始化，打开 UID 122，先查 gfpia。仅查询返回 17 或 23 时，才从受保护的 /usr/local/lib/piano-fingerprint/gfpia.elf 读取本板原厂 11681880 字节镜像供安全环境验证。镜像必须事先经授权在设备端准备，程序不挂载分区。加载返回 16 时仅复查。签名、权限、传输、忙或无效对象错误均停止。
* 在控制对象存活时执行厂商 HAL 公共 open/close，之后逆序释放。没有手指操作，不选择用户组，不读写模板。记录最后一个阶段和数字结果即可，不上传设备日志。进程异常或超时后停止，不循环尝试。
* 若停在 vendor-client，按驱动的 validate、alloc-in、alloc-out、marshal-in、scm、service、marshal-out 区分失败位置。若没有驱动调用记录，应先查运行库或凭据回调。若复查成功而 HAL 打开失败，核对厂商监听器、DMA 堆及共享内存，勿继续反复加载固件。

## 管理工具接入

麒麟管理工具从 org.ukui.Biometric 获取设备。插件检查版本 3 的桥接库和独立套接字，旧服务不能接入。构建检查插件结构、回调偏移及符号。helper.c 实现版本 3 请求处理、用户隔离、已登记记录枚举、账号内按范围识别和取消，使用本地连接对端身份检查，目前仅编译和离线验证，缺少已核实的厂商私有函数表、可信录入授权和每个账号的持久化绑定。未提供可运行的认证守护进程，设备保持未连接。不能把目录、IRQ、超时、空指纹编号或另一账号的回调当作匹配。不允许按整组清除。

### 为什么要保留关闭前的结果

[UKUI 框架](https://github.com/ukui/biometric-authentication/blob/304af369c0f60b1aeb3327b4c3741bc4bf55b62a/src/lib/biometric_common.c#L647-L682) 在操作后调用 ops_close，[服务](https://github.com/ukui/biometric-authentication/blob/304af369c0f60b1aeb3327b4c3741bc4bf55b62a/src/biometric-authenticationd.c#L608-L632) 随后才读取 ops_result。
[相对结果接口](https://github.com/ukui/biometric-authentication/blob/304af369c0f60b1aeb3327b4c3741bc4bf55b62a/src/lib/biometric_common.c#L960-L1009) 会按当前状态重算百位。插件使用绝对结果和通知，关闭成功只恢复空闲状态，关闭失败覆盖为错误。识别结果向框架返回所属账号，不返回指纹槽号。空列表与查询错误分开。云端用开发头文件和模拟回调验证，真机运行库仍须单独验收。

### 如何定位 -22

[rc4 SCM 传输层](https://github.com/torvalds/linux/blob/v7.4-rc4/drivers/firmware/qcom/qcom_scm-smc.c) 在返回 Linux 错误前调用 [qcom_scm_remap_error](https://github.com/torvalds/linux/blob/v7.4-rc4/drivers/firmware/qcom/qcom_scm.h)。无效参数、无效地址和未映射的底层错误都可能变成 -EINVAL。因此需要确认错误来自驱动校验、分配、传输、响应处理还是厂商用户态。只有传输阶段失败时才需要进一步区分底层返回类别。不要上传寄存器值、内存地址或凭据。

## 真机验收

1. GetDrvList 仅列出一个 piano_goodix，GetDevList 显示该设备已连接。
2. 管理工具通过正式授权录入新手指，关闭重开仍能看到记录。
3. 同指得到验证结果 300，未录入手指得到结果 301。使用操作结果字段，不能用状态字段代替。
4. 取消得到 303，再用同指验证仍得到 300。超时或错误单独记录。
5. 保留原有密码、指纹和 A 槽。任何刷写、切槽或重启需另行确认。

### 账号内识别

`IDENTIFY uid start end` 仅处理指定账号。先取同一组内的登记记录，再执行一次厂商认证。操作编号、组、指纹编号及账号绑定一致且只有一个匹配项时返回对应槽号。插件将槽号换回框架需要的 UID。未知账号和空区间不会触发认证，组不一致、重复绑定、过期绑定和取消均不能返回成功。STOP 在录入绑定提交前生效时，不保存迟到的成功回调。厂商侧中断恢复仍须由可信实现负责。

云端的合成回调只测试协议和状态处理。没有通过平板验收，不启用系统认证。
