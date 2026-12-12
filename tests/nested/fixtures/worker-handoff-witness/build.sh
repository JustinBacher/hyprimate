#!/usr/bin/env bash
# Build the independent checkpointed-v3 worker handoff witness package into
# a NEW output directory (refuses an existing one).
#
#   WASI_SDK_PATH=/home/justin/tools/wasm-deps/wasi-sdk-22.0 \
#     tests/nested/fixtures/worker-handoff-witness/build.sh OUTPUT_DIR
#
# Then run the live witness (private nested compositor; desktop untouched):
#   python3 tests/nested/worker_handoff_witness.py OUTPUT \
#     --plugin build/hyprimate.so --package-dir OUTPUT_DIR
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../../.." && pwd)
: "${WASI_SDK_PATH:?set WASI_SDK_PATH to the WASI SDK}"
if [[ $# != 1 || -e $1 ]]; then echo "usage: $0 NEW_OUTPUT_DIRECTORY" >&2; exit 2; fi
mkdir -p "$1"
cp "$src"/{effect.open-close.json,effect.move.json,effect.resize.json,effect.close.json,triangle.vert,triangle.frag} "$1/"
"$WASI_SDK_PATH/bin/clang" --target=wasm32-wasi -O2 -ffreestanding -nostartfiles \
  -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all -Wl,--fatal-warnings \
  -I "$root/sdk/include" "$src/simulation.c" -o "$1/simulation.wasm"
