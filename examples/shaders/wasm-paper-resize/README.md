# Paper Resize package

This ordinary window-lifecycle Resize package uses the native `PaperInteraction`
implementation, including its measured motion interval, bounded integration,
stall handling, edge loads, movement response, and exact settle boundary. It
accepts changing capture sizes throughout the gesture. It does not alter the
fixed-size Paper Move worker or use the worker ABI. Native Paper remains
selectable; selecting this package is optional.

The guest emits the native 25×25 grid, area-weighted normals, material and
conservative bounds. Rendering reuses the Paper Move material and index topology.
The two transient color/depth surfaces have fixed 1024×1024 backing so a change
of capture does not recreate the lifecycle instance. The shadow vertex and
material shaders use only the current padded subrectangle; presentation clips to
that subrectangle. No desktop image is sampled.

The `hyprimate_window_worker_v3.stage_handoff` lifecycle import publishes the
same 15,080-byte PIH1 v2 record as Paper Move during Project, including the
displayed serial and uniform Resize crease. Only a successful owner-tick draw
promotes it for the separate crumple Close consumer. Coalesced, failed or
revoked poses do not replace the last drawn record. This does not make Resize a
worker package or change its fuel contract; the handoff is bounded geometry, not
a client image.

Supported inputs are integral, scale-1 body and capture boxes, each 1–960 pixels
in both dimensions with coordinates between -1,000,000 and +1,000,000. Every
box in a motion sample must meet the same limits. Project also rejects a pose
whose conservative Paper bounds do not fit the capture plus 32 pixels on each
side. Invalid or unsupported input fails before publishing a pose, rather than
clipping it into an apparently valid result. This bounded package does not claim
fractional placement, other scales, native blur, or Open/Close/Move support.
The compositor's other lifecycle, source, output and resource limits still apply.

The float parameters `stiffness`, `inertia`, `settle_damping`, `shading`,
`resize_fold_intensity`, `resize_curl_intensity`, `resize_crease_density`,
`flutter_air_resistance`, `flutter_intensity`, `flutter_frequency`,
`flutter_lift`, `flutter_torsion`, `glide_friction`, `glide_corner_lift`,
`glide_edge_curl`, and `glide_shadow_separation` have the corresponding native
Paper defaults and ranges. `move_style` is 0 for Flutter and 1 for Glide. These
are package parameters, not automatic reads of native settings; set them to
match the selected native configuration. Move controls matter for translated
resize samples as in native Paper.

## Build and replay

```sh
WASI_SDK_PATH=/path/to/wasi-sdk bash examples/shaders/wasm-paper-resize/build.sh /tmp/wasm-paper-resize-package
cmake --build build --target shader-paper-resize-package-replay
EGL_PLATFORM=surfaceless build/shader-paper-resize-package-replay /tmp/wasm-paper-resize-package/effect.json
```

To require actual Mesa GLES 3.0, additionally set
`MESA_GLES_VERSION_OVERRIDE=3.0 LIBGL_ALWAYS_SOFTWARE=true`, select the Mesa EGL
vendor as appropriate, and append `--require-es30`. The offscreen replay compares
native and package RGBA at the same observation/Project phase through held growth,
shrinkage, translation and release, using changing source dimensions and alpha
holes. It exercises default and custom settings, conservative bounds, committed
replay without guest execution or upload, and the exact completion boundary.
The replay passed both NVIDIA GLES 3.2 and actual Mesa GLES 3.0 with the
same native and package completion boundary in each parameter set. The
ordinary lifecycle's per-tick fuel limit is unchanged; exceeding it fails
closed.

```sh
python tests/nested/window_resize_lifecycle_evidence.py /tmp/paper-resize-live --style paper \
  --plugin build/hyprimate.so --render-node /dev/dri/renderD128 \
  --manifest /tmp/wasm-paper-resize-package/effect.json
```

In the [private NVIDIA run](/var/tmp/hyprimate-paper-planet-live.hrOMPR/paper/observations.json),
the package made 92 owning draws during anchored 440×300 → 520×356 → 440×300
resize. Both legs showed deformed, upright printed content and the output
matched the flat native client exactly at settle and the wallpaper after erase.
This is a compositor lifecycle witness, not phase-matched live pixel parity.
