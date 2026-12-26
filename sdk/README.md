# Hyprimate package author SDK

The SDK is a relocatable snapshot of the headers, package guides, examples and the
same package loader/GLES compiler used by Hyprimate. Authors do not need the
Hyprimate checkout, Hyprland headers or private engine C++ headers.

## Build option

Enable the offline validator and SDK staging target at configure time:

```cmake
option(HYPRIMATE_BUILD_PACKAGE_SDK
    "Build the offline hyprimate-validate tool and the hyprimate-package-sdk staging target (fetches pinned glslang)"
    OFF)
```

When `BUILD_TESTING=ON` the default is `ON`; otherwise it defaults to `OFF`.
Enabling it fetches glslang 16.6.0 (pinned by commit and SHA-256), builds it
static-only (no binaries, tests, or SPIRV-Tools optimizer) so the staged
`hyprimate-validate` has no shared `libglslang` in `DT_NEEDED`, and adds the
`hyprimate-package-sdk` custom target.

A maintainer stages the SDK with:

```sh
cmake --build /absolute/build --target hyprimate-package-sdk
```

The destination is `/absolute/build/package-sdk` unless `HYPRIMATE_SDK_DEST` is
set at configure time. To stage manually:

```sh
cmake -DDEST=/absolute/path/to/dest \
      -DBUILD_DIR=/absolute/build \
      -DWASMTIME_LIBRARY=/absolute/path/to/libwasmtime.so \
      [-DVALIDATOR=/absolute/path/to/hyprimate-validate] \
      [-DWASMTIME_LICENSE=/absolute/path/to/WASMTIME_LICENSE] \
      -P /absolute/path/to/hyprimate/tools/stage-package-sdk.cmake
```

Staging copies the already built validator; it does not compile anything. For a
multi-configuration build, pass `-DVALIDATOR=/absolute/path/to/hyprimate-validate`
to the staging script. The staged validator and bundled Wasmtime require a
compatible Linux system ABI. Staging finds the Wasmtime `LICENSE` at the SDK root
for `lib`, `lib64` and multiarch library layouts. For other layouts, set
`HYPRIMATE_SDK_WASMTIME_LICENSE` at configure time or pass an absolute
`-DWASMTIME_LICENSE=…` to the staging script.
Existing destination files not replaced by staging are not removed; use a
fresh destination for a release.

## Build and distribute

Install a compatible local WASI SDK separately; it is not downloaded or
bundled. To compile C++, use a WASI SDK with Clang supporting C++26 (`c++2c`).
The staged SDK ships four author-facing packages under `examples/shaders/`:
`worker` (minimal `window_lifecycle` worker v1 starter), `window-compute`
(*Aperture*, a WASM + portable compute Open reveal), `compute-stencil`, and
`compute-particles`. For example, copy `examples/shaders/window-compute` to a
working directory, then build outside the Hyprimate source tree:

```sh
python3 /absolute/path/to/sdk/bin/build-package.py \
    /absolute/path/to/window-compute \
    /absolute/path/to/output \
    --source aperture.c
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

## Offline validation

`hyprimate-validate effect.json [auto|native|slibs]` loads the manifest with the
production parser, resolves its assets, prepares its WASM module and performs
offline semantic validation using glslang on the production-generated shader
sources. It creates no EGL/GLES context and allocates no GPU resources. The
route argument selects the compute backend: `auto` (runtime default), `native`
(ESSL 310 compute shaders), or `slibs` (portable vertex+fragment pairs). The
validator reports the number of raster programs, SLIBS kernels, native kernels
and transform-feedback proofs that passed glslang parse/link, plus the WASM
module preparation result. This is a preparation check, not an execution,
pixel-correctness, compositor-integration or performance test. It cannot
establish that a guest's runtime behavior is safe. Only run trusted packages:
GPU execution is not sandboxed or deadline-guaranteed.

For driver coverage, run the effect in the intended compositor under GLES 3.2
and true Mesa GLES 3.0 (e.g. `MESA_GLES_VERSION_OVERRIDE=3.0
LIBGL_ALWAYS_SOFTWARE=true`); inspect the reported version.

## Authoring reference

* `include/hyprimate_wasm_v1.h` is the common frame, parameter, upload and
  result ABI.
* `include/hyprimate_window_v1.h` and `include/hyprimate_window_worker_v1.h`
  expose the window worker API (v1 and v3 entry points).
* `include/hyprimate_math_v1.h` provides deterministic math helpers.
* `include/hyprimate_continuation_v1.h` defines the continuation frame ABI.
* `include/hyprimate_screen_layer_v1.hpp` is the C++ screen-layer helper.

## Maintainer proof

Maintainers can reproduce the standalone proof on Linux/Mesa with bubblewrap
and namespace support. Configure with `HYPRIMATE_BUILD_PACKAGE_SDK=ON` and
`BUILD_TESTING=ON`, then run:

```sh
BUILD_DIR=/absolute/build \
WASI_SDK_PATH=/absolute/wasi-sdk \
WASMTIME_LIBRARY=/absolute/build/lib/libwasmtime.so \
sdk/tests/standalone.sh /var/tmp/new-evidence-directory
```

The test relocates the SDK and hides the checkout while compiling and validating
its author-facing examples (`worker`, `window-compute`, `compute-stencil`,
`compute-particles`), internal runtime test fixtures, and a mixed C/C++ no-I/O
guest. It confirms internal test fixtures are excluded from the staged SDK,
checks worker BEGIN/ADVANCE and native and SLIBS output, proves the relocated
validator loads Wasmtime from the staged `lib/` directory and excludes EGL,
GLES, and shared glslang via `LD_TRACE_LOADED_OBJECTS=1`, and validates the
preserved invalid-Wasm case and both native and ES30 Mesa runtime proofs
separately.

Package-backed Hyprimate styles load their runtime packages in the compositor.
Building or staging the author SDK does not install or select those packages.