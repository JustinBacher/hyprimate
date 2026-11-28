#!/usr/bin/env bash
set -euo pipefail

if [[ -z "${WASI_SDK_PATH:-}" ]]; then
    echo "WASI_SDK_PATH must point to a WASI SDK installation" >&2
    exit 2
fi
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
PACKAGE="$ROOT/examples/shaders/wasm-swarm"
OUT="${1:-$PACKAGE/dist}"
SPRITE="${2:-$ROOT/src/window/swarm/sprites/spider.png}"
mkdir -p "$OUT"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
ASSETS="$WORK/assets"
mkdir -p "$ASSETS"
bash "$PACKAGE/build-atlas.sh" "$SPRITE" "$ASSETS" "${@:3:1}"
CXX="$WASI_SDK_PATH/bin/clang++"
COMMON=(--target=wasm32-wasi --sysroot="$WASI_SDK_PATH/share/wasi-sysroot" -std=c++23 -O2 -DNDEBUG
    -fno-exceptions -fno-rtti -fno-threadsafe-statics -ffreestanding
    -D'_LIBCPP_VERBOSE_ABORT(...)=(__builtin_trap())'
    -I"$ROOT/src" -I"$ROOT/examples/shaders" -I"$ASSETS")
case "${HYPRIMATE_SWARM_SCALED_DIAGNOSTIC:-0}" in
    0) ;;
    1) COMMON+=(-DHYPRIMATE_SWARM_SCALED_DIAGNOSTIC=1)
       echo "warning: building unqualified scaled Swarm diagnostic; do not deploy" >&2 ;;
    *) echo "HYPRIMATE_SWARM_SCALED_DIAGNOSTIC must be 0 or 1" >&2; exit 2 ;;
esac
SOURCES=(
    "$PACKAGE/simulation.cpp"
    "$ROOT/examples/shaders/wasm-cxx-no-io.cpp"
    "$ROOT/src/window/swarm/Swarm.cpp"
    "$ROOT/src/window/swarm/SwarmStep.cpp"
    "$ROOT/src/window/swarm/SwarmSpriteProjection.cpp"
)
OBJECTS=()
for i in "${!SOURCES[@]}"; do
    object="$WORK/$i.o"
    "$CXX" "${COMMON[@]}" -c "${SOURCES[$i]}" -o "$object"
    OBJECTS+=("$object")
done
"$CXX" "${COMMON[@]}" -nostartfiles "${OBJECTS[@]}" \
    -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all \
    -o "$OUT/simulation.wasm"
cp "$ASSETS/atlas.png" "$OUT/atlas.png"
cp "$PACKAGE/effect.json" "$OUT/effect.json"
cp "$PACKAGE"/*.frag "$PACKAGE"/*.vert "$OUT/"
