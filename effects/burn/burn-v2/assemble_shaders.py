#!/usr/bin/env python3
"""Assemble burn stage shaders for the WASM effect package.

Each output stage file is: variant macros + common.glsl + needed libraries +
stage source. Window variants (w_*) and trail variants (t_*) get different
field macros. Vertex stages never see hypr_uv.

Usage: assemble_shaders.py <burn_dir> <out_dir>
"""

import argparse
import pathlib
import struct
import sys

WINDOW_MACROS = """\
#define FIELD_ORIGIN (gas_map.xy)
#define FIELD_CELL (vec2(gas_map.z))
#define FIELD_SPAN (vec2(1152.0, 768.0) * gas_map.z)
#define FIELD_TIME (clock.y)
#define FIELD_STEP (clock.z)
#define FIELD_FADE (map_norm.w)
#define HIDDEN(q) (false)
#define REACH(q) (1.0)
#define CLIP_POS(q) (vec4(((q) / win.xy - hypr_domain.xy) / hypr_domain.zw * 2.0 - 1.0, 0.0, 1.0))
"""

WINDOW_FRAG_ONLY = """\
#define VIEW_POS (hypr_window_uv() * win.xy)
"""

TRAIL_MACROS = """\
#define FIELD_ORIGIN (visual_logical_screen.xy)
#define FIELD_CELL (visual_logical_screen.zw / vec2(textureSize(gas, 0)))
#define FIELD_SPAN (visual_logical_screen.zw)
#define FIELD_TIME (trail_clock.x)
#define FIELD_STEP (trail_clock.y)
#define FIELD_FADE (1.0)
#define HIDDEN(q) (under_window(q, false))
#define REACH(q) (trail_reach(q, 170.0 * max(1.0, fire_size)))
#define CLIP_POS(q) (vec4(((q) - visual_logical_screen.xy) / visual_logical_screen.zw * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0))
"""

# The host reads trail layers bottom row first; private textures stay top row first.
TRAIL_FRAG_ONLY = """\
#define VIEW_POS (visual_logical_screen.xy + vec2(hypr_uv.x, 1.0 - hypr_uv.y) * visual_logical_screen.zw)
"""

# Surface libraries, only for the stages that evaluate a surface.
WINDOW_LIBS = ["open_surface.glsl", "close_surface.glsl", "move_surface.glsl"]
TRAIL_LIBS = ["veil.glsl", "paper.glsl"]
VEIL_LIBS = ["veil.glsl"]

# (output name, stage file, kind, family, libs)
# kind: frag | vert ; the vert half of a pair uses the same output stem.
STAGES = [
    ("w_arrival", "arrival.frag", "frag", "window", []),
    ("w_fuel", "window_fuel.frag", "frag", "window", ["open_surface.glsl", "close_surface.glsl"]),
    ("w_air", "air.frag", "frag", "window", []),
    ("w_root", "root.frag", "frag", "window", []),
    ("w_blur", "blur.frag", "frag", "window", []),
    ("w_sheet", "sheet.frag", "frag", "window", WINDOW_LIBS),
    ("w_flames", "flames.frag", "frag", "window", []),
    ("w_chip", "chip.frag", "frag", "window", []),
    ("w_chip", "chip.vert", "vert", "window", []),
    ("w_piece", "piece.frag", "frag", "window", []),
    ("w_piece", "piece.vert", "vert", "window", []),
    ("w_glow", "glow.frag", "frag", "window", []),
    ("t_deposit", "deposit.frag", "frag", "trail", []),
    ("t_fuel", "trail_fuel.frag", "frag", "trail", TRAIL_LIBS),
    ("t_air", "air.frag", "frag", "trail", []),
    ("t_blur", "blur.frag", "frag", "trail", []),
    ("t_sheet", "trail_sheet.frag", "frag", "trail", TRAIL_LIBS),
    ("t_flames", "flames.frag", "frag", "trail", VEIL_LIBS),
    ("t_piece", "piece.frag", "frag", "trail", VEIL_LIBS),
    ("t_piece", "piece.vert", "vert", "trail", []),
    ("t_glow", "glow.frag", "frag", "trail", VEIL_LIBS),
]


def read_required(path: pathlib.Path) -> str:
    if not path.is_file():
        raise FileNotFoundError(f"missing shader source: {path}")
    return path.read_text(encoding="utf-8")


def used_macros(macros: str, body: str) -> str:
    # A stage with a uniform block may not contain any preprocessor line.
    lines = [line for line in macros.splitlines() if line.split()[1].split("(")[0] in body]
    return "\n".join(lines)


def write_noise_table(out_dir: pathlib.Path) -> pathlib.Path:
    """256x256 rgba16f lattice; must match lattice_hash in common.glsl and BurnMaps.hpp."""
    mask = 0xFFFFFFFF

    def lattice(i: int, j: int) -> float:
        n = ((i & 255) * 0x9E3779B1 + 0xEBD1EA9D * (j & 255)) & mask
        n ^= n >> 16
        n = n * 0x7FEB352D & mask
        n ^= n >> 15
        n = n * 0x846CA68B & mask
        n ^= n >> 16
        return n * (2.0 / 4294967296.0) - 1.0

    data = bytearray()
    for j in range(256):
        for i in range(256):
            data += struct.pack(
                "<4e", lattice(i, j), lattice(i + 1, j), lattice(i, j + 1), lattice(i + 1, j + 1))
    target = out_dir / "noise.rgba16f"
    target.write_bytes(data)
    return target


def assemble(burn_dir: pathlib.Path, out_dir: pathlib.Path) -> list[pathlib.Path]:
    common = read_required(burn_dir / "common.glsl")
    out_dir.mkdir(parents=True, exist_ok=True)
    written: list[pathlib.Path] = []
    for stem, source, kind, family, extra in STAGES:
        macros = WINDOW_MACROS if family == "window" else TRAIL_MACROS
        if kind == "frag":
            macros += WINDOW_FRAG_ONLY if family == "window" else TRAIL_FRAG_ONLY
        parts = [common]
        for lib in extra:
            parts.append(read_required(burn_dir / lib))
        parts.append(read_required(burn_dir / source))
        body = "\n".join(parts)
        target = out_dir / f"{stem}.{kind}"
        target.write_text(used_macros(macros, body) + "\n" + body, encoding="utf-8")
        written.append(target)
    written.append(write_noise_table(out_dir))
    return written


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("burn_dir", type=pathlib.Path)
    parser.add_argument("out_dir", type=pathlib.Path)
    args = parser.parse_args()
    try:
        for path in assemble(args.burn_dir, args.out_dir):
            print(path)
    except FileNotFoundError as err:
        print(err, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
