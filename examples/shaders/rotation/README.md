# Rotation workspace effect

Set `workspace.effect` to `effect.json` for layers that move with the scene,
or to `effect-live-layers.json` for live non-background layer-shell
surfaces drawn in screen space. Both manifests use the same shaders.
Choose a positive `workspace.effect_duration`. Existing live-layer evidence
covers Still with stationary translucent panels. The private
`tests/nested/rotation_hud_evidence.py` fixture compares all four unblurred
gap modes with native static HUD, including settled and interrupted reversals;
its request-timed captures are not phase-locked. Run it with:

```sh
/usr/bin/python tests/nested/rotation_hud_evidence.py /tmp/rotation-hud-private \
  --plugin build/hyprimate.so --render-node /dev/dri/renderD128
```

Animated blur and popups still need direct native/package witnesses. The host
already replays layer surfaces, popups and the HUD blur pass for live layers;
no missing host capability has been established by these fixtures.

Set `workspace.effect_parameters` to a JSON object to override:

- `gap_fill_style`: integer `0` Morph, `1` Background, `2` Wallpaper, `3` Still
  (default).
- `gap_fill_color`: straight RGBA color in `[0,1]`, used by Background.
- `gap_fill_blur`: blur radius in physical pixels `[0,64]`, used by Wallpaper.
