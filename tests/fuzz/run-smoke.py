#!/usr/bin/env python3
"""Bounded deterministic libFuzzer smoke run for one fuzz target.

Writes benign seeds that reach the target's real boundary, then runs
the binary with a fixed seed and run budget under ASan+UBSan. The exit
code is the fuzzer's and its output is the report.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

WASM = b"\x00asm\x01\x00\x00\x00"
SEEDS = {
    "manifest": {
        "minimal.json": b'{"version":1,"fragment":"simple.frag"}\n',
        "empty.json": b"{}\n",
        "empty": b"",
    },
    "validation": {
        "benign.txt": b"void main() { color = vec4(1.0); }\n",
        "empty": b"",
    },
    "glsl": {
        "benign.frag": (
            b"#version 300 es\n"
            b"layout(location=0) out vec4 color;\n"
            b"// splice \\\n"
            b"void main() { color = vec4(1.0); }\n"
        ),
        "empty": b"",
    },
    "wasm": {
        "header.wasm": WASM,
        "empty-type.wasm": WASM + b"\x01\x00",
        "empty": b"",
    },
}
# Real ceilings: 64 KiB manifest JSON / WASM scan, 16 KiB other inputs.
MAX_LEN = {"manifest": 65536, "validation": 16384, "glsl": 16384, "wasm": 65536}


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--binary", required=True, help="fuzz executable")
    p.add_argument("--kind", required=True, choices=sorted(SEEDS))
    p.add_argument("--runs", type=int, default=256)
    p.add_argument("--seed", type=int, default=20261215)
    p.add_argument("--max-len", type=int, default=None)
    p.add_argument("--timeout-secs", type=int, default=180)
    a = p.parse_args()
    if not (a.runs > 0 and a.timeout_secs > 0):
        p.error("--runs and --timeout-secs must be positive")
    with tempfile.TemporaryDirectory(prefix="hyprimate-fuzz-") as td:
        corpus = Path(td) / "corpus"
        corpus.mkdir()
        for name, data in SEEDS[a.kind].items():
            (corpus / name).write_bytes(data)
        cmd = [
            a.binary,
            str(corpus),
            f"-runs={a.runs}",
            f"-seed={a.seed}",
            f"-max_len={a.max_len or MAX_LEN[a.kind]}",
            "-timeout=10",
            "-rss_limit_mb=2048",
        ]
        print("+", " ".join(cmd), flush=True)
        try:
            return subprocess.run(cmd, timeout=a.timeout_secs).returncode
        except subprocess.TimeoutExpired:
            print("fuzz smoke timed out", file=sys.stderr)
            return 124


if __name__ == "__main__":
    raise SystemExit(main())
