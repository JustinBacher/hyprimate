# Rotation workspace effect

Set `workspace.effect` to `effect.json` for layers that move with the scene,
or to `effect-live-layers.json` for live non-background layer-shell
surfaces drawn in screen space. Both manifests use the same shaders.
Choose a positive `workspace.effect_duration`. Live-layer qualification
covers the Still gap mode with stationary translucent panels; animated
blur and popups have not been compared with native Rotation.

Set `workspace.effect_parameters` to a JSON object to override:

- `gap_fill_style`: integer `0` Morph, `1` Background, `2` Wallpaper, `3` Still
  (default).
- `gap_fill_color`: straight RGBA color in `[0,1]`, used by Background.
- `gap_fill_blur`: blur radius in physical pixels `[0,64]`, used by Wallpaper.
