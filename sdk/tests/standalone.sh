#!/usr/bin/env bash
# End-to-end regression proof. Supply a WASM-enabled build with
# shader-wasm-package-tests and compute-package-example-tests already built.
set -euo pipefail
: "${BUILD_DIR:?absolute WASM-enabled build directory}"
: "${WASI_SDK_PATH:?absolute WASI SDK directory}"
: "${WASMTIME_LIBRARY:?absolute Wasmtime shared library path}"
root="$(cd "$(dirname "$0")/../.." && pwd)"
work="${1:?pass a new absolute evidence directory under /var/tmp}"
[[ "$work" = /* && ! -e "$work" ]] || { echo 'evidence directory must be new and absolute' >&2; exit 2; }
mkdir -p "$work"/{src,out,tmp}
export TMPDIR="$work/tmp"
cmake -DDEST="$work/sdk" -DBUILD_DIR="$BUILD_DIR" -DWASMTIME_LIBRARY="$WASMTIME_LIBRARY" \
    -P "$root/tools/stage-package-sdk.cmake"
cp -a "$work/sdk/examples/shaders/"{worker,wasm-compute,compute-stencil,compute-particles} "$work/src/"
cp -a "$work/src/"compute-{stencil,particles} "$work/out/"
# Mixed C/C++ and syntax-failure fixtures derived from the worker sample:
# simulation.c uses a C-only VLA and calls back into an extern "C" helper
# in helper.cpp, which calls a C function from the C unit.
cp -a "$work/src/worker" "$work/src/mixed"
rm "$work/src/mixed/simulation.c"
cat > "$work/src/mixed/simulation.c" <<'EOF'
#include "hyprimate_window_worker_v1.h"
#include "hyprimate_window_worker_v3.h"

int32_t mixed_c_add(int32_t a, int32_t b) { return a + b; }
/* Defined extern "C" in helper.cpp. */
int32_t mixed_helper_value(void);

static const float positions[6] = {-1, -1, 3, -1, -1, 3};

HYPRIMATE_ENTRY("simulate") int32_t simulate(void) {
    HyprimateWindowWorkerJobV1 job = {0};
    HyprimateWindowPoseResultV1 pose = {0};
    HyprimateWindowWorkerResultV1 result = {0};
    if (hyprimate_worker_job(&job) != 0) return 1;
    /* A variable-length array is a C-only construct: this translation
       unit must be compiled by the C driver even when linked with C++. */
    volatile float scratch[(uint32_t)job.op + 1];
    scratch[0] = (float)mixed_c_add(mixed_helper_value(), 1);
    (void)scratch;
    for (unsigned i = 0; i < 4; ++i) pose.bounds[i] = job.observation.capture[i];
    result.status = HYPRIMATE_WINDOW_WORKER_POSE;
    if (hyprimate_window_pose_result(&pose) != 0 ||
        hyprimate_window_stage_output(0, positions, sizeof positions) != 0 ||
        hyprimate_worker_result(&result) != 0) return 1;
    return 0;
}
EOF
cat > "$work/src/mixed/helper.cpp" <<'EOF'
#include <cstdint>

/* Defined in simulation.c with C linkage. */
extern "C" int32_t mixed_c_add(int32_t a, int32_t b);

extern "C" int32_t mixed_helper_value(void) { return mixed_c_add(40, 1); }
EOF
cp -a "$work/src/worker" "$work/src/broken"
cat > "$work/src/broken/simulation.c" <<'EOF'
this is not valid C at all
EOF
cat > "$work/src/broken/simulation.c.good" <<'EOF'
#include "hyprimate_window_worker_v1.h"

HYPRIMATE_ENTRY("simulate") int32_t simulate(void) { return 0; }
EOF
mkdir "$work/out/broken-empty"
mkdir -p "$work/out/nonempty"
echo 'keep me' > "$work/out/nonempty/sentinel.txt"
# No /home or repository mount exists in the private mount namespace.
bwrap --unshare-all --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib /lib \
    --symlink usr/lib /lib64 --proc /proc --dev /dev --tmpfs /tmp \
    --ro-bind "$work/sdk" /sdk --ro-bind "$WASI_SDK_PATH" /wasi --bind "$work" /work \
    --setenv WASI_SDK_PATH /wasi --setenv TMPDIR /tmp --chdir /work /bin/sh -ec '
        test ! -e /home
        python3 /sdk/bin/build-package.py /work/src/worker /work/out/worker --source simulation.c
        python3 /sdk/bin/build-package.py /work/src/wasm-compute /work/out/wasm-compute --source simulation.c
        python3 /sdk/bin/build-package.py /work/src/mixed /work/out/mixed --source simulation.c --source helper.cpp
        test -s /work/out/mixed/simulation.wasm
        if python3 /sdk/bin/build-package.py /work/src/broken /work/out/broken --source simulation.c; then
            echo "syntax-error build unexpectedly succeeded" >&2; exit 1
        fi
        test ! -e /work/out/broken
        if python3 /sdk/bin/build-package.py /work/src/broken /work/out/broken-empty --source simulation.c; then
            echo "syntax-error build into an empty directory unexpectedly succeeded" >&2; exit 1
        fi
        test -d /work/out/broken-empty
        test -z "$(ls -A /work/out/broken-empty)"
        if python3 /sdk/bin/build-package.py /work/src/mixed /work/out/nonempty --source simulation.c --source helper.cpp; then
            echo "build into a nonempty directory unexpectedly succeeded" >&2; exit 1
        fi
        grep -qx "keep me" /work/out/nonempty/sentinel.txt
        cp /work/src/broken/simulation.c.good /work/src/broken/simulation.c
        python3 /sdk/bin/build-package.py /work/src/broken /work/out/broken --source simulation.c
        test -s /work/out/broken/simulation.wasm
        python3 /sdk/bin/build-package.py /work/src/broken /work/out/broken-empty --source simulation.c
        test -s /work/out/broken-empty/simulation.wasm
    '
# Compile the repository-side behavioral witness against the production runtime.
"${CXX:-clang++}" -std=c++23 -O2 -I"$root/src" "$root/sdk/tests/worker-proof.cpp" \
    -Wl,--start-group "$BUILD_DIR/libshader-package.a" "$BUILD_DIR/libshader-wasm.a" \
    "$BUILD_DIR/libcompute-source.a" -Wl,--end-group -L"$work/sdk/lib" \
    -Wl,-rpath,"$work/sdk/lib" -lwasmtime -lpng -ldl -pthread -o "$work/worker-proof"
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true
export __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json
"$work/worker-proof" "$work/out/worker/effect.json"
"$work/sdk/bin/hyprimate-validate" "$work/out/worker/effect.json"
"$work/sdk/bin/hyprimate-validate" "$work/out/wasm-compute/effect.json" native
"$work/sdk/bin/hyprimate-validate" "$work/out/mixed/effect.json"
cp -a "$work/out/worker" "$work/bad-worker"
printf 'not wasm' > "$work/bad-worker/simulation.wasm"
if "$work/sdk/bin/hyprimate-validate" "$work/bad-worker/effect.json"; then
    echo 'validator accepted an invalid WASM module' >&2; exit 1
fi
"$BUILD_DIR/shader-wasm-package-tests" "$work/out/wasm-compute" 2>&1 | tee "$work/wasm-native.log"
grep -q 'OpenGL ES 3.2' "$work/wasm-native.log"
grep -q 'Checking WASM pipeline on native' "$work/wasm-native.log"
"$BUILD_DIR/compute-package-example-tests" "$work/out" 2>&1 | tee "$work/compute-native.log"
grep -q 'PASS compute-stencil native' "$work/compute-native.log"
grep -q 'PASS compute-particles native' "$work/compute-native.log"
export MESA_GLES_VERSION_OVERRIDE=3.0
"$work/sdk/bin/hyprimate-validate" "$work/out/wasm-compute/effect.json" slibs
"$BUILD_DIR/shader-wasm-package-tests" "$work/out/wasm-compute" --require-es30 2>&1 | tee "$work/wasm-es30.log"
grep -q 'OpenGL ES 3.0' "$work/wasm-es30.log"
grep -q 'Checking WASM pipeline on SLIBS' "$work/wasm-es30.log"
"$BUILD_DIR/compute-package-example-tests" "$work/out" 2>&1 | tee "$work/compute-es30.log"
grep -q 'GLES OpenGL ES 3.0' "$work/compute-es30.log"
grep -q 'PASS compute-stencil slibs' "$work/compute-es30.log"
grep -q 'PASS compute-particles slibs' "$work/compute-es30.log"
echo "PASS: standalone SDK evidence in $work"
