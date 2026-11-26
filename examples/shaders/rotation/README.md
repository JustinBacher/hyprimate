# Rotation workspace effect

Set `workspace.effect` to `effect.json` and choose a positive
`workspace.effect_duration`. The effect uses the `scene_stack` capture
profile and implements the four no-HUD gap fills. It cannot keep live
overlays fixed in screen space; use native Rotation for that configuration.

Set `workspace.effect_parameters` to a JSON object to override:

- `gap_fill_style`: integer `0` Morph, `1` Background, `2` Wallpaper, `3` Still
  (default).
- `gap_fill_color`: straight RGBA color in `[0,1]`, used by Background.
- `gap_fill_blur`: blur radius in physical pixels `[0,64]`, used by Wallpaper.
