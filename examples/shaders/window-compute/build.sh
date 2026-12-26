#!/usr/bin/env bash
set -euo pipefail

: "${WASI_SDK_PATH:?point WASI_SDK_PATH at a WASI SDK installation}"
package="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
out="${1:-$package/dist}"
mkdir -p "$out"
if [[ -f "$package/../../../sdk/include/hyprimate_window_v1.h" ]]; then
    include_dir="$package/../../../sdk/include"
elif [[ -f "$package/../../../include/hyprimate_window_v1.h" ]]; then
    include_dir="$package/../../../include"
else
    echo "Cannot locate hyprimate_window_v1.h relative to $package" >&2
    exit 1
fi
"$WASI_SDK_PATH/bin/clang" --target=wasm32-wasi -O2 -ffreestanding -nostartfiles \
    -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all \
    -I"$include_dir" "$package/aperture.c" -o "$out/aperture.wasm"
cp "$package/effect.json" "$package/advance.glsl" "$package/reveal.frag" "$out/"
