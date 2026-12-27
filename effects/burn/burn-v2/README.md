# Burn V2

A second Burn package, next to the original in `effects/burn`, which stays the default for
`window.style = "burn"`. Set `window.options.burn.version = 2` to use this one for every event.
The guest decides when and where things burn; every flame, tear, curl and scrap is computed
on the GPU.

## Window half

Open, Close and the dragged window itself run in the window lifecycle (`simulation.cpp`).

| Pass | Work |
|---|---|
| `w_arrival` | Arrival time of the front. Open evaluates pressure points and folds once; Close relaxes travel cost inward from staggered edge ignitions, a few cells ahead of the visible front. |
| `w_fuel` | Fuel, vapour, smoke and surface glow released by the paper. |
| `w_air` | Four-phase buoyant gas, four steps per frame. |
| `w_root` | Open only: flames die without a burning root below them. |
| `w_blur` | Three-radius bloom. |
| `sheet`, `flames`, `chips`, `pieces`, `glow` | The torn window, fire, printed scraps, sparks and ash, bloom. |

A plain drag has no window fire, so `window_fire` skips the Update passes. Smoke and glow
fade before the last frame, because the compositor then shows the real window or nothing.
The window's own drop shadow is left to the compositor at both ends for the same reason.

## Trail half

Move and Resize send geometry records to the `burn_ground_visual` continuation
(`ground.cpp`), which burns the uncovered desktop after the wallpaper. `deposit` keeps, per
pixel, when the window arrived, when it left and how far inside it the pixel was;
`paper.glsl` derives the whole sheet from that. The trail heals within about three seconds.
The declared footprint follows living debris, so nothing is clipped at its edge.

`char_color` and `char_opacity` style the whole burnt sheet, in the trail and behind a closing window. Embers, flames and flying pieces ignore them, so opacity 0 leaves only the fire.

`fire_distance` holds at the window's speed: `ground.cpp` turns it into a stretch per sweep, `deposit` stores that, and the sheet and its debris burn that many times slower. `trail_reach` then fades whatever a sudden faster drag leaves behind. `fire_size` slows the cooling of the gas, and the margins around window and trail grow with it.

Private textures store the top row first. The host reads the trail layer bottom row
first; `VIEW_POS` and `CLIP_POS` in `assemble_shaders.py` hold that conversion.

## Sources

`assemble_shaders.py` joins `common.glsl`, the surface libraries a stage needs and the
stage file, and adds only the macros that stage uses: a stage with a uniform block may not
contain preprocessor lines. `common.glsl` and `BurnMaps.hpp` share one integer hash and
one order of random draws, so the guest knows when the front reaches a scrap.

Every texture has a fixed size, about 50 MiB in total against the runtime's 128 MiB per
instance. Every instance allocates all of them, and the runtime cannot resize persistent
storage, so a texture sized from the capture would end an opening whose window changes size.

## Build and test

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target burn-v2-package shader-burn-v2-package-replay shader-burn-v2-ground-package-replay
manifest=build/generated-shaders/burn-v2/effect.json
for replay in shader-burn-v2-package-replay shader-burn-v2-ground-package-replay; do
  EGL_PLATFORM=surfaceless "build/$replay" "$manifest"
  EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true MESA_GLES_VERSION_OVERRIDE=3.0 \
    "build/$replay" "$manifest" --require-es30
done
```

The replays check behaviour, not looks: clean handover at both ends, interruption, sliding
opens, replay without advancing, footprint containment, healing and scope isolation.
