# 旧实验已停用

旧记录将查询结果 23 当成已驻留。高通 AppLoader 定义 23 为 APP_NOT_LOADED。
Linux rc4 的 qcomtee_root_object_check 将空凭据保留给内核，用户态应走厂商的正式凭据回调。
因此两个历史 shim 都不参与运行或打包。诊断使用原厂 libminkdescriptor、Bionic 的 fdsan 和 CFI。

详见 [麒麟侧边指纹接入](../README.md)。
