#!/usr/bin/env python3
"""Add regulator-always-on to the panel rails in sm8750-piano.dts.

Why: the panel node's vsp/vsn/avdd supplies only go live once every supplier
resolves, and avdd transitively waits on the PMIC glink "pen-boost" rail. When
ADSP/PDR fails to come up that probe defers forever, the panel never binds, and
regulator core powers the rails off ~30 s into boot - a black screen over a
live system (dmesg: "display_panel_vsn: disabling"). The bootloader leaves
these rails on, so keeping them permanently enabled matches hardware state.

Idempotent: running it twice changes nothing.
"""
from __future__ import annotations

import pathlib
import re
import sys

NODES = ("display_panel_avdd", "display_panel_vsp", "display_panel_vsn")


def patch_node(text: str, name: str) -> tuple[str, bool]:
    # Match the node label line, then its body up to the first "};" that closes it.
    start = re.search(rf"^\s*{name}: [A-Za-z0-9_-]+ \{{\n", text, re.M)
    if not start:
        raise SystemExit(f"node label {name!r} not found")
    end = text.find("\n\t};", start.end())
    if end < 0:
        raise SystemExit(f"node {name!r} has no closing brace")
    body = text[start.end():end]
    if "regulator-always-on" in body:
        return text, False
    anchor = re.search(r"^\s*regulator-boot-on;\n", body, re.M)
    if not anchor:
        raise SystemExit(f"node {name!r} has no regulator-boot-on")
    insert_at = start.end() + anchor.end()
    new_text = text[:insert_at] + "\t\tregulator-always-on;\n" + text[insert_at:]
    return new_text, True


def main() -> int:
    path = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "kernel/dts/sm8750-piano.dts")
    text = path.read_text()
    changed = []
    for name in NODES:
        text, did = patch_node(text, name)
        if did:
            changed.append(name)
    path.write_text(text)
    print(f"{path}: modified {changed or 'nothing (already patched)'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
