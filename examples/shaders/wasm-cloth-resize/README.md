# Cloth normalized Resize worker candidate

This opt-in Resize-only package shares the Move guest and native `MovementStepper`; native Cloth and the existing Move package remain unchanged as selections. Select `bundled:wasm-cloth-resize` for `window.resize.effect` after staging. Clearing the selector leaves native Cloth in place. A denied selected package falls back to compositor presentation, not automatic native Cloth reacquisition.

The guest emits an extent-independent 57×57 grid, with front and back normal copies and sorted U16 triangle indices. The current capture's aspect ratio determines vertex lighting. The solver retains ordered motion segments when the two-step job allowance is exhausted, rejecting excessive integration debt rather than discarding a reversal. The 128 million fuel value in the manifest is a configured ceiling, **not a measurement**.

To build, set `WASI_SDK_PATH` and run `bash build.sh /tmp/hyprimate-shader-stage/wasm-cloth-resize`, then configure `HYPRIMATE_STAGED_SHADER_DIR=/tmp/hyprimate-shader-stage`. This route is limited to isolated, unblurred scale-1 mapped sources and starts only on translated resize motion. Fractional scale-1 source boxes are supported. The native solver retains the ordered target path and completes with its exact-flat handoff. This qualification does not establish a frame-time guarantee.
