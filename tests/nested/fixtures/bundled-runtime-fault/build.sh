#!/usr/bin/env bash
# Build the bundled runtime-fault fixture into a NEW output directory
# (refuses an existing one, like retained-close-worker-pending/build.sh).
#
#   WASI_SDK_PATH=/path/to/wasi-sdk \
#     tests/nested/fixtures/bundled-runtime-fault/build.sh OUTPUT_DIR
#
# OUTPUT_DIR receives effect.json, copy.frag and simulation.wasm:
# the staged bundle the harness places at wasm-liquid/ inside its
# disposable compiled-in package prefix, selected as bundled:wasm-liquid.
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../../.." && pwd)
: "${WASI_SDK_PATH:?set WASI_SDK_PATH to the WASI SDK}"
if [[ $# != 1 || -e $1 ]]; then echo "usage: $0 NEW_OUTPUT_DIRECTORY" >&2; exit 2; fi
mkdir -p "$1"
cp "$src"/{effect.json,copy.frag} "$1/"
"$WASI_SDK_PATH/bin/clang" --target=wasm32-wasi -O2 -ffreestanding -nostartfiles \
  -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all -Wl,--fatal-warnings \
  -I "$root/examples/shaders" "$src/simulation.c" -o "$1/simulation.wasm"
