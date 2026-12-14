#!/usr/bin/env python3
"""Compile an author's freestanding WASM module and copy its package assets."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="package source directory containing effect.json")
    parser.add_argument("output", type=Path, help="new or existing distribution directory")
    parser.add_argument("--source", dest="sources", action="append", required=True,
                        help="C or C++ translation unit, relative to the source directory (repeatable)")
    args = parser.parse_args()
    src = args.source.resolve(strict=True)
    dest = args.output.resolve()
    if not src.is_dir() or src == dest or src in dest.parents or dest in src.parents:
        parser.error("source and output must be separate, non-nested directories")
    sdk = Path(__file__).resolve().parent.parent
    if dest.exists() and (not dest.is_dir() or any(dest.iterdir())):
        parser.error("output directory must be empty or not exist")
    wasi = os.environ.get("WASI_SDK_PATH")
    if not wasi:
        parser.error("WASI_SDK_PATH must point to a local WASI SDK")
    manifest = json.loads((src / "effect.json").read_text())
    wasm = Path(manifest["wasm"]["path"])
    if wasm.is_absolute() or not wasm.parts or ".." in wasm.parts:
        parser.error("wasm.path must be a relative path inside the package")
    units = []
    for name in args.sources:
        unit = (src / name).resolve(strict=True)
        if src not in unit.parents or not unit.is_file():
            parser.error(f"translation unit outside source directory: {name}")
        units.append(unit)
    # Refuse symlinks: a distributed package must not depend on local files.
    for entry in src.rglob("*"):
        if entry.is_symlink():
            parser.error(f"source contains a symlink: {entry}")
    cxx_suffixes = (".cpp", ".cc", ".cxx")
    cxx = any(unit.suffix in cxx_suffixes for unit in units)
    if cxx:
        units.append(sdk / "runtime" / "wasm-cxx-no-io.cpp")
    wasi = Path(wasi)
    wasi_bin = wasi / "bin"
    # Stage beside the destination so publishing is a rename on the same
    # filesystem. Compilation objects live in the staging work directory,
    # outside the tree that gets published, and the destination is touched
    # only after every translation unit compiled and linked successfully:
    # a failed build leaves an absent destination absent and an empty one
    # empty, so the same path can be retried immediately.
    dest.parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f".{dest.name}.", dir=dest.parent))
    try:
        staging = work / "package"
        objects = work / "objects"
        staging.mkdir()
        objects.mkdir()
        shutil.copytree(src, staging, dirs_exist_ok=True)
        common = ["--target=wasm32-wasi", f"--sysroot={wasi / 'share' / 'wasi-sysroot'}",
                  "-O2", "-ffreestanding"]
        # c++2c selects C++26 on older WASI SDK Clang releases too.
        cxx_flags = ["-std=c++2c", "-fno-exceptions", "-fno-rtti",
                     "-fno-threadsafe-statics", "-fno-use-cxa-atexit"] if cxx else []
        c_flags = [*common, "-I", str(sdk / "include")]
        cpp_flags = [*c_flags, *cxx_flags, "-D_LIBCPP_VERBOSE_ABORT(...)=(__builtin_trap())"]
        compiled = []
        for index, unit in enumerate(units):
            # Compile each translation unit with its own language driver.
            is_cpp = unit.suffix in cxx_suffixes
            driver = wasi_bin / ("clang++" if is_cpp else "clang")
            flags = cpp_flags if is_cpp else c_flags
            obj = objects / f"unit{index}.o"
            subprocess.run([str(driver), *flags, "-c", str(unit), "-o", str(obj)], check=True)
            compiled.append(obj)
        target = staging / wasm
        target.parent.mkdir(parents=True, exist_ok=True)
        linker = wasi_bin / ("clang++" if cxx else "clang")
        linked = objects / "module.wasm"
        link_flags = [*common, "-nostartfiles", "-Wl,--no-entry", "-Wl,--export-memory",
                      "-Wl,--gc-sections", "-Wl,--strip-all", "-Wl,--fatal-warnings", *cxx_flags]
        subprocess.run([str(linker), *link_flags, *(str(obj) for obj in compiled),
                        "-o", str(linked)], check=True)
        shutil.move(str(linked), str(target))
        # Single rename: succeeds over an absent or truly empty dest,
        # atomically fails (leaving both sides untouched) over a dest
        # that became nonempty after preflight, instead of exposing a
        # partial tree or overwriting files arriving after preflight.
        staging.rename(dest)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"Built {dest / wasm}; validate {dest / 'effect.json'} with bin/hyprimate-validate")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"build-package: {exc}", file=sys.stderr)
        sys.exit(1)
