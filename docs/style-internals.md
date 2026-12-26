# Built-in Style Internals & Qualification Notes

Developer-only architecture, capture-safety, art-reproduction, and private test-harness notes for work-in-progress and experimental styles. User-facing guides and configuration tables live in the [GitHub Wiki](https://github.com/JustinBacher/hyprimate/wiki).

---

## Burn: Portable Package & Private Desktop Review

### Bundled package (`effects/burn`)

The bundled [`effects/burn/`](../effects/burn/) package implements the `burn` style (production native Burn was retired; see [ADR 0004](adr/0004-package-only-runtime.md)). Open has a warm rim around the advancing edge. After an eligible close, its continuation composes textured char and procedural embers and debris in a post-wallpaper layer on the current output. The char takes its print from the original wallpaper when the host authorizes that source (an unobscured stock image, or a configured `wallpaper.source_namespace`) and from a neutral grey otherwise; it never samples lower-scene pixels. Its optional `scorch_opacity` controls a temporary window-local soot veil and defaults to `0` (disabled); it does not create persistent wallpaper damage.

On stock Hyprland, an eligible unprotected close can leave an aftermath after the window is destroyed. The host checks the owner's live privacy rule and records its final state at destruction; protection or an unknown state denies or revokes the effect. Lock, output and workspace changes, incompatible geometry or producer changes can retire it. Cross-output footprints are denied. When the explicitly selected package is rejected or cannot run on a protected or unsupported route, no built-in animation is substituted; the normal compositor surface or close fade remains.

The aftermath shares an output/workspace effect with other contributing windows, compositing as ordinary output content (included in `grim` for an unprotected owner, omitted on separate capture/snapshot passes, and drawn only on the normal unlocked output route without zoom). Blurred mapped Open, Move, and Resize remain unsupported for Burn; the package selects `native_unwarped` Close blur. See [unified-runtime.md](unified-runtime.md#burn-package-only-cutover) for the cutover record and timings.

The private `tests/nested/burn_package_evidence.py` harness offers `--blur` and `--mode` selectors and the phases `close`, `aftermath-concurrent`, `aftermath-lock`, `owner-revocation`, and `cross-output`.

### Native Burn material & wallpaper pass

Burn samples the compositor's live window image on opening and its retained fadeout image on closing. Detached flakes carry source coordinates from that image; local bends use a depth-tested mesh. The wallpaper pass samples the rendered background before other windows and combines a per-pixel opening rim with a 96×64 heat/damage field per affected output/workspace (at most eight fields resident; saturation drops new damage rather than evicting a visible trail).

### Private desktop inspection

```sh
cmake -S . -B build -G Ninja -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure -R burn
/usr/bin/python tests/nested/burn_evidence.py build/burn-review --record
```

Use a new output directory per run (add `--single-output` if Aquamarine cannot allocate a second virtual output). For interactive inspection, `tests/nested/run.sh --no-build --style burn` starts a disposable nested compositor.

---

## Construction: Art, Blur & Private Review

### Construction art and reproduction

`src/window/construction/art/construction.svg` is original vector artwork authored for Hyprimate. `ConstructionArt.hpp` specifies the part anchors in 64-texel cell coordinates. The 512×256 atlas contains 24 painted cells (524,288 bytes decoded RGBA, premultiplied at upload). No fonts, external images, asset downloads, or rasterizer are required for normal builds.

To regenerate the committed PNG (authoring only, exported with `resvg 0.49.0`):

```sh
resvg src/window/construction/art/construction.svg src/window/construction/art/construction.png
```

The package build premultiplies the PNG into `atlas.png` via `effects/construction/atlas.cpp`.

### Internal models & blur integration

| Model | What the model publishes |
| --- | --- |
| `IntactTransport` | One posed window and either its carrying crew or the crane with two corner cables. |
| `PieceRelocation` | Source regions of the current window, their destinations, and the workers carrying them. |
| `EdgeStretch` | The authoritative resize rectangle, with workers pushing or pulling its edges. |
| `RegionalClose` | A connected deformation of the faces visible when closing began, using Hyprland's retained close image under existing fadeout identity and draw guards. |

Construction keeps compositor blur enabled during opening, movement, resize, and closing by warping the native blur matte through the same client geometry (without crew artwork or shadows) and never recording a matte draw as a client publication. Opening also tracks animated shadow extents.

### Private review harnesses

The current witnesses use the bundled Construction package on a private compositor. Pass the plugin from a build with its bundled packages installed; use `--render-node` to select the private compositor GPU.

```sh
python3 tests/nested/construction_evidence.py /tmp/construction-proof --plugin <abs-hyprimate.so>
python3 tests/nested/construction_carry_evidence.py /tmp/construction-carry-proof --plugin <abs-hyprimate.so>
# Build with HYPRIMATE_DIAGNOSTICS=ON for paired blur receipts.
python3 tests/nested/construction_blur_evidence.py /tmp/construction-blur-proof --plugin <abs-hyprimate.so>
```

---

## Planet Hop: Capture Safety & Renderer Profiling

### Capture and safety

Planet Hop follows Hyprland's normal monitor-scene render order: a background-layer capture supplies the wallpaper while bottom shell, windows, and top shell have independent coverage. Inactive worlds use GPU thumbnails (at most one inactive workspace captured per output frame, capped at two million texels per journey and released on completion).

`overlay_mode = "hud"` draws the live shell once in screen coordinates with Hyprland's own alpha and blur. Locked sessions, `no_screen_share` content, output changes, unsupported capture stages, and framebuffer allocation failures yield to native presentation and discard affected preview sets. Queued frames revalidate their turn and capture authorization before presentation.

### Planet Hop package inspection

```sh
cmake --build build --target planet-package-tests
EGL_PLATFORM=surfaceless build/planet-package-tests effects/planet-hop/effect.json
EGL_PLATFORM=surfaceless build/planet-package-tests effects/planet-hop/effect.json --focused-geometry
EGL_PLATFORM=surfaceless build/planet-package-tests effects/planet-hop/effect.json --settings
```

Validates focused and wide Planet Hop packages (including live-layers HUD, floating windows, inactive-world inventory previews, depth PNG loading, effect toggles, reversal handoff, and GL unpack-state preservation) against reviewed golden reference images.

---

## Lava: Capture & Renderer Inspection

### Capture behavior

`burn_up` captures the scene before and after the app-window pass together with overlying layer coverage. While any special workspace is visible or animating (or its dimming/blur is active), Lava stays native on all outputs. Cursor, lock screens, `no_screen_share` content, and unsupported capture paths remain under native compositor control.

### Inspecting the package tests

```sh
cmake --build build --target lava-package-tests
EGL_PLATFORM=surfaceless build/lava-package-tests effects/lava/melt.json effects/lava/burn-up.json
EGL_PLATFORM=surfaceless build/lava-package-tests effects/lava/melt.json effects/lava/burn-up.json --context-recreate
```

Uses two synthetic desktops (not a live compositor session) to verify golden reference frames, endpoints, material variants, direction/retrace, parameter controls, aspect ratios, GL state restoration, and unshared context recreation.
