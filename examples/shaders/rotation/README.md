# Rotation workspace effect

Enable workspace animations and select `workspace.style = "rotation"` to
use the bundled package. Keep your duration, curve, gap-fill and
`keep_overlays_static` options; remove `workspace.options.rotation.backend`.
When `keep_overlays_static` is enabled, bars and their popups stay in screen
space. If the package or required capture is unavailable, Hyprland handles
the workspace switch without a replacement Rotation effect.

For an explicit package, set `workspace.effect` to `effect.json` to move
layers with the scene, or `effect-live-layers.json` to keep non-background
layer surfaces and their popups in screen space. Both manifests share the
same shaders. Set a positive `workspace.effect_duration` for an override.

The `rotation-package-tests` compare all four gap fills, both directions,
and static-HUD replay against an independent raster reference on NVIDIA
and Mesa GLES. See the [cutover record](../../../docs/unified-runtime.md#rotation-package-only-cutover)
for live coverage and timing limits.

Set `workspace.effect_parameters` to a JSON object to override:

- `gap_fill_style`: integer `0` Morph, `1` Background, `2` Wallpaper, `3` Still
  (default).
- `gap_fill_color`: straight RGBA color in `[0,1]`, used by Background.
- `gap_fill_blur`: blur radius in physical pixels `[0,64]`, used by Wallpaper.
