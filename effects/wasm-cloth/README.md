# Cloth translated Move worker

This package supplies Cloth's default Move effect. It runs the shared
`MovementStepper`, including the 57×57 grid, the 1/120 s solver cadence,
seeded flutter, delayed snapshots, and a return to flat.

Worker v3 publishes the last drawn Cloth pose, real-time velocity, alpha and
springiness in a bounded 78,008-byte Cloth checkpoint. Rendering uses the same
binary32 pose as the checkpoint and an indexed, two-sided normalized sheet
with current-capture lighting. This compact representation leaves room for the
checkpoint in the unchanged 256 KiB worker packet. The bundled
[Open/Close package](../wasm-cloth-transition/) can consume it without
reconstructing a flat sheet. The 128 million fuel setting is a ceiling, not a
measured frame-time guarantee.

The normal build installs the bundle. To build just this package, run from the
repository root:

```sh
WASI_SDK_PATH=/opt/wasi-sdk cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target wasm-cloth-package
```

Use `build/generated-shaders/wasm-cloth/effect.json` to test without installing.
For a separate install-time override, see [staging first-party packages](../../docs/shaders.md#installed-first-party-packages).
Move starts from a translating sample at
fixed extents; [`wasm-cloth-resize`](../wasm-cloth-resize/) handles Resize.
An unverified source leaves ordinary compositor presentation.
