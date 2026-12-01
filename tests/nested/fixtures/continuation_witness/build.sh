#!/usr/bin/env bash
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../../.." && pwd)
: "${WASI_SDK_PATH:?set WASI_SDK_PATH to the WASI SDK}"
body=0
if [[ ${1:-} == --body ]]; then body=1; shift; fi
if [[ $# != 1 || -e $1 ]]; then echo "usage: $0 [--body] NEW_OUTPUT_DIRECTORY" >&2; exit 2; fi
mkdir -p "$1"
if (( body )); then
  cp "$src/effect.body.json" "$1/effect.json"
  cp "$src"/{foreground.frag,marker.vert,marker.frag} "$1/"
  "$WASI_SDK_PATH/bin/clang" --target=wasm32-wasi -O2 -ffreestanding -nostartfiles \
    -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all -Wl,--fatal-warnings \
    -DBODY_WITNESS=1 -I "$root/examples/shaders" "$src/witness.c" -o "$1/witness.wasm"
else
  cp "$src"/{effect.json,foreground.frag,marker.vert,marker.frag} "$1/"
  "$WASI_SDK_PATH/bin/clang" --target=wasm32-wasi -O2 -ffreestanding -nostartfiles \
    -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all -Wl,--fatal-warnings \
    -I "$root/examples/shaders" "$src/witness.c" -o "$1/witness.wasm"
fi
