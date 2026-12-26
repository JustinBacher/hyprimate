#!/usr/bin/env bash
# End-to-end regression proof. Build package-sdk-test-dependencies first.
set -euo pipefail
: "${BUILD_DIR:?absolute WASM-enabled build directory}"
: "${WASI_SDK_PATH:?absolute WASI SDK directory}"
: "${WASMTIME_LIBRARY:?absolute Wasmtime shared library path}"
root="$(cd "$(dirname "$0")/../.." && pwd)"
if ! command -v bwrap >/dev/null; then
    echo 'Skipping standalone SDK proof: bubblewrap is not installed' >&2
    exit 77
fi
runtime_mounts=(--ro-bind /usr /usr --ro-bind-try /bin /bin --ro-bind-try /lib /lib
    --ro-bind-try /lib64 /lib64)
if ! sandbox_error=$(bwrap --unshare-all "${runtime_mounts[@]}" /usr/bin/true 2>&1); then
    echo "Skipping standalone SDK proof: bubblewrap runtime unavailable: $sandbox_error" >&2
    exit 77
fi
if [[ $# -eq 0 ]]; then
    temporary=$(mktemp -d)
    trap 'rm -rf "$temporary"' EXIT
    work="$temporary/evidence"
else
    work="$1"
fi
[[ "$work" = /* && ! -e "$work" ]] || { echo 'evidence directory must be new and absolute' >&2; exit 2; }
mkdir -p "$work"/{src,out}
cmake -DDEST="$work/sdk" -DBUILD_DIR="$BUILD_DIR" -DWASMTIME_LIBRARY="$WASMTIME_LIBRARY" \
    -DVALIDATOR="${VALIDATOR:-$BUILD_DIR/hyprimate-validate}" -DWASMTIME_LICENSE="${WASMTIME_LICENSE:-}" \
    -P "$root/tools/stage-package-sdk.cmake"
for fixture in compute mesh indexed; do
    if [[ -e "$work/sdk/examples/shaders/$fixture" ]]; then
        echo "staged SDK unexpectedly includes test fixture: $fixture" >&2
        exit 1
    fi
done
cp -a "$work/sdk/examples/shaders/"{worker,window-compute,compute-stencil,compute-particles} "$work/src/"
cp -a "$root/sdk/tests/fixtures/worker" "$work/src/worker-fixture"
cp -a "$root/src/shader/tests/fixtures/compute" "$work/src/compute-fixture"
mv "$work/sdk" "$work/relocated-sdk"
cp -a "$work/src/"compute-{stencil,particles} "$work/out/"
# Mixed C/C++ and syntax-failure fixtures derived from the frozen worker fixture:
# simulation.c uses a C-only VLA and calls back into an extern "C" helper
# in helper.cpp, which calls a C function from the C unit.
cp -a "$work/src/worker-fixture" "$work/src/mixed"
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
    if (scratch[0] != 42) return 1;
    for (unsigned i = 0; i < 4; ++i) pose.bounds[i] = job.observation.capture[i];
    result.status = HyprimateWindowWorkerPose;
    if (hyprimate_window_pose_result(&pose) != 0 ||
        hyprimate_window_stage_output(0, positions, sizeof positions) != 0 ||
        hyprimate_worker_result(&result) != 0) return 1;
    return 0;
}
EOF
cat > "$work/src/mixed/helper.cpp" <<'EOF'
#include "hyprimate_screen_layer_v1.hpp"
#include <__verbose_abort>
#include <cstdint>

static_assert(__cplusplus > 202302L);

/* Defined in simulation.c with C linkage. */
extern "C" int32_t mixed_c_add(int32_t a, int32_t b);

extern "C" int32_t mixed_helper_value(void) {
    const auto value = mixed_c_add(40, 1);
    // Exercise the out-of-line libc++ abort path without importing WASI I/O.
    if (value != 41) std::__libcpp_verbose_abort("unexpected value from the C unit");
    return value;
}
EOF
cp -a "$work/src/worker-fixture" "$work/src/broken"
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
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true
unset MESA_GLES_VERSION_OVERRIDE
# No /home or repository mount exists in the private mount namespace.
bwrap --unshare-all "${runtime_mounts[@]}" --proc /proc --dev /dev --tmpfs /tmp \
    --ro-bind "$work/relocated-sdk" /sdk --ro-bind "$WASI_SDK_PATH" /wasi \
    --bind "$work/src" /work/src --bind "$work/out" /work/out --unsetenv LD_LIBRARY_PATH \
    --setenv EGL_PLATFORM hyprimate-invalid-offline-platform \
    --unsetenv DISPLAY --unsetenv WAYLAND_DISPLAY \
    --unsetenv LIBGL_ALWAYS_SOFTWARE --unsetenv MESA_GLES_VERSION_OVERRIDE \
    --unsetenv __EGL_VENDOR_LIBRARY_FILENAMES \
    --setenv WASI_SDK_PATH /wasi --setenv TMPDIR /tmp --chdir /work /bin/sh -ec '
        test ! -e /home
        python3 /sdk/bin/build-package.py /work/src/worker /work/out/worker --source simulation.c
        python3 /sdk/bin/build-package.py /work/src/window-compute /work/out/window-compute --source aperture.c
        python3 /sdk/bin/build-package.py /work/src/worker-fixture /work/out/worker-fixture --source simulation.c
        python3 /sdk/bin/build-package.py /work/src/compute-fixture /work/out/compute-fixture --source simulation.c
        python3 /sdk/bin/build-package.py /work/src/mixed /work/out/mixed --source simulation.c --source helper.cpp
        # Relocated validator loads only Wasmtime from the staged lib directory.
        LD_TRACE_LOADED_OBJECTS=1 /sdk/bin/hyprimate-validate 2>&1 \
            | grep -Eq "=> /sdk/(bin/[.][.]/)?lib/libwasmtime"
        # Prove EGL, GLES, and shared glslang are absent.
        LD_TRACE_LOADED_OBJECTS=1 /sdk/bin/hyprimate-validate 2>&1 \
            | grep -vqE "=> .*/(libEGL|libGLESv2|libglslang)"
        # Offline validation passes with invalid EGL platform and no display.
        /sdk/bin/hyprimate-validate /work/out/worker/effect.json
        /sdk/bin/hyprimate-validate /work/out/window-compute/effect.json native
        /sdk/bin/hyprimate-validate /work/out/window-compute/effect.json slibs
        /sdk/bin/hyprimate-validate /work/out/worker-fixture/effect.json
        /sdk/bin/hyprimate-validate /work/out/mixed/effect.json
        /sdk/bin/hyprimate-validate /work/out/compute-fixture/effect.json native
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
worker_proof="${WORKER_PROOF:-$BUILD_DIR/package-sdk-worker-proof}"
wasm_package_tests="${WASM_PACKAGE_TESTS:-$BUILD_DIR/shader-wasm-package-tests}"
compute_package_tests="${COMPUTE_PACKAGE_TESTS:-$BUILD_DIR/compute-package-example-tests}"
validator="$work/relocated-sdk/bin/hyprimate-validate"
"$worker_proof" "$work/out/worker/effect.json"
"$worker_proof" "$work/out/worker-fixture/effect.json"
"$worker_proof" "$work/out/mixed/effect.json"
cp -a "$work/out/worker-fixture" "$work/bad-worker"
printf 'not wasm' > "$work/bad-worker/simulation.wasm"
if "$validator" "$work/bad-worker/effect.json"; then
    echo 'validator accepted an invalid WASM module' >&2; exit 1
fi
"$wasm_package_tests" "$work/out/compute-fixture" 2>&1 | tee "$work/wasm-native.log"
grep -q 'OpenGL ES 3.2' "$work/wasm-native.log"
grep -q 'Checking WASM pipeline on native' "$work/wasm-native.log"
"$compute_package_tests" "$work/out" 2>&1 | tee "$work/compute-native.log"
grep -q 'PASS compute-stencil native' "$work/compute-native.log"
grep -q 'PASS compute-particles native' "$work/compute-native.log"
export MESA_GLES_VERSION_OVERRIDE=3.0
"$validator" "$work/out/compute-fixture/effect.json" slibs
"$wasm_package_tests" "$work/out/compute-fixture" --require-es30 2>&1 | tee "$work/wasm-es30.log"
grep -q 'OpenGL ES 3.0' "$work/wasm-es30.log"
grep -q 'Checking WASM pipeline on SLIBS' "$work/wasm-es30.log"
"$compute_package_tests" "$work/out" 2>&1 | tee "$work/compute-es30.log"
grep -q 'GLES OpenGL ES 3.0' "$work/compute-es30.log"
grep -q 'PASS compute-stencil slibs' "$work/compute-es30.log"
grep -q 'PASS compute-particles slibs' "$work/compute-es30.log"
echo "PASS: standalone SDK evidence in $work"
