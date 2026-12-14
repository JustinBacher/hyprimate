# Hyprimate package author SDK

The SDK is a relocatable snapshot of the headers, package guides, examples and the
same package loader/GLES compiler used by Hyprimate. Authors do not need the
Hyprimate checkout, Hyprland headers or private engine C++ headers. A maintainer
stages it with `cmake --build /absolute/build --target hyprimate-package-sdk`.
The destination is `/absolute/build/package-sdk` unless `HYPRIMATE_SDK_DEST` is
set at configure time. To stage manually:

```sh
cmake --build /absolute/build --target hyprimate-validate
cmake -DDEST=/var/tmp/hyprimate-sdk -DBUILD_DIR=/absolute/build \
  -DWASMTIME_LIBRARY=/absolute/wasmtime/lib/libwasmtime.so \
  -P tools/stage-package-sdk.cmake
```

Staging copies the already built validator; it does not compile anything. For a
multi-configuration build, pass `-DVALIDATOR=/absolute/path/to/hyprimate-validate`
to the staging script. The validator and bundled Wasmtime require a compatible
Linux system ABI and EGL, GLES, C++ and any dynamically linked PNG runtime
libraries. Staging finds the Wasmtime `LICENSE` at the SDK root for `lib`,
`lib64` and multiarch library layouts. For other layouts, set
`HYPRIMATE_SDK_WASMTIME_LICENSE` at configure time or pass an absolute
`-DWASMTIME_LICENSE=…` to the staging script.
Existing destination files not replaced by staging are not removed; use a
fresh destination for a release.

## Build and distribute

Install a compatible local WASI SDK separately; it is not downloaded or
bundled. To compile C++, use a WASI SDK with Clang supporting C++26 (`c++2c`).
For example, copy `examples/shaders/wasm-compute` to a working
directory, then build outside the Hyprimate source tree:

```sh
export WASI_SDK_PATH=/path/to/wasi-sdk
python3 /path/to/hyprimate-sdk/bin/build-package.py /path/to/wasm-compute \
  /path/to/dist --source simulation.c
EGL_PLATFORM=surfaceless /path/to/hyprimate-sdk/bin/hyprimate-validate /path/to/dist/effect.json
```

`--source` may be repeated. The output directory must be empty or absent and
must not contain the source or vice versa. The command copies the package tree,
refuses source symlinks, and compiles the selected C/C++ units to the
manifest's `wasm.path`. It does not infer source files.
The compiler uses a freestanding module with no WASI host imports: the host
has no WASI, filesystem, network, native library or thread support. The builder
includes a small no-I/O C++ runtime that turns fatal libc++ errors into WASM
traps; it does not supply I/O or other unsupported standard-library services.
The validator detects incompatible imports and signatures when preparing the
module. Send the complete output directory (manifest and all referenced files)
to users; no SDK is needed at runtime.

`hyprimate-validate effect.json [auto|native|slibs]` loads the manifest with the
production parser, resolves its assets, prepares its WASM and compiles and
allocates GLES programs and resources in a 32x32 offscreen context. It reports
its actual GL version and renderer; `native` and `slibs` force a compute
backend. This is a preparation check, not an execution, pixel-correctness,
compositor-integration or performance test. It cannot establish that a guest's
runtime behavior is safe. For driver coverage rerun under GLES 3.2 and true
Mesa GLES 3.0, e.g. set `MESA_GLES_VERSION_OVERRIDE=3.0` and
`LIBGL_ALWAYS_SOFTWARE=true`; inspect the reported version. Run the effect in
the intended compositor too. Only run trusted packages: GPU execution is not
sandboxed or deadline-guaranteed.

## Authoring reference

* `include/hyprimate_wasm_v1.h` is the common frame, parameter, upload and
  entry-point ABI. `hyprimate_window_v1.h` defines the lifecycle records and
  `hyprimate_window_worker_v1.h` defines the worker job/result. Worker v3
  extends v1 using `hyprimate_window_worker_v3.h`; math imports are in
  `hyprimate_math_v1.h`. `hyprimate_continuation_v1.h` defines the continuation
  wire ABI and `hyprimate_screen_layer_v1.hpp` provides freestanding C++ helpers.
  Use these public SDK headers rather than private engine interfaces.
* `docs/shaders.md`, `docs/wasm-effects.md`, `docs/compute.md` and
  `docs/screen-layers.md` cover the manifest, GLSL interface, lifecycle and
  worker APIs, portable kernels and screen layers. Some links in those guides
  point to sources or examples not included in the SDK.
* GLSL is ES 3.00 source without `#version`; the host injects common uniforms,
  functions and optional manifest `helpers` files. Ship helper files referenced
  by your manifest alongside the shaders. Portable compute uses manifest
  `fields`, `kernel` passes and injected `hc_read_*` helpers. The SLIBS raster
  implementation and native compute wrapper are runtime internals, not author
  headers; the same kernel source runs on both. Kernel source forbids GLSL
  preprocessor directives, including includes.
* `examples/shaders/wasm-compute` combines ordinary WASM, portable compute and GLSL;
  `examples/shaders/worker` is a minimal v1 Move worker with a GLSL helper.
  Worker v1 does not admit GPU
  update fields; use separate packages or a supported non-worker lifecycle
  profile where GPU updates are needed. `compute-stencil` and
  `compute-particles` are ready-to-use GLSL-only portable compute packages.

Maintainers can reproduce the standalone proof on Linux/Mesa with bubblewrap
and namespace support. Configure with `BUILD_TESTING=ON`, then run:

```sh
cmake --build /absolute/build --target package-sdk-test-dependencies
ctest --test-dir /absolute/build -R '^package-sdk-standalone$' --output-on-failure
```

The test relocates the SDK and hides the checkout while compiling and validating
its examples and a mixed C/C++ no-I/O guest. It checks worker BEGIN/ADVANCE and
native and SLIBS output. To keep evidence, run
`sdk/tests/standalone.sh /var/tmp/new-evidence-directory` from the repository,
with `BUILD_DIR`, `WASI_SDK_PATH` and `WASMTIME_LIBRARY` set to absolute paths.

Package-backed Hyprimate styles load their runtime packages in the compositor.
Building or staging the author SDK does not install or select those packages.
