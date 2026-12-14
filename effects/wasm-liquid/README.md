# Liquid window lifecycle package

This bundled v2 shader package is the only Liquid renderer. It uses the window lifecycle v1 guest ABI and the shared `LiquidLifecycle` solver (movement field, opening/closing edge transition, close compensation, and fixed-span pose projection) with a 32×32 immutable indexed surface lattice and a 96-column dynamic meniscus. The guest owns fixed-capacity storage: 1,089 `xyuv` surface vertices (17,424 bytes), 6,144 immutable u32 indices, and at most 576 meniscus vertices (9,216 bytes). No geometry is allocated per observation.

`effect.json` selects Open, Move, Resize, and Close. A fresh motion requires translation: a resize that moves the origin can acquire the effect, but a same-anchor resize cannot start a new Liquid effect. Typed parameters carry the configured screen/work-area bounds, fallback edges, and Close side. `natural_timing` uses the solver's natural timing; false uses the selected positive duration. Ordinary manifest selection can override typed values.

## Build and stage

From the repository root, configure and build the package. To use an installed WASI SDK Clang 19 toolchain, set `WASI_SDK_PATH` to its installation root. For example:

```sh
WASI_SDK_PATH=/opt/wasi-sdk cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target wasm-liquid-package
```

The target compiles the guest and shared solver, links a freestanding module with no start function, and generates the little-endian topology. It stages the manifest, WASM, indices, vertex shader, and two fragment shaders in `build/generated-shaders/wasm-liquid`. The runtime admitted this module without granting WASI or host math imports; the solver math is linked into the module. The authoring sources are not runtime native plugins.

Normal Hyprimate builds install this package and select it for `window.style = "liquid"`. To test a locally built copy, set the event's `effect` to the generated `effect.json` path. For a separate install-time override, see [staging first-party packages](../../docs/shaders.md#installed-first-party-packages). Use positive `effect_duration` and set `effect_parameters = "{\"natural_timing\":false}"` to retime Open rather than using the solver's natural timing.

## Integration limitations

Close can recenter the presentation of an authorized isolated crop without changing its source-local UVs. It does not reproduce legacy sampling of the monitor image at the new position. When recentering is unavailable, the same package can run a fixed Close, with transparent padding for any clipped source. A denied source, unavailable package, or fault leaves ordinary compositor presentation, never a built-in Liquid effect. Protected sources remain denied. See the [stock cutover record](../../../docs/unified-runtime.md#liquid-package-only-cutover-2026-12-11).

Mapped blur uses the deformed package matte; Close selects the guarded
`native_unwarped` policy so Hyprland's original pre-blur rectangle is drawn
before the closing mesh, as with native Liquid.

## Manual package replay

With `BUILD_TESTING=ON`, build the manual EGL replay executable:

```sh
cmake --build build --target shader-liquid-package-replay
EGL_PLATFORM=surfaceless "$PWD/build/shader-liquid-package-replay" "$PWD/build/generated-shaders/wasm-liquid/effect.json"
```

Pass the staged ordinary `effect.json` path as the sole positional argument. To require an actual GLES 3.0 context:

```sh
EGL_PLATFORM=surfaceless MESA_GLES_VERSION_OVERRIDE=3.0 LIBGL_ALWAYS_SOFTWARE=true \
  "$PWD/build/shader-liquid-package-replay" "$PWD/build/generated-shaders/wasm-liquid/effect.json" --require-es30
```

The replay compares native and guest geometry, terminal ticks, asymmetric-source RGBA, and warped native blur-shape coverage for natural Open, retimed Open, an interrupted Open followed by Close, and translated Move and Resize. It also checks that same-anchor Resize without an active lifecycle declines. The independent mask oracle temporarily selects `posed` Close; the production manifest still uses `native_unwarped`. The synthetic Close backing does not establish authorization for a real fadeout. Repeated committed renders and matte replays must not re-upload state or replay guest host calls. This target does not compile the WASI guest; build the package separately as shown above.
