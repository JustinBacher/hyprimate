# Construction Open, crew-carry Move, EdgeStretch Resize and fresh Close packages

These opt-in window-lifecycle packages use the native Construction simulations and the original Construction atlas, premultiplied before filtering exactly as in the native material. Project stages bounded native-order geometry. Native Construction remains selectable and is the reference; native selectors and defaults are unchanged.

`effect.json` admits unblurred mapped Open only. It uses the native `ConstructionSite` and `ConstructionCrew` seeded schedule and panel cuts, drives the body to the opening goal on entry, releases it on the following step, and declines a changed body, capture, screen, work area or scale. The seated interval requests native presentation rather than drawing a flattened identity image.

`effect-crew-carry.json` explicitly selects native `crew_carry` for translated Move; it does not change the native transport selector or claim to represent the default, crane, piece relocation or stretch. It advances the native `MotionSite` and intact transport with the observation's acquisition seed, motion samples, hold and release timing, using the current isolated window image as the intact source. Native identity intervals are presented directly. It admits fresh same-size moves with unchanged capture insets, fixed integral output scale and integral device-pixel capture edges; resize, workspace shifts, retained event handoffs, capture reframing, changed screen/work area and blurred or desktop-containing input are declined. Placement stays under the compositor's control throughout and the carried face settles back into its current wall/window alignment.

`effect-resize.json` admits fresh unblurred fixed-output Resize and advances the native `MotionSite`'s `EdgeStretch`, including anchored growth, shrink, reversal, holds and release. The intact client quad uses the current isolated capture and its current dimensions; the native crew and shadows are drawn in native order. An identity batch requests native presentation, including when `worker_size` is zero. Integral device-pixel capture edges and an integral output scale are required. Workspace shifts, output/work-area changes, move grabs, retained entries and previous Move/Open/Close handoffs are declined; this package does not transfer state from another prepared manifest. The compositor retains placement and supplies the current capture on each frame.

`effect-close.json` admits fresh unblurred Close only, with no prior lifecycle event or retained handoff. It uses native `CloseSite` and `RegionalClose`, the event seed, duration and worker size. It stages the source-ordered expanded triangle prefix followed by the native crew, dust and flash quads, with the body-centered native perspective and premultiplied source-over blending; it does not depth-test. Only scale 1, integral capture edges and a complete on-screen retained crop at unchanged body, capture, screen and work area are admitted. Fractional, partly clipped, reframed, retained-event and blurred cases are not covered; unsupported Close falls back to the compositor fadeout, not native Construction.

The mapped packages use the existing host's isolated mapped source policy. Close uses the fixed authorized retained source. Authorized read-only capture replay uses the committed pose without advancing it; this is not a separate matte lease and does not qualify blurred output.

## Build and stage

```sh
WASI_SDK_PATH=/opt/wasi-sdk bash examples/shaders/wasm-construction/build.sh /tmp/wasm-construction-package
```

The script requires a host C++ compiler and libpng. It stages all four manifests, their WASI guests, and a premultiplied copy of the tracked `src/window/construction/art/construction.png` without modifying the original. The guests link the tracked native simulations, with no new host imports.

## Native comparison

With a WASM-enabled build, the offscreen replay loads all four manifests and exercises phase-matched native and package material, the asymmetric translucent client, atlas bytes, pose bounds, placement/release, carry pickup, reversal, held pause, release and completion. Resize compares the current, dynamically sized decorated capture and ordered crew across anchored growth, shrink and reversal, checks native identity handoff and unsupported observations, and replays a committed image while a later pose is staged. Close compares native indexed geometry and ordered effects with expanded package triangles, checks fold and overlapping artwork, terminal status, invalid observations, and replay of the previous committed image while the next pose is staged:

```sh
cmake --build build --target shader-construction-package-replay
EGL_PLATFORM=surfaceless build/shader-construction-package-replay /tmp/wasm-construction-package/effect.json
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true MESA_GLES_VERSION_OVERRIDE=3.0 \
  build/shader-construction-package-replay /tmp/wasm-construction-package/effect.json --require-es30
```

All four variants passed same-driver comparisons on NVIDIA GLES 3.2
and actual Mesa GLES 3.0. Raster comparisons cover scale 1; Open scale 2
admission is exercised separately.

The [private Open run](/var/tmp/hyprimate-final-live.sxxzml/construction/observations.json)
settled to the exact flat source, denied protected Open, and unloaded during
an active package draw without changing the resulting native image.
The [private Crew Carry run](/var/tmp/hyprimate-construction-carry-live.Azk6mv/evidence/observations.json)
showed separate moving crew pixels on both translation legs, kept the
asymmetric print aligned, and restored the exact client and wallpaper.
Reproduce these with `tests/nested/window_open_lifecycle_evidence.py --style construction`
and `tests/nested/construction_carry_evidence.py`, respectively.
The [installed Close run](/var/tmp/hyprimate-installed-construction-close.c6zKfk/evidence/observations.json)
selected `bundled:wasm-construction/effect-close` on the private output.
Fresh Close presented a moving fold, made one authorized crop copy, then
erased pixel-exactly; protected Close made no crop copy or package draw.
Use the Open harness with `--close` to reproduce. The
[private Resize run](/var/tmp/hyprimate-construction-resize.zZx2uu/live/observations.json)
witnessed supporting crew on both anchored resize legs, aligned print and
pixel-exact settle and erase. Reproduce with
`tests/nested/window_resize_lifecycle_evidence.py --style construction`.
These checks do not qualify blurred or retained Construction transitions.
