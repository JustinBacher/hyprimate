# Cloth Open and Close worker

This package shares Cloth's scripted per-edge transitions (Open: dropped onto
the rod from the top, drawn along it from a side, or thrown up from the bottom;
Close: unhooked and pulled out through the chosen screen edge), fixed-step
solver, settling and opacity. It supplies the default Cloth
Open and Close effects; it can also be selected as
`bundled:wasm-cloth-transition`.

The worker prepares Open incrementally. An interrupted Close requires a
checkpoint from the last authorized predecessor draw, not a ready worker
result or a scratch draw. Close can also take that checkpoint from Cloth's
v3 Move or Resize package. If the host cannot verify it, Cloth declines
the handoff rather than substituting a flat pose. The checkpoint contains
bounded geometry and solver state, not pixels.
The host supplies the resolved edge and up to 32 validated obstacle rectangles;
the shared selector excludes overlapping windows and the Close exit corridor.

The host resolves configured screen/work-area bounds, fallback edge and Close
side using the same edge policy as Cloth. Partially clipped Close snapshots are
isolated with transparent padding; unsafe or unavailable sources are refused.
To build just this package, run from the repository root:

```sh
WASI_SDK_PATH=/opt/wasi-sdk cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target wasm-cloth-transition-package
```

Use `build/generated-shaders/wasm-cloth-transition/effect.json` to test without installing.
For a separate install-time override, see [staging first-party packages](../../docs/shaders.md#installed-first-party-packages).
Fixed-scale
draws are supported, but the retained motion-to-Close bridge is limited to
scale 1. The package does not claim a compositor frame-time bound.
`shader-cloth-transition-replay` accepts the staged transition, move,
and resize manifests in that order. `--record-inputs FILE --case open|move|resize`
records a fixed synthetic sequence ending at interrupted Close (default `move`).
`--replay-inputs FILE` uses the case in the recording. No client pixels or
desktop input history are recorded.
`--held-fade-close` interrupts a held translation and a top-left anchored resize
using the same partially transparent synthetic window source on both sides of
the handoff. It checks the exact retired-serial replay and first Close raster,
compares later motion with native Cloth, and verifies clearing and stale-draw
denial at completion. This models one source opacity, not Hyprland's fade clock.
The offscreen comparison is not a native scene or output-commit receipt.
Stock Hyprland's mapped-scene confirmation is best-effort rather than an
exact patched-host receipt.

The private lifecycle witness is `tests/nested/cloth_transition_evidence.py`.
It requires a separate plugin built with
`-DHYPRIMATE_WORKER_RECEIPT_MARKER=ON` and sets
`HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE` only in its disposable session. The
test-only marker encodes a 32-bit little-endian receipt ID in an 8×4 grid of
4-pixel black/white cells at `(8, 8)`, surrounded by a black border. It is
painted on the actual monitor pass after successful owner acceptance, not in a
capture replay. A captured marker must match a logged handle, worker serial
and Close revision. The witness compares the capture outside the marker
rectangle and rejects unmatched handoff serials. Screencopy-ready timestamps
are output-copy times, not physical display scanout.
Do not enable the marker for pure-render parity measurements.
