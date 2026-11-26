# Paper movement worker package

This is a fixed-size mapped Move witness using the project's existing `PaperInteraction` Flutter response without changing its solver, units, or timing equations. The guest initializes the native 25×25 grid on `BEGIN`, then passes each ordered ADVANCE's unchanged `sample_s`, body/capture geometry, stall flag, and integration interval into `PaperInteraction::advance`. The first authorized motion sample is delivered once as the first ADVANCE. The package rejects capture-size changes. Its fixed parameter values match `config/settings.json`'s shared Paper and Flutter movement defaults.

The worker publishes 625 interleaved `f32` positions and area-weighted
normals (15,000 bytes), a 96-byte material block, and conservative
Paper bounds. The immutable 3,456-index topology uses native face
order. Rendering consists of a light-depth pass, a maximum-blended
desktop shadow, a depth-tested printed sheet with shadow reception,
and final composition. All intermediate images and depth attachments
are private; the only borrowed image is the authorized window source.
The light-depth pass packs depth to RGBA8 for sampling on both GLES
contexts. `shading` is an optional float parameter in `[0,1]`.

This Move-only candidate accepts integral scale-1 geometry whose padded
width and height are at most 1,024 pixels, not every native Paper
window. Motion parameters use native Flutter defaults. It does not
implement Glide, opening, closing, resize, or native blur.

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

The fixture verified zero measured error for all 625 positions and
normals, the material block and conservative bounds across 41 poses.
The trace moves, reverses, and releases a non-flat sheet before the
same terminal handoff as the native solver.

## Matched native material replay

```sh
cmake --build build --target shader-paper-package-material-replay
EGL_PLATFORM=surfaceless build/shader-paper-package-material-replay \
  /tmp/wasm-paper-worker-package/effect.json /tmp/paper-material-pairs
```

For actual Mesa GLES 3.0, select the Mesa EGL vendor, set
`MESA_GLES_VERSION_OVERRIDE=3.0 LIBGL_ALWAYS_SOFTWARE=true`, and pass
`--require-es30`. Use a new output directory for each run.

The fixture compares the actual native material and package against the
same worker receipt, printed source with alpha holes, and 540×380
Flutter travel, reversal, and release. Both drivers matched 46 poses
and the terminal handoff. The worst whole-frame mean RGBA8 error
was 0.00025 levels on NVIDIA and 0.00230 on Mesa; on Mesa, up to four
pixels per frame differed by more than 16 levels. The native desktop
shadow accounted for more than 6,500 sampled differences on each driver.
The default Flutter trace did not measurably self-occlude, so a separate
two-panel geometry control isolated self-shadow without changing the
production shaders: all 7,929 (NVIDIA) and 8,016 (Mesa) significantly
darkened reference samples matched within three levels and darkened
relative to the no-self-shadow control.

[Side-by-side comparison](/var/tmp/hyprimate-paper-lit.eR2EJd/material-comparison.png) ·
[NVIDIA raw frames](/var/tmp/hyprimate-paper-lit.eR2EJd/caster-nvidia/) ·
[Mesa raw frames](/var/tmp/hyprimate-paper-lit.eR2EJd/caster-es30/).
These are raw, phase-matched material results, not compositor timings
or qualification of other Paper modes.

## Private compositor witness

```sh
python tests/nested/paper_worker_evidence.py /tmp/paper-worker-evidence \
  --plugin build/hyprimate.so --render-node /dev/dri/renderD128 \
  --manifest /tmp/wasm-paper-worker-package/effect.json
```

The harness checks the printed client, including the orientation of
an asymmetric green fiducial, after outward movement and reversal.
It records owning-draw receipts and checks the exact settled image
against the flat native client. The
[private RTX 5070 Ti evidence](/var/tmp/hyprimate-paper-lit.eR2EJd/private-lit-top-first/)
recorded 82 owning draws, no fallback, and an exact final image.
This check is not a phase-matched native material comparison or a
performance qualification. Native Paper remains selected by name.
