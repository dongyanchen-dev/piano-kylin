#!/usr/bin/env python3
"""Check fingerprint wiring on the desktop DTB. Requires fdtget."""

import argparse
import subprocess
from pathlib import Path


SENSOR = "/soc@0/xiaomi_fingerprint"
TLMM = "/soc@0/pinctrl@f100000"
PMIC = "/soc@0/rsc@16500000/regulators-0"
L9B = PMIC + "/ldo9"
PINS = TLMM + "/fingerprint-default-state"


def validate(dtb):
    def get(node, prop, fmt="s"):
        result = subprocess.run(
            ["fdtget", "-t", fmt, str(dtb), node, prop],
            capture_output=True, text=True,
        )
        if result.returncode:
            raise ValueError(f"{node}/{prop}: {result.stderr.strip()}")
        return result.stdout.strip()

    def cells(node, prop):
        return [int(value, 16) for value in get(node, prop, "x").split()]

    def expect(node, prop, expected):
        actual = cells(node, prop) if isinstance(expected, list) else get(node, prop)
        if actual != expected:
            raise ValueError(f"{node}/{prop}: got {actual!r}, expected {expected!r}")

    def handle(node):
        values = cells(node, "phandle")
        if len(values) != 1 or values[0] in (0, 0xffffffff):
            raise ValueError(f"Invalid phandle for {node}")
        return values[0]

    children = subprocess.check_output(["fdtget", "-l", str(dtb), "/firmware"], text=True)
    if "piano-stock-overlay" in children.splitlines():
        expect("/firmware/piano-stock-overlay", "status", "disabled")
    expect(SENSOR, "compatible", "xiaomi,piano-fingerprint")
    expect(PMIC, "compatible", "qcom,pm8550-rpmh-regulators")
    expect(PMIC, "qcom,pmic-id", "b")
    expect(L9B, "regulator-min-microvolt", [3296000])
    expect(L9B, "regulator-max-microvolt", [3300000])
    expect(TLMM, "compatible", "qcom,sm8750-tlmm")
    expect(SENSOR, "vdd-supply", [handle(L9B)])
    expect(SENSOR, "reset-gpios", [handle(TLMM), 73, 1])
    expect(SENSOR, "irq-gpios", [handle(TLMM), 85, 0])
    expect(SENSOR, "pinctrl-0", [handle(PINS)])
    expect(SENSOR, "netlink-event", [25])
    expect(PINS + "/reset-pins", "pins", "gpio73")
    expect(PINS + "/irq-pins", "pins", "gpio85")
    for node in (SENSOR, TLMM, PMIC, L9B):
        props = subprocess.check_output(["fdtget", "-p", str(dtb), node], text=True)
        if "status" in props.splitlines() and get(node, "status") not in ("ok", "okay"):
            raise ValueError(f"Device disabled at {node}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", type=Path)
    args = parser.parse_args()
    try:
        validate(args.dtb)
    except ValueError as exc:
        parser.error(str(exc))
    print("piano fingerprint: L9B, reset GPIO73, IRQ GPIO85, netlink 25")
