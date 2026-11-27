# Cloth translated-Move worker candidate

This Move-only package runs the native `cloth_detail::MovementStepper` inside
the worker guest. It uses the native 57×57 rest grid, seeded phase, 1/120 s
solver cadence, and native `project_sheet` ordering and lighting. The guest
maintains recent solver snapshots, a four-step display latency, the
quiet-motion transition and 180 ms return-to-flat handoff. Native Cloth
remains selectable; no default changes.

The worker publishes one expanded back-to-front triangle stream: 18,816 vertices × three `f32` values (225,792 bytes). Each vertex stores projected `(x,y)` in rest-capture-relative units and `gridIndex + 4096 * shadeQ`, where `shadeQ = round((shade + 1) * 1023.5)`; the largest packed integer remains exactly representable in binary32. The shader decodes UVs and a 2,048-level shade code. Shade quantization has maximum absolute shade error `1/2047`; positions are emitted as binary32. The material block is 32 bytes.

Window layer and shade layer are rendered independently with blending disabled; the final pass applies the native destination-alpha shade tint. The two transient canvases use 32 logical pixels of padding on every side. Geometry beyond that padding is clipped by the private canvas; the guest rejects captures exceeding 4,032×4,032 logical pixels. Source pixels are sampled only with `hypr_sample_source`.

The package is intentionally limited to constant capture dimensions, integral scale-1 placement, and translated movement. Resize, fractional/scaled placement, workspace motion, and any timing or solver-cadence guarantee are not qualified by this package. Parameter defaults/ranges mirror Cloth movement settings (`strength`, `flutter`, `shading`, `variation`, `shine`, `springiness`, `gravity`). Fuel is currently configured at the host ceiling (128M) pending real guest job measurement; this is not a measured sufficiency claim.

## Build and stage

```sh
WASI_SDK_PATH=/path/to/wasi-sdk bash build.sh /tmp/wasm-cloth-package
```

The package directory stages only `effect.json`, the four shader files, and `simulation.wasm`. The local `xmmintrin.h` maps the solver's SSE2 subset to WASM SIMD128; no host-specific shim is needed. The worker ABI is shared from `../hyprimate_window_worker_v1.h`.

This is a parity candidate, not a replacement for native Cloth. The seeded replay compares native and guest geometry, shade codes, bounds, opacity and asymmetric-source RGBA for held translation, reversal and settling on NVIDIA GLES and Mesa GLES 3.0, with shading both enabled and disabled. A private NVIDIA compositor run exercises the same lifecycle and exact flat handoff; its captures are not phase-matched pixel comparisons.
The [current runtime's private handoff](/var/tmp/hyprimate-current-cloth.6gmafe/live/observations.json)
and offscreen replay both passed, including 63 published poses with and
without shading on each GLES context.

The portable replay and live proof do not cover Cloth Open, Close or a
translation that changes the capture extent. The native solver follows
those extent changes during movement, while worker v1 receipts and backing
remain fixed-size. To use the qualified route, keep `window.style = "cloth"`
and select the package only for `window.move`; leave `window.resize.effect`
empty instead of pointing it to this Move manifest.
