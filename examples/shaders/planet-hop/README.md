# Planet Hop focused workspace package

Select `effect.json` as the external workspace effect. This GLSL-only v2
package needs no WASM SDK or build step. It requests `scene_stack` with a
0.22 live boundary and uses the configured transition time. Set 800 ms and a
linear Planet Hop curve to match the native focused defaults:

```lua
hl.config({plugin={hyprimate={workspace={
    enabled=true,
    style="planet_hop",
    options={planet_hop={curve="linear"}},
    effect="/absolute/path/to/examples/shaders/planet-hop/effect.json",
    effect_duration=800,
}}}})
```

This candidate is only for the focused layout. Its defaults are `surface`
windows and `fade` shell overlays. Set `window_fade` or `overlay_world`
to `true` in `workspace.effect_parameters` to select the corresponding
native mode independently. The package retains the native 64×64
double-hemisphere triangle workload, focused camera equations, square-to-disk
chart, procedural relief, world-space star layers, shell/window scene-stack
recovery, read-only D24 foreground depth and exact captured endpoint output.
The package derives camera motion from progress and direction; `scene_parameters`
stores the view-projection columns once per frame in a 4×1 RGBA32F texture.
Current and previous layers are independently peeled against their own
backdrop before interpolation with `hypr_workspace_live_mix`.

The opaque pass uses both indexed charts; the foreground pass uses only the
front chart because its shader discards every back-hemisphere fragment. Keep
both `.u32le` assets next to the manifest when installing the package.
Regenerate the checked-in topology with `python3 generate-indices.py`.

The frame texture requires RGBA32F color-renderability. The scene texture uses RGBA16F and premultiplied blending; a driver may require float color-buffer/blend support (including `GL_EXT_color_buffer_float` and/or `GL_EXT_float_blend`) for those operations. GLES 3.0 shader-language support alone does not guarantee these formats or blending; the runtime's format/capability checks may decline the package even when its GLSL links on GLES 3.0.

The package does not implement floating individual windows, native HUD
and blur replay, monitor/all/solar-system layouts, or workspace previews.
Use the native style for those modes. A runtime failure in an already
queued authored turn does not authorize borrowing another capture or
running another renderer over that target.

The [qualification report](../../../docs/unified-runtime.md#focused-planet-hop-package)
records phase-matched render comparisons for all four combinations on
two GLES contexts, and forward/reverse handoff checks in a private
NVIDIA compositor. This is not a native retirement or performance qualification.

The shaders were adapted from Hyprimate's MIT-licensed native Planet Hop.
The procedural hash is “Hash without Sine” by David Hoskins,
Copyright (c) 2014, MIT; see [third-party notices](../../../THIRD_PARTY_NOTICES.md).
