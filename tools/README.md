# tools

- `avbtool.py` — AOSP `external/avb` avbtool (MIT, header retained), used to pad
  `kernel/vendor_boot/piano-vendor-boot-1.0.payload` to the 96 MiB vendor_boot
  partition and append the AVB hash footer. The only local change is that the
  random salt uses `os.urandom()` instead of `/dev/urandom`, so the same script
  runs on Windows hosts. On Linux, `scripts/build-vendor-boot.sh` still prefers
  a system `avbtool` when one is installed.
- `verified_iso_dl.py`, `mkbootimg.py`, `patch-boot-cmdline.py` — build helpers.
