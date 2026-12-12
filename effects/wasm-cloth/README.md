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

The normal build installs the bundle. To test a local build, run
`WASI_SDK_PATH=/path/to/wasi-sdk bash build.sh STAGE/wasm-cloth` and use
`HYPRIMATE_STAGED_SHADER_DIR=STAGE`. Move starts from a translating sample at
fixed extents; [`wasm-cloth-resize`](../wasm-cloth-resize/) handles Resize.
An unverified source leaves ordinary compositor presentation.
