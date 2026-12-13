# Single-repository consolidation

Canonical repository: `dongyanchen-dev/piano-kali`.

| Branch | Role |
| --- | --- |
| `main` | Kali userland |
| `kylin` | unified Kylin userland, kernel and fingerprint work |

The former repositories `dongyanchen-dev/piano-kylin` and
`dongyanchen-dev/android_kernel_xiaomi_sm8750` have been deleted after their
complete Git histories were saved as bundles in release `repo-archive-b8` and
their Kylin build inputs were migrated to release `kylin-inputs-legacy`.

Source merge order:

1. `piano-kylin/main` supplied the Kylin ISO/rootfs build.
2. `android_kernel_xiaomi_sm8750/main` supplied kernel patches, later
   camera/audio/Bluetooth userspace work in `usr/`, and documentation.
3. The former fingerprint branch supplied the latest QTEE, side sensor and
   openKylin biometric integration.

Do not recreate feature branches for routine Kylin work. Use `kylin`; Kali
belongs only on `main`.
