# Paper crumple Open/Close worker

This opt-in package runs the native `PaperCrumple` Open and Close solver,
including its packing code, `PaperTopology` and `PaperContact`, compiled for
WASI without threads, stop tokens, environment tuning, or changes to the native
physics. `PaperInteraction.cpp` supplies the shared sampling code linked by the
solver; this is not the interactive Paper Move/Resize effect. Native Paper
remains the default.
When a transparent Open is closed before its first visible pose, the host
revokes its worker and attempts a verified blank Close instead of creating
a fresh sheet. This requires the compositor's Close hooks and an eligible
public snapshot/fadeout; unavailable or rejected snapshot proof is not
claimed to provide a no-flash guarantee. A visible Open continues in the same
guest from its last successfully drawn solver checkpoint. Fresh Close starts
from a flat capture. Close after the ordinary Move or Resize package consumes
the last successfully drawn interaction grid, so it does not restart flat.

## Worker contract

The module exports `memory` and `simulate: () -> i32`. `simulate` reads one
`hyprimate_window_worker_v3.job`, returns a `POSE` or `COMPLETE` via
`hyprimate_window_worker_v3.result`, and stages position/normal/UV floats,
material floats and little-endian U16 triangle indices in that order. A POSE
also supplies capture-local conservative bounds. A nonzero return, trap,
exhausted fuel, or invalid receipt must retire the instance without publishing
partial output. Staged memory remains valid until the next invocation. BEGIN
sets up a fresh Open and returns an empty indexed pose. The next 56 ADVANCE
jobs each perform exactly one original packing tick and return that same
transparent pose. The host replaces the client raster with a transparent clear
until a nonempty pose is authorized and drawn. The following ADVANCE finalizes
packing and marks its receipt ready (`pose.progress = 1`) even if still
transparent; preparation receipts use `pose.progress = 0`. Later ADVANCE jobs integrate
and publish native surfaces until COMPLETE. During preparation, elapsed is
accumulated as `min(backlog + advance_s, 0.05)` and not integrated. Once active,
each job consumes at most the native 1/240-second publication slice and keeps
the rest. The host splits authorized display intervals into ordered slices and
retries unsent work under bounded backpressure. Unsubmitted integration time
is capped at 50 ms: newly observed elapsed beyond that cap is discarded, while
accepted slices remain ordered. Overload stretches the effect; other failures
or a lack of progress may retire it rather than block the compositor.
The host must schedule preparation on authorized display ticks
even without elapsed time; do not invent elapsed or publish partially completed
work. No new worker status or yield ABI is assumed. A preparation tick is a
bound on tick *count*, not on its cost.

Visible Open poses use a single-unacknowledged-publication fence. On Close the
host discards speculative Open jobs and sends a zero-delta Close ADVANCE with
the Close parameter bank and the last successfully drawn Open serial. The guest
restores that exact solver checkpoint before reversing. Fresh Close uses a flat
initial sheet. An interaction-seeded Close reads one validated handoff during
BEGIN and starts from that displayed grid and shadow; if an opted-in interrupted
motion has no successfully drawn handoff, the package does not substitute a flat
Close. A pending Close draws no native or flat substitute before authorization.

The package declares 128,000,000 fuel per invocation, the current worker
maximum. This is a hard limit, not a guarantee for every input or seed.
The Low and Medium native/WASM model replay observed at most 67.7 million
fuel in a preparation quantum for its covered scenarios. `wasm::ExecutionStatistics`
provides additive `worker_fuel`, `entry_calls`, `inclusive_ns`, `host_ns` and
transfer counters when a profile pointer is supplied to the worker runtime.
Fuel exhaustion fails closed; other scenarios must not be assumed qualified.

The opt-in `paper-open-package-replay effect.json --close-fuel-diagnostic`
generates a flat 320×220 interaction handoff and advances a Low-quality,
1400 ms Close using seed `16395720442988922074`. The current guest is known to
exhaust the 128M quantum at serial 319; this command intentionally reports the
failure and exits nonzero until the bounded-work regression is fixed. It needs
no GL context and contains no captured client data.
Refitting the clearance tree across unchanged topology did not fix the
same serial-319 failure. The experimental refit was not adopted.
An experiment replacing integrated Close render patches with straight
triangles eliminated their clearance searches but moved the same trap
only to [serial 320](/var/tmp/hyprimate-paper-linear.DGRjGK/diagnostic.log).
The matching WASM symbol table identified the active stack as the
contact broadphase sweep inside `ContactSolver::resolve_impacts`, not
mesh reconstruction. The rendering change was not adopted.

The strict module imports `hyprimate_math_v1` for native host `sin`, `cos`,
`exp`, `expm1`, `pow`, `atan2`, and two- and three-argument `hypot`. This
avoids differences between native and WASI library implementations while leaving native solver
math unchanged. The worker-only calls have a separate 131,072-call budget per
quantum and trap on non-finite arguments or results. The three-argument import
is necessary because native and WASI C++ libraries may implement that overload
differently. See [the worker ABI](../../../docs/wasm-effects.md#window-worker-profile-v1).

## Interaction handoff

The ordinary Move and non-worker Resize packages publish a fixed 15,080-byte
`PIH1` version-2 record through worker/lifecycle v3. It contains a checksum,
the displayed serial, integral capture dimensions, thickness, opacity, shading,
shadow, the uniform interaction-face crease at offset 12, and 625 `x/y/z`
little-endian `f64` samples on the canonical 25×25 interaction UV grid. UVs and
faces are implicit; the record contains no client pixels or native pointers.
Version 2 preserves the uniform nonzero crease produced by Resize. The consumer
validates exact size/version/checksum, source serial, finite bounded geometry,
dimensions and material ranges before constructing a `PaperSurface`. The host
treats the record as opaque and retains it only after the matching owner draw
succeeds. Crumple consumes this sideband but does not reserve it in its render
packet, whose declared outputs remain within the existing 256 KiB limit.

## Geometry and material

Capture and body must be integral scale-1 rectangles, 1–960 pixels per side,
with coordinates in [-1,000,000, 1,000,000]. Capture size and parameters must
remain fixed. Every conservative Paper bound must fit the capture padded by 32
pixels on each side. Unsupported inputs or poses fail before publication. This
is an explicit subset, not native Paper's full geometry support. Native blur is
not available. The packet reserves at most 640 physical faces. The shared
`CPaperRenderMesh` reconstructs twelve 32-byte vertices per face, with
crease-weighted normals and PN patch geometry. A sequential U16 index stream
preserves that exact triangle order: 7,680 vertices, 7,680 indices and a
96-byte material block total 261,216 bytes, below 256 KiB. If the surface
exceeds capacity, it fails rather than decimating. UVs come from the native
material coordinates, not vertex IDs. Light bounds are fitted to the
reconstructed stream as in `CPaperMaterial`; the package reuses the existing
light-depth, desktop-shadow, sheet shade and presentation material.

## Qualification

The seeded native-versus-package replay passed for both explicit Low and Medium
quality on NVIDIA GLES 3.2 and actual Mesa GLES 3.0. Each quality compared 35
published poses under the original mean/local pixel limits; native and package
both completed at serial 202. The oracle validates packet structure and compares
rendered output rather than requiring pairwise-identical adaptive triangulations.
It also checks transparent preparation, readiness, bounded backlog, exact flat
completion, replay without another upload, and fuel-exhaustion denial. The Close
path additionally passed fresh-flat and interaction-seeded raster comparisons at
the original pixel limits on both backends, exact completion/erasure, direct
Open checkpoint reversal, and malformed, truncated and wrong-serial PIH1 v2
rejection. The PIH1 interaction suite passed exact nonzero-crease round-trip and
nonuniform-crease rejection.

`tests/nested/window_open_lifecycle_evidence.py --style paper` passed on private
NVIDIA Hyprland 0.57.0 with fade enabled and disabled: the printed sheet visibly
folded, the final client matched exactly, erasure was exact, and Close during
transparent preparation left only the wallpaper. Pop-in goal sizing and source
placement are covered by that witness. These checks do not establish every seed,
size, parameter, High quality, blurred path, or loaded-machine cadence.

`tests/nested/paper_close_package_evidence.py` also passed on private NVIDIA
Hyprland 0.57.0 for fresh Close, visible-Open reversal, continuously active Move
and continuously active Resize, each with fade on and off. Lossless screencopy
frames showed the printed folded sheet without a flat intermediate for the
interrupted cases, followed by exact wallpaper erasure and no native fallback.
The witness checks Move/Resize during recorder warmup so Close interrupts an
active bent pose rather than an already settled flat sheet. Evidence is in
[the recorded run](/var/tmp/hyprimate-paper-close-v2-6/observations.json). This
is visual/lifecycle evidence at 60 Hz, not phase-matched live native parity.

The following native standalone measurements use seed 1, default
`PaperParams` except 600 ms duration and explicit quality, sampling the
finalized pose and every 1/240 s advance through completion. Point and face
columns are independent maxima; packet size is calculated from maximum faces
using `faces * 408 + 96` bytes. They are examples, not bounds on other seeds,
parameters, aspect ratios or High quality.

| Capture | Quality | Max points | Max faces | Max packet bytes |
|---|---:|---:|---:|---:|
| 320×240 | Low | 124 | 218 | 89,040 |
| 320×240 | Medium | 122 | 215 | 87,816 |
| 640×480 | Low | 124 | 218 | 89,040 |
| 640×480 | Medium | 122 | 215 | 87,816 |
| 960×540 | Low | 145 | 263 | 107,400 |
| 960×540 | Medium | 145 | 263 | 107,400 |
| 960×960 | Low | 157 | 286 | 116,784 |
| 960×960 | Medium | 158 | 282 | 115,152 |

`measure.cpp` reproduces the sampling method without a repository build:

```sh
c++ -std=c++23 -O2 -DNDEBUG -Isrc examples/shaders/wasm-paper-crumple/measure.cpp \
  src/window/paper/{PaperCrumple,PaperTopology,PaperContact,PaperInteraction}.cpp \
  -o /tmp/paper-crumple-measure
env -i /tmp/paper-crumple-measure
```

The clean environment prevents native tuning environment variables from
altering the result.

## Settings

Package parameters do not automatically read native configuration. Set them to
the effective native values for the selected transition. Defaults and ranges
mirror native Open/Close:
`crumpliness` 0.6, `shading` 0.7, `variation` 0.5, `fold_density` 0.55,
`paper_stiffness` 0.72, `crumple_size` 0.18 (0.1–0.45),
`rotation_intensity` 0.22, `unfold_tension` 0.62, `settling` 0.45,
`crease_persistence` 0.62, and shared `inertia` 0.45. Unless specified,
ranges are 0–1. `duration_ms` defaults to 600 and this package accepts
1–60,000 ms; zero-duration native Open/Close declines rather than starting.
`crumple_origin` is 0 center, 1 random, 2 cursor, 3 left, 4 right, 5 top,
6 bottom. Cursor uses the event pointer clamped to capture or the center if
absent. `force_direction` is 0 inward, 1 directional, 2 rotational.
`simulation_quality` is explicitly 1 Low (default), 2 Medium, or 3 High.
Native Adaptive also depends on concurrent worker load and is intentionally
not offered or claimed equivalent. Values are fixed within each transition.
A same-instance Open-to-Close continuation deliberately replaces the Open bank
with the Close bank; other parameter changes are rejected for that worker. The
event seed is supplied by the host.

## Build

```sh
WASI_SDK_PATH=/tmp/wasi bash examples/shaders/wasm-paper-crumple/build.sh /tmp/wasm-paper-crumple-package
```

The builder stages shaders and a freestanding module outside the source tree.
To install, stage it as `wasm-paper-crumple` inside a directory passed as
`HYPRIMATE_STAGED_SHADER_DIR` when configuring a Wasmtime-enabled build; select
`bundled:wasm-paper-crumple` explicitly as the window Open and/or Close effect.
The package does not change native defaults or transfer package solver state
into a native Close fallback.
