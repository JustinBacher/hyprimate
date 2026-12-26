# Smoke window package

`window.style = "smoke"` selects `bundled:smoke` for Open, Move, Resize
and Close. There is no native production fallback. This ordinary v2
window-lifecycle package compiles the shared `Smoke.cpp` and `SmokeTransit.cpp`
guest-side and owns its shaders. The R8 noise volume uses the same xorshift32 sequence
as the native reference.

The package declares all seven native solver textures at first-owner extent: velocity `RG16F`, pressure `R16F`, dye `RGBA16F`, age `R16F` (each ping-ponged); divergence `R16F`, predicted dye `RGBA16F`, predicted age `R16F`; and a shared immutable repeating linear-filtered `R8` 32³ volume. It stages Velocity → Divergence → 22 Pressure iterations → Project → Advect MRT → Dye MRT, then Composite. Grid extent is `smoke_grid(smoke_domain(logical_capture_size, trail_length))`: about one cell per 3.75 logical pixels, with 320 to 1024 cells along the longer side. It is latched by the lifecycle's `gpu_update.extent_parameters`; Prime writes the dimensions and skips the solver.

## Build and stage

From the repository root, configure CMake and build the package:

```sh
cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target smoke-package
```

CMake finds or fetches the WASI SDK; pass `-DWASI_SDK_PATH=/path/to/wasi-sdk`
at configure time to select a local SDK. The package is staged in
`build/generated-shaders/smoke/`. `HYPRIMATE_SMOKE_PRESSURE_ITERATIONS`
accepts values from 1 through 22; the default is 22.

The WASI SDK is only a compiler and library toolchain. The staged guest
does not import WASI or receive filesystem, clock, or device access.
The emitted `effect.json`, WASM, shaders, and noise volume are the
distributable package; consuming it requires neither the repository nor
Hyprland headers. Keep those files together when copying the package.

## Selection and tuning

To use a local copy without installing it, point `window.open.effect`,
`window.close.effect`, `window.move.effect`, and `window.resize.effect` to
`build/generated-shaders/smoke/effect.json`. To retain the
guest and private fluid history across overlapping events, use the same
package in those slots. Set `effect_duration` separately, e.g. 1400 ms
for Open and 1600 ms for Close.

Use `effect_parameters` for the declared tunings. `cfg_turbulence`
controls movement; `cfg_transit_turbulence` can be set independently
on Open and Close. Set the transition `direction` to `-1` for the
native defaults (Inside on Open, Bottom preferred on Close), `0` for
Inside, or `1` through `4` for Top, Bottom, Left, Right preferences.
The host resolves edges against the authorized window and screen.
Close uses fixed placement. Open settles the host's own fade channel
only after an authorized Project. Source sampling uses
`hypr_sample_source`, never arbitrary GL or a synthetic capture.

## Qualification

For phase-matched Inside and Bottom Open, Move, Resize, replay, and Bottom
Close, configure with `BUILD_TESTING=ON` and compare against native Smoke on
the same GLES driver:

```sh
cmake -S . -B build-smoke-test -DHYPRIMATE_COMPOSITORS=none -DBUILD_TESTING=ON
cmake --build build-smoke-test --target smoke-package smoke-package-replay
manifest=build-smoke-test/generated-shaders/smoke/effect.json
EGL_PLATFORM=surfaceless build-smoke-test/smoke-package-replay --package "$manifest"
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true MESA_GLES_VERSION_OVERRIDE=3.0 \
  build-smoke-test/smoke-package-replay --package "$manifest" --require-es30
```

The ordinary package uses 22 pressure iterations. To reproduce the optional
12-iteration comparison without replacing the ordinary package, configure a
separate build and pass its manifest to the replay or nested fixture:

```sh
cmake -S . -B build-smoke-pressure12 -DHYPRIMATE_COMPOSITORS=none -DBUILD_TESTING=ON \
  -DHYPRIMATE_SMOKE_PRESSURE_ITERATIONS=12
cmake --build build-smoke-pressure12 --target smoke-package
EGL_PLATFORM=surfaceless build-smoke-test/smoke-package-replay \
  --package build-smoke-pressure12/generated-shaders/smoke/effect.json
```

`BUILD_TESTING` enables guest state capture and caps guest memory at 16 MiB.
`HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER` and `HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP`
are off by default. They require `BUILD_TESTING=ON` and are for private
instrumentation or fault-injection runs, not ordinary replay or distribution.

For the nested witness, configure for Hyprland instead of the compositor-free
build and pass the package manifest explicitly:

```sh
cmake -S . -B build -DHYPRIMATE_COMPOSITORS=hyprland
cmake --build build --target hyprimate smoke-package
python tests/nested/smoke_native_evidence.py /tmp/smoke-package \
  --plugin build/hyprimate.so --package build/generated-shaders/smoke/effect.json
```

Pass `--bottom-open-only` to check entry from the bottom edge and exact
handoff to a flat client. To capture the native reference, omit `--package`
and use the frozen native reference plugin required by the fixture, not the
current `hyprimate.so`. Use separate output directories. The nested captures
match input requests, not animation phases. See the
[cutover record](../../docs/unified-runtime.md#smoke-package-only-cutover-2026-12-12)
for the scope and limits of the evidence.
