#!/usr/bin/env bash
# Build only the private conditional test guest; never modify an installed package.
set -euo pipefail
: "${WASI_SDK_PATH:?WASI_SDK_PATH must point to the WASI SDK root}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${1:?usage: bash tests/nested/build_cloth_fault_guest.sh OUTPUT_DIRECTORY}"
mkdir -p "$OUT"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
python3 "$ROOT/tools/generate_parameter_indices.py" "$ROOT/effects/wasm-cloth-transition/effect.json" \
    --output "$WORK/parameter_indices.hpp"
CXX="$WASI_SDK_PATH/bin/clang++"
COMMON=(--target=wasm32-wasi --sysroot="$WASI_SDK_PATH/share/wasi-sysroot" -std=c++23 -O2 -DNDEBUG
  -msimd128 -D__SSE2__=1 -ffp-contract=off -fno-math-errno -fno-exceptions -fno-rtti
  -fno-threadsafe-statics -fno-use-cxa-atexit -ffreestanding -D'_LIBCPP_VERBOSE_ABORT(...)=(__builtin_trap())'
  -ffunction-sections -fdata-sections -I"$ROOT/src" -I"$ROOT/sdk/include" -I"$WORK" -I"$ROOT/effects/wasm-cloth")
SOURCES=("$ROOT/tests/nested/cloth_fault_guest.cpp" "$ROOT/sdk/runtime/wasm-cxx-no-io.cpp"
  "$ROOT/src/window/cloth/ClothTransitionStep.cpp" "$ROOT/src/window/cloth/ClothSolver.cpp"
  "$ROOT/src/window/shared/SheetFrame.cpp")
OBJECTS=()
for i in "${!SOURCES[@]}"; do
  object="$WORK/$i.o"
  "$CXX" "${COMMON[@]}" -c "${SOURCES[$i]}" -o "$object"
  OBJECTS+=("$object")
done
"$CXX" "${COMMON[@]}" -nostartfiles "${OBJECTS[@]}" -Wl,--no-entry -Wl,--export-memory \
  -Wl,--strip-all -Wl,--gc-sections -Wl,--fatal-warnings -Wl,-z,stack-size=8388608 \
  -Wl,--initial-memory=33554432 -o "$OUT/simulation.wasm"
cp "$ROOT/effects/wasm-cloth-transition/effect.json" \
  "$ROOT/effects/wasm-cloth-resize/cloth.vert" \
  "$ROOT/effects/wasm-cloth-resize/cloth.frag" "$OUT/"
