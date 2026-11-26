# Paper movement worker package

This is a fixed-size mapped Move witness using the project's existing `PaperInteraction` Flutter response without changing its solver, units, or timing equations. The guest initializes the native 25×25 grid on `BEGIN`, then passes each ordered ADVANCE's unchanged `sample_s`, body/capture geometry, stall flag, and integration interval into `PaperInteraction::advance`. The first authorized motion sample is delivered once as the first ADVANCE. The package rejects capture-size changes. Its fixed parameter values match `config/settings.json`'s shared Paper and Flutter movement defaults.

The staged dynamic vertex buffer contains 625 `f32 xyz` positions (7,500 bytes). The immutable 3,456-index topology is the native `(a,b,d), (a,d,c)` order; the renderer reconstructs the native top-first material UVs from vertex index. Positions and the returned conservative bounds use the native Paper capture-centred units and perspective projection. The private renderer is deliberately **unlit and unshadowed**: it demonstrates geometry and source-texture mapping only, not native Paper material, color, lighting, fold shading, or shadow parity. It is not a replacement for native Paper and does not change native Paper selection.

## Build and stage

With the WASI SDK installed, set `WASI_SDK_PATH` to its root and choose an output directory outside this source tree:

```sh
WASI_SDK_PATH=/opt/wasi-sdk bash build.sh /tmp/wasm-paper-worker-package
```

The script compiles the guest and the tracked `src/window/paper/PaperInteraction.cpp`, links a freestanding module, emits the immutable little-endian index stream, and stages only runtime package assets. No generated binary or documentation is written into the source tree by default. The worker ABI header is shared from `../hyprimate_window_worker_v1.h`; this package does not define another ABI header. The runtime must validate the module against the strict worker import allowlist and reject WASI imports; `--fatal-warnings` does not replace that runtime check.

## Deterministic numerical fixture

[`trace.json`](trace.json) describes the fixed-size move, reversal and release
chosen for the [deterministic native-versus-guest runner](../../../src/wasm/tests/PaperWorkerComparison.cpp).
The BEGIN pose initializes the grid without integrating; every ADVANCE
uses the original motion sample and takes one explicit integration step.
With the WASM-enabled Hyprimate build and staged package:

```sh
cmake --build build --target shader-paper-worker-comparison
build/shader-paper-worker-comparison /tmp/wasm-paper-worker-package/simulation.wasm
```

The comparison verifies all 625 `xyz` vertices and projected bounds over
41 poses, including reversal and release. On the reference run both
comparisons had zero measured error and the mesh was non-flat.

## Private compositor witness

```sh
python tests/nested/paper_worker_evidence.py /tmp/paper-worker-evidence \
  --plugin build/hyprimate.so --render-node /dev/dri/renderD128 \
  --manifest /tmp/wasm-paper-worker-package/effect.json
```

The harness checks the printed client after outward movement and reversal,
collects owning-draw receipts, and compares the settled image to the flat
native client. The [private RTX 5070 Ti evidence](/var/tmp/hyprimate-paper-worker-print.YcUlAT/final-top-first/)
recorded 81 owning package draws, no fallback, and an exact final image. This is not
a comparison with the native material during motion, or a performance
qualification. Native Paper remains selected by its existing style name.
