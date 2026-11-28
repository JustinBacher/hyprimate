# Cloth Open and Close worker

This opt-in ordinary package shares native Cloth's gathered opening, fixed-step
transition solver, settling, opacity and screen-edge Close path. Select the same
`bundled:wasm-cloth-transition` package for both `window.open.effect` and
`window.close.effect`, with event durations set using `effect_duration`. The
native Cloth selection and defaults are unchanged.

The worker prepares Open incrementally and retains the pose and real-time
velocity paired with the last successful owner draw. On interruption it restores
that checkpoint, rather than using later speculative work. Fresh Close accepts
the matching Cloth handoff from the v3 Move or Resize package. The checkpoint is
bounded geometry/state only, not source pixels. An invalid handoff is rejected.
The host supplies the resolved edge and up to 32 validated obstacle rectangles;
the shared selector excludes overlapping windows and the Close exit corridor.

Build with `WASI_SDK_PATH=/path/to/wasi-sdk bash build.sh STAGE/wasm-cloth-transition`
and set `HYPRIMATE_STAGED_SHADER_DIR=STAGE` when building Hyprimate. The worker
requires a scale-1 isolated source; it does not claim a compositor frame-time
bound. The revised packages still require seeded native/package pose and RGBA
replays on NVIDIA GLES 3.2 and Mesa GLES 3.0, bounded fuel/failure tests, and
private Hyprland lifecycle evidence before they can be considered qualified.

The private lifecycle witness is `tests/nested/cloth_transition_evidence.py`.
It requires a separate plugin built with
`-DHYPRIMATE_WORKER_RECEIPT_MARKER=ON` and sets
`HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE` only in its disposable session. The
test-only marker encodes a 32-bit little-endian receipt ID in an 8×4 grid of
4-pixel black/white cells at `(8, 8)`, surrounded by a black border. It is
painted on the actual monitor pass after successful owner acceptance, not in a
capture replay. A captured marker must match a logged handle, worker serial
and Close revision; the first Close and last predecessor are compared exactly
outside the marker rectangle. Missing markers or unmatched handoff serials
fail the witness. Screencopy-ready timestamps are output-copy times, not
physical display scanout. The marker is absent from production builds and must
not be used for pure-render parity measurements.
