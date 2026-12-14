#!/usr/bin/env bash
# Build package-sdk-math-batch-proof (which also builds hyprimate-validate) first.
set -euo pipefail
: "${BUILD_DIR:?absolute WASM-enabled build directory}"
: "${WASI_SDK_PATH:?absolute external WASI SDK directory}"
: "${WASMTIME_LIBRARY:?absolute Wasmtime shared library path}"
root="$(cd "$(dirname "$0")/../.." && pwd)"
work="${1:?pass a new absolute evidence directory}"
[[ "$work" = /* && ! -e "$work" ]] || { echo 'evidence directory must be new and absolute' >&2; exit 2; }
mkdir -p "$work/src" "$work/out"
cmake -DDEST="$work/sdk" -DBUILD_DIR="$BUILD_DIR" -DWASMTIME_LIBRARY="$WASMTIME_LIBRARY" \
    -DVALIDATOR="${VALIDATOR:-$BUILD_DIR/hyprimate-validate}" -DWASMTIME_LICENSE="${WASMTIME_LICENSE:-}" \
    -P "$root/tools/stage-package-sdk.cmake"
cp "$root/sdk/tests/math-batch.c" "$work/src/math-batch.c"
# Checkout, home directory, and native engine headers are absent from the guest compiler namespace.
bwrap --unshare-all --ro-bind /usr /usr --ro-bind-try /bin /bin --ro-bind-try /lib /lib \
    --ro-bind-try /lib64 /lib64 --proc /proc --dev /dev --tmpfs /tmp \
    --ro-bind "$work/sdk" /sdk --ro-bind "$WASI_SDK_PATH" /wasi \
    --ro-bind "$work/src" /work/src --bind "$work/out" /work/out \
    --setenv CHECKOUT "$root" --setenv TMPDIR /tmp --chdir /work /bin/sh -ec '
        test ! -e /home
        test ! -e "$CHECKOUT"
        /wasi/bin/clang --sysroot=/wasi/share/wasi-sysroot -O2 -msimd128 -nostartfiles \
            -I/sdk/include /work/src/math-batch.c -Wl,--no-entry -Wl,--export-memory \
            -Wl,--allow-undefined -o /work/out/math-batch.wasm
    '
"${MATH_BATCH_PROOF:-$BUILD_DIR/package-sdk-math-batch-proof}" "$work/out/math-batch.wasm"
