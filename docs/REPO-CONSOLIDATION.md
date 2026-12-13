# Repository separation

Canonical repositories:

| Repository | Role |
| --- | --- |
| `dongyanchen-dev/piano-kali` | Kali userland and Kali kernel flow |
| `dongyanchen-dev/piano-kylin` | Kylin V10 userland, kernel and fingerprint work |

This repository contains only the unified Kylin tree. The former separate
`piano-kylin` and `android_kernel_xiaomi_sm8750` repositories were consolidated
here after their complete Git histories were saved as bundles and their build
inputs were migrated to a Release.

Source merge order:

1. The former Kylin rootfs repository supplied the ISO/rootfs build.
2. The former kernel-only repository supplied kernel patches and later
   camera/audio/Bluetooth userspace work in `usr/`.
3. The former Kylin fingerprint branch supplied the latest QTEE, side sensor
   and openKylin biometric integration.

All routine Kylin development belongs in this repository. Kali development
belongs only in `piano-kali`.
