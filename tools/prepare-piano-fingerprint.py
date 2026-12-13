#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Add the piano-only vendor transport and sensor to a fresh rc4 build tree."""
from pathlib import Path
import shutil
import sys

repo = Path(__file__).resolve().parents[1]
tree = Path(sys.argv[1])
qcom = tree / "drivers/firmware/qcom"
misc = tree / "drivers/misc"
dts = tree / "arch/arm64/boot/dts/qcom"


def append(path, marker, addition):
    before = path.read_text()
    if marker in before:
        raise SystemExit(f"Unexpected duplicate {marker} in {path}")
    path.write_text(before.rstrip() + "\n\n" + addition.strip() + "\n")


def copy(src, dest):
    if dest.exists():
        raise SystemExit(f"Refusing to overwrite {dest}")
    shutil.copyfile(repo / src, dest)


def once(text, marker, replacement):
    if text.count(marker) != 1:
        raise SystemExit(f"SCM source changed at {marker}")
    return text.replace(marker, replacement)


scm = qcom / "qcom_scm.c"
code = scm.read_text()
for required in ("pool_config.initial_size = 0;",
                 "pool_config.policy = QCOM_TZMEM_POLICY_ON_DEMAND;",
                 "EXPORT_SYMBOL(qcom_scm_qtee_invoke_smc);",
                 "EXPORT_SYMBOL(qcom_scm_qtee_callback_response);"):
    if required not in code:
        raise SystemExit(f"Missing rc4 SCM prerequisite: {required}")
anchor = "\treturn __scm->mempool;\n}"
code = once(code, anchor, anchor + "\nEXPORT_SYMBOL_GPL(qcom_scm_get_tzmem_pool);")
code = once(code, "pool_config.max_size = SZ_256K;",
            'pool_config.max_size = of_machine_is_compatible("xiaomi,piano") ? SZ_32M : SZ_256K;')
scm.write_text(code)

copy("kernel/smcinvoke-direct/smcinvoke.c", qcom / "smcinvoke.c")
copy("kernel/fp-driver/mi_fp.c", misc / "mi_fp.c")
copy("kernel/fp-driver/piano-fingerprint.dtsi", dts / "piano-fingerprint.dtsi")
append(dts / "sm8750-xiaomi-piano-desktop.dts", "piano-fingerprint.dtsi",
       '#include "piano-fingerprint.dtsi"')
append(qcom / "Kconfig", "config SMCINVOKE", """
config SMCINVOKE
	tristate "Piano vendor QTEE client"
	depends on QCOM_SCM && QCOM_TZMEM_MODE_SHMBRIDGE && OF && ARM64
""")
append(misc / "Kconfig", "config MI_FP", """
config MI_FP
	tristate "Piano fingerprint power, reset and IRQ"
	depends on OF && GPIOLIB && NET && REGULATOR && PINCTRL
""")
append(misc / "Makefile", "CONFIG_MI_FP", "obj-$(CONFIG_MI_FP) += mi_fp.o")
append(qcom / "Makefile", "CONFIG_SMCINVOKE", "obj-$(CONFIG_SMCINVOKE) += smcinvoke.o")
