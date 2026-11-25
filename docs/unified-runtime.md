# Unified effect runtime: CPU stage milestone

The [native capability and migration matrix](unified-native-matrix.md) lists the references to preserve. The package runtime now supports a WASM CPU stage, private depth, and bounded dynamic draw counts. Cube has a separately tested package candidate. The public style selection and native renderers are unchanged; no native effect is qualified for retirement yet.

```mermaid
flowchart LR
    A[effect.json and assets] --> B[Package validation and program preparation]
    B --> C[Independent instance]
    C --> D[Live tick: initialize once, then update]
    D --> E[Ordered WASM, compute and raster passes]
    E --> F[Render from committed simulation state]
    C -->|Read-only capture| F
    E -->|Fault| G[Retire instance; adapter applies safe fallback]
```

## Contract and ownership

* **One schedule.** The version 2 CPU stage extends the existing phase order. It publishes typed parameters, complete buffers and complete compute fields. Rendering uses the existing GLES meshes and raster stages. Portable dispatch, hazards, backend selection and field sampling stay in the compute library; WASM sees no GL object names and cannot request readback. Version 1 and GLSL-only content do not instantiate WASM.
* **One owner per instance.** The prepared GLES program generation holds the immutable compiled module. Each instance owns its store, parameters, declared mutable GPU resources and current phase state. CPU output bytes are borrowed only for the synchronous host call. Ping-pong swaps occur after a producing invocation succeeds. There is no host-side mirror or guest-memory snapshot.
* **Live versus replay.** Initialization and update consume only a live authorization. Duplicate or older ticks are ignored; replay skips the entire simulation schedule and uses committed frame uniforms, parameters and resources. A fault after a write is **not** rolled back by copying buffers or guest memory; the whole effect instance becomes unusable. A new successful allocation may replace it. Existing compositor adapters remain responsible for source authorization, protected content, fallback and keeping an already-submitted host target from being drawn over on failure.
* **Resize and retirement.** Keeping the same resolved resource extents preserves the instance. A storage-changing resize or context replacement uses a fresh instance; release destroys the store without a guest callback. Workspace and wallpaper still use the existing target-specific authorization and capture policies. No package can opt into more resources based on its installation path.
* **GL lifetime.** GPU objects remain owned and retired on the active GLES context as before. Typed uploads reuse portable field storage; generated vertex/instance buffers use a restored generic GLES buffer binding. Guest callbacks cannot issue arbitrary GL commands. No normal-path readback, filesystem read, or shader/module compilation occurs during a tick.

See [WASM authoring](wasm-effects.md) for the manifest, ABI and parameter-controlled draw counts, and [depth-tested geometry](shaders.md#depth-tested-geometry) for package-owned private depth. Remaining gaps in the matrix include mutable index topology, richer depth/layering, compositor-authorized scene/capture views, environment publication, and worker-style simulation. Address these across workloads rather than copying native animation APIs.

## References and retirement gates

* Historical native windows/workspaces: the local `.benchmarks/animation-memory-2026-11-23-QRhrS5/` snapshot has native plugin hashes and a methodology receipt, scene images, frame samples and summaries. It predates this change and is useful as a scene/coverage reference only. Build the exact native and candidate inputs in private build trees and recapture matched controls for retirement. See the [matrix](unified-native-matrix.md#evidence-and-reproducible-entry-points) for the individual harnesses.
* Captured a fresh **standalone Lava native reference**: 101 phases at 640×360 for each of four variants and both window modes. [Contact sheet](/tmp/hyprimate-unified-vimZxv/lava-native/native-contact-sheet.png); [raw renderer profile](/tmp/hyprimate-unified-vimZxv/lava-native/profile.csv). The profile is 120 completed draws per case at 1920×1080 on NVIDIA RTX 5060 Ti / GLES 3.2 (`615.78.08`); p95 ranged from 0.2735 to 0.3847 ms. Renderer SHA-256: `db306e21ec320ab385200f857d1cd4c4ad8f17591456305971d3ca639bc5dc58`. No compositor capture, present, or migrated comparison is included.
* Captured a fresh **native Burn window** on a private 1280×960 NVIDIA RTX 5070 Ti output: [opening](/tmp/hyprimate-unified-vimZxv/burn-configured-reference/opening.png), [curl closing](/tmp/hyprimate-unified-vimZxv/burn-configured-reference/closing.png), [provenance](/tmp/hyprimate-unified-vimZxv/burn-configured-reference/reference.json). The generic Burn harness initially timed out waiting for its first frame; the explicit-mode private harness succeeded. This is a visual reference for one window and close variant, not a comparative timing or coverage of all variants.
* The prior Cloth experiment used **Wasmtime 51 / Cranelift**, WASM SIMD and fuel, with an independently compiled WASI reactor. Its 57×57 settled-hang solver-only result was bit-identical over 600 ticks (`08263a405a5a43ea`); the improved WASM build recorded 5.59 ms p50 / 7.12 ms p99, versus 4.222 ms / 4.707 ms for the re-timed native SIMD build. Source/benchmark artifacts were local (`/tmp/cloth-port`, `/tmp/cloth-simd-fix`); these were not matched compositor workloads. The numbers are not evidence for the 3% retirement gate, and production guest packages do not get WASI.
* [Portable compute evidence](compute-benchmarks.md) distinguishes a true GLES 3.0 offscreen proof from nested compatibility and records the accepted standalone measurements. It cannot substitute for qualification of different effects or for an unchanged GLSL-only A/B.

Collect reference and replacement imagery/motion with the same seed, source, capture policy, size, scale, event, phase and parameters. Include reversals, interruptions, concurrent instances and output changes. For Cloth retain identical tessellation, fixed-step cadence, lighting and contact constraints before comparing settled and dragged front views. Do not use single mid-frame images as evidence of temporal behavior.

Compare private native/candidate builds in alternating runs only in a reserved quiet lane. Gate on a provisional 3% steady-state margin for meaningful end-to-end metrics: the upper bound of a predeclared confidence interval for the paired effect must fit the margin, with absolute timing reported so negligible microsecond changes are not overinterpreted. Record p50/p95/p99 submission and frame/presentation intervals separately; report startup/compilation, CPU simulation, host calls and uploads, GPU timer availability, missed-refresh counts, peak memory and single/concurrent workloads. Insufficient confidence, drift, altered visible workload or a missed-frame/tail regression blocks retirement. Preserve the native style and hold the public configuration cutover while any required migration is unqualified.

## Observed verification for this milestone

The Wasmtime-enabled plugin passed the link/import check. Three focused CTest cases passed: the standalone WASM sandbox, the combined package on NVIDIA GLES 3.2 (native and SLIBS), and the combined package on exact Mesa GLES 3.0 (SLIBS). The render tests cover CPU field and vertex uploads, typed parameters reaching kernels and raster stages, independent instances, duplicate ticks, replay, target preservation on parameter and real GL upload faults, and per-instance budget rejection. The WASM-only tests cover invalid signatures (including `v128` in an ABI entry point), expanded-local limits, out-of-range pointers, memory growth, traps, fuel, and host-call/byte budgets. The WASM-disabled build passed the targeted manifest, GLSL and compute example cases; the symlink admission check passed there as well.

The mixed package also passed two private nested Hyprland sessions on NVIDIA
GLES 3.2, one forced native and one forced SLIBS. Both captured the authored
geometry shift, the normal client restored after unload with an active
instance, and the shift after a second plugin load in the same compositor.
Hyprimate's DSO unmapped after unload; only the Wasmtime dependency remained
mapped. The compute receipts recorded 36 dispatches on each requested route
and no field readbacks. [Visual sequence](/tmp/hyprimate-unified-vimZxv/accepted-nested-native/lifecycle-contact-sheet.png);
[native observations](/tmp/hyprimate-unified-vimZxv/accepted-nested-native/observations.json),
[SLIBS observations](/tmp/hyprimate-unified-vimZxv/accepted-nested-slibs/observations.json).
This does not constitute nested GLES 3.0, protected-content or first-party visual parity qualification.

One standalone `shader-runtime-bench --package` sample per route used the combined example, 1920×1080, eight warm-up and 120 measured frames. Values are microseconds. A submission sample includes WASM, uploads, dispatch and raster submission; neither submission nor completion is a display-present interval. `Prepare` includes module and GPU program preparation; no stage-specific attribution is implied.

| Context / route | Prepare | Instance creation | First submit | Warm submission p50 / p95 / p99 | Mean completed |
| --- | ---: | ---: | ---: | ---: | ---: |
| NVIDIA RTX 5060 Ti, GLES 3.2, native | 60,713 | 1,651 | 232 | 20.44 / 25.91 / 33.73 | 44.53 |
| Mesa llvmpipe, GLES 3.0, SLIBS | 6,805 | 216 | 31,639 | 2,371 / 2,651 / 2,750 | 2,353 |

Raw samples: [NVIDIA](/tmp/hyprimate-unified-vimZxv/bench-native.json), [Mesa GLES 3.0](/tmp/hyprimate-unified-vimZxv/bench-es30.json). Each sample reported 16 upload bytes per measured frame and no runtime-counted GL allocations or copies in those frames. Do not use these different devices to compare backends, infer memory totals from GL-only counters, or apply the native-effect retirement gate. Cold preparation on configuration change and first use can still be noticeable.

Eight alternating, matched offscreen runs of the GLSL-only fade compared the same source with WASM compiled out and enabled. Paired median differences (enabled minus disabled) were −0.015 µs at p50, −0.061 µs at p95 and +0.140 µs at p99 for submission; mean completion differed by +0.020 µs. The p99 paired range was −3.339 to +1.080 µs. [Raw pairs](/tmp/hyprimate-unified-vimZxv/glsl-opt-in-pairs.json). This did not show a material steady-state cost in the offscreen fixture. It does not establish equivalence in Hyprland or qualify a native workload.

## Private-depth rendering milestone

Manifest v2 now supports depth-tested raster geometry in private intermediates.
The runtime reuses scratch renderbuffers by extent, charges their storage in
the instance budget, and clears depth each iteration. The caller's depth buffer
is never attached to an authored pass. The [shader-only depth example](../examples/shaders/depth/effect.json)
needs neither WASM nor compute.

The package validator and GLES tests passed with WASM disabled on NVIDIA GLES 3.2
and exact Mesa GLES 3.0. The GLES checks cover occlusion for `less` and
`less_equal`, replay with a newer frame pending, budget rejection, and restoration
of caller state on successful and failed draws. Both contexts also verified
rejection of nondefault clip control and active depth clamping, without changing
the caller's controls. The Wasmtime-enabled plugin passed the import check and
both mixed-package regressions.

In a private NVIDIA Hyprland session, the example visibly changed which quad
occluded the other. [Captured frames](/tmp/hyprimate-unified-vimZxv/final-depth-window/contact-sheet.png)
and [observations](/tmp/hyprimate-unified-vimZxv/final-depth-window/observations.json)
record the result. This qualifies the new primitive, not the native Paper, Burn,
or Planet Hop visual behavior.

## Dynamic draw counts milestone

Manifest v2 can bind integer parameters to the active vertex/index and
instance prefixes of a mesh. The validator budgets the full declared draw
capacity; WASM can update the counts and upload vertex or instance data with
the existing ABI. A zero count issues no draw, and advancing a pending tick
does not change the counts seen by a read-only replay. This does not add
mutable indices or variable-size buffer allocation.

The [WASM mesh example](../examples/shaders/wasm-mesh/effect.json) passed the
indexed prefix, instancing, capture replay, and zero-draw target preservation
checks on NVIDIA GLES 3.2 and exact Mesa GLES 3.0. The Wasmtime-enabled plugin
passed its import check and the seven focused package/GLES/WASM cases passed.
A private NVIDIA Hyprland session showed
[one](/tmp/hyprimate-unified-vimZxv/qualified-wasm-mesh-window/one.png),
[two](/tmp/hyprimate-unified-vimZxv/qualified-wasm-mesh-window/two.png), and
[three](/tmp/hyprimate-unified-vimZxv/qualified-wasm-mesh-window/three.png)
instances at the authored phases with no compute dispatch.

## Cube package candidate

Both Cube variants are [an ordinary GLSL-only workspace package](../examples/shaders/cube/effect.json).
One GLES 3.0 draw generates the exterior bevels or six interior room faces
from the vertex ID. The interior uses a subpixel guard band to close cracks
at independently clipped face edges. It does not alter the full-resolution
captures, endpoint mapping, mesh density, or sample filtering.

The native material and the real loader/runtime matched on 936 RGBA8 frame
pairs per context on NVIDIA GLES 3.2 and exact Mesa GLES 3.0. This covers
13 phases, three aspect ratios, both directions, both variants and tilt/zoom
extrema. Endpoints matched exactly; interior room-edge differences are
accepted only within one pixel and when the candidate matches the nearby
native face. Uncovered candidate pixels and alpha differences fail the test.
Read-only replay retained the prior pose with a newer tick pending.
[Matched native/package frames](/tmp/hyprimate-unified-vimZxv/cube-matched-pairs/matched-contact-sheet.png).

In four private 1280×960 NVIDIA RTX 5070 Ti sessions, both routes visibly
turned and returned to the original workspace when interrupted. The package
presented 144 frames in each variant. Native and candidate frames are in
[the private session captures](/tmp/hyprimate-unified-vimZxv/cube-private-evidence/).
These nested screenshots are not phase-locked; use the offscreen pairs for
pixel comparisons.

| Variant / route | Draw scope wall p50 / p95 / p99 (µs) | Draw interval p50 / p95 / p99 (ms) |
| --- | ---: | ---: |
| Solid / native | 33.0 / 76.1 / 97.5 | 16.680 / 16.997 / 17.394 |
| Solid / package | 66.9 / 108.0 / 144.0 | 16.670 / 16.967 / 17.391 |
| Inside-out / native | 42.3 / 71.1 / 115.2 | 16.680 / 16.963 / 17.083 |
| Inside-out / package | 44.9 / 86.0 / 101.9 | 16.694 / 16.950 / 17.291 |

These are diagnostic scopes from the visual runs, not a performance acceptance
test: the native route refreshes captures and has separate draw scopes; the
existing external workspace route can reuse frozen captures. The two routes
have different profiler scope boundaries and no timestamped display
presentation intervals in this nested setup. Full capture/timing parity,
HDR, gesture/queued turns, and controlled performance are still unqualified.
The native Cube remains selectable and is not replaced by the candidate.

```sh
cmake --build build --target cube-package-tests
ctest --test-dir build -R '^cube-package(-es30)?-tests$'
EGL_PLATFORM=surfaceless build/cube-package-tests examples/shaders/cube/effect.json /tmp/cube-pairs
/usr/bin/python tests/nested/cube_package_evidence.py /tmp/cube-private \
  --plugin build/hyprimate.so --render-node /dev/dri/renderD128 \
  --package examples/shaders/cube/effect.json
```
