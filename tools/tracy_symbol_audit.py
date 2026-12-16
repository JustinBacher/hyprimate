#!/usr/bin/env python3
"""Fail if the disabled Tracy build leaves profiler symbols in hyprimate.so."""

import subprocess
import sys
from pathlib import Path


TRACY_MARKERS = ("tracy::", "___tracy_", "__tracy_", "TracyClient")


def main() -> int:
    if len(sys.argv) not in (2, 3):
        print(f"Usage: {sys.argv[0]} <plugin.so> [nm]")
        return 2

    plugin = Path(sys.argv[1])
    nm = sys.argv[2] if len(sys.argv) == 3 and sys.argv[2] else "nm"
    if not plugin.is_file():
        print(f"FAIL: plugin not found: {plugin}")
        return 1

    result = subprocess.run(
        [nm, "-a", "-C", str(plugin)],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        print(f"FAIL: {nm} could not inspect {plugin}: {result.stderr.strip()}")
        return 1

    found = [
        line.strip()
        for line in result.stdout.splitlines()
        if any(marker in line for marker in TRACY_MARKERS)
    ]
    if found:
        print("FAIL: Tracy symbols found in the disabled plugin:")
        print("\n".join(f"  {symbol}" for symbol in found))
        return 1

    print("PASS: no Tracy symbols in the disabled plugin")
    return 0


if __name__ == "__main__":
    sys.exit(main())
