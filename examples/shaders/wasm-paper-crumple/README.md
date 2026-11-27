# Paper crumple Open worker

This opt-in package runs the native `PaperCrumple` Open solver, including its
packing code, `PaperTopology` and `PaperContact`, compiled for WASI without
threads, stop tokens, environment tuning, or changes to the native physics.
`PaperInteraction.cpp` supplies the shared sampling code linked by the solver;
this is not the interactive Paper Move/Resize effect. Close and reversals are
not implemented; native Paper remains the default.
When a transparent Open is closed before its first visible pose, the host
revokes its worker and attempts a verified blank Close instead of creating
a fresh sheet. This requires the compositor's Close hooks and an eligible
public snapshot/fadeout; unavailable or rejected snapshot proof is not
claimed to provide a no-flash guarantee. After a visible pose the package
does not retain the solver for Close.

## Worker contract

The module exports `memory` and `simulate: () -> i32`. `simulate` reads one
`hyprimate_window_worker_v1.job`, returns a `POSE` or `COMPLETE` via
`hyprimate_window_worker_v1.result`, and stages position/normal/UV floats,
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
The package declares 128,000,000 fuel per invocation, the current worker
maximum. This is a hard limit, not a guarantee for every input or seed.
The Low and Medium native/WASM model replay observed at most 67.7 million
fuel in a preparation quantum for its covered scenarios. `wasm::ExecutionStatistics`
provides additive `worker_fuel`, `entry_calls`, `inclusive_ns`, `host_ns` and
transfer counters when a profile pointer is supplied to the worker runtime.
Fuel exhaustion fails closed; other scenarios must not be assumed qualified.

The strict module imports `hyprimate_math_v1` for native host `sin`, `cos`,
`exp`, `expm1`, `pow`, `atan2`, and two- and three-argument `hypot`. This
avoids differences between native and WASI library implementations while leaving native solver
math unchanged. The worker-only calls have a separate 131,072-call budget per
quantum and trap on non-finite arguments or results. The three-argument import
is necessary because native and WASI C++ libraries may implement that overload
differently. See [the worker ABI](../../../docs/wasm-effects.md#window-worker-profile-v1).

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
completion, replay without another upload, and fuel-exhaustion denial.

`tests/nested/window_open_lifecycle_evidence.py --style paper` passed on private
NVIDIA Hyprland 0.57.0 with fade enabled and disabled: the printed sheet visibly
folded, the final client matched exactly, erasure was exact, and Close during
transparent preparation left only the wallpaper. Pop-in goal sizing and source
placement are covered by that witness. These checks do not establish every seed,
size, parameter, High quality, blurred path, or loaded-machine cadence.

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
the effective native Open values. Defaults and ranges mirror native Open:
`crumpliness` 0.6, `shading` 0.7, `variation` 0.5, `fold_density` 0.55,
`paper_stiffness` 0.72, `crumple_size` 0.18 (0.1–0.45),
`rotation_intensity` 0.22, `unfold_tension` 0.62, `settling` 0.45,
`crease_persistence` 0.62, and shared `inertia` 0.45. Unless specified,
ranges are 0–1. `duration_ms` defaults to 600 and this package accepts
1–60,000 ms; zero-duration native Open declines rather than starting.
`crumple_origin` is 0 center, 1 random, 2 cursor, 3 left, 4 right, 5 top,
6 bottom. Cursor uses the event pointer clamped to capture or the center if
absent. `force_direction` is 0 inward, 1 directional, 2 rotational.
`simulation_quality` is explicitly 1 Low (default), 2 Medium, or 3 High.
Native Adaptive also depends on concurrent worker load and is intentionally
not offered or claimed equivalent. Values are read once at BEGIN and changes
are rejected for that worker. The event seed is supplied by the host.

## Build

```sh
WASI_SDK_PATH=/tmp/wasi bash examples/shaders/wasm-paper-crumple/build.sh /tmp/wasm-paper-crumple-package
```

The builder stages shaders and a freestanding module outside the source tree.
To install, stage it as `wasm-paper-crumple` inside a directory passed as
`HYPRIMATE_STAGED_SHADER_DIR` when configuring a Wasmtime-enabled build; select
`bundled:wasm-paper-crumple` explicitly as the window Open effect. The package
does not change native defaults or transfer solver state into native Close.
