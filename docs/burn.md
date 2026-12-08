# Burn

> [!NOTE]
> Burn is a work in progress. Its behavior and settings may change.

Select the material with `hl.config({plugin={hyprimate={window={style="burn"}}}})`. Opening, movement and closing respect the existing `window.open.enabled`, `window.movement.enabled` and `window.close.enabled` switches. The generated [configuration reference](configuration.md#burn) lists the ranges, units and defaults.

For example, to burn the window in place but carry debris toward the upper right:

```lua
hl.config({ plugin = { hyprimate = { window = {
    style = "burn",
    options = { burn = { wind_direction = 315, wind_strength = 240 } },
    close = { options = { burn = {
        closing_style = "consume", debris_direction = "wind", duration = 1600,
    } } },
} } } })
```

`duration` controls burn speed in milliseconds; `0` skips the plugin transition. `curl` bends the sheet locally at the front instead of contracting the entire window. Wind acts on detached material, not the location at which the sheet ignites. Wallpaper recovery has its own clock: `scorch_lifetime` is the cooling period, `healing_duration` is the subsequent restoration time. Neither setting prolongs the client's lifetime.

## Portable package

The opt-in [Burn package](../examples/shaders/wasm-burn/) is separate from the native `burn` style described below. Open has a warm rim around the advancing edge. After an eligible close, its continuation composes textured char and procedural embers and debris in a post-wallpaper layer on the current output. The char takes its print from the original wallpaper when the host authorizes that source (an unobscured stock image, or a configured `wallpaper.source_namespace`) and from a neutral grey otherwise; it never samples lower-scene pixels. Its optional `scorch_opacity` controls a temporary window-local soot veil and defaults to `0` (disabled); it does not create persistent wallpaper damage. The continuation is not native-equivalent wallpaper damage or detached debris.

On stock Hyprland, an eligible unprotected close can leave an aftermath after the window is destroyed. The host checks the owner's live privacy rule and records its final state at destruction; protection or an unknown state denies or revokes the effect. Lock, output and workspace changes, incompatible geometry or producer changes can retire it. Cross-output footprints are denied. When the explicitly selected package is rejected or cannot run on a protected or unsupported route, no built-in animation is substituted; the normal compositor surface or close fade remains.

The aftermath shares an output/workspace effect with other contributing windows. Unrelated window movement or departure does not erase a sealed aftermath, though the shared effect settles only when the other windows stop contributing.

The aftermath is ordinary composited output content: an output screencopy such as `grim` includes it for an unprotected owner. Separate capture or snapshot re-render passes do not draw it. It only draws on the normal unlocked output route without zoom.

The private `tests/nested/burn_package_evidence.py` harness offers `--blur` and `--mode` selectors and the phases `close`, `aftermath-concurrent`, `aftermath-lock`, `owner-revocation` and `cross-output`.

In the latest matched stock Hyprland run with blur and shadows off, the package opened faster at the median and closed faster at both measured wall-time percentiles. The Open p95 and the aftermath were slower. These render-callback measurements do not establish overall performance parity or GPU speed. The new rim and scorch are closer to native, but the package does not retain the wallpaper print. See the [closeout plan](migration/liquid-burn-construction-closeouts.md#subsequent-burn-optimization-stage) for timings, visuals and reproduction.

Blurred mapped Open, Move and Resize remain unsupported for Burn and Construction; Construction mapped blur remains unestablished.

The package selects `native_unwarped` Close blur: the host draws its native, unwarped pre-blur rectangle as a component of the package presentation, rather than a blur shaped by the animated package. This is not a fallback to built-in Burn. The existing host does not support the mapped blur required for package Open; blurred mapped Move and Resize cannot begin either.

## Where the material comes from

Burn samples the compositor's live window image on opening and its retained fadeout image on closing. A detached flake carries source coordinates from that image; the client need not remain mapped. Local bends use a depth-tested mesh, not a simulated rigid sheet. The intact foreground and cooler print come from the same texture.

The wallpaper pass samples the rendered background before other windows, not the wallpaper file or a screenshot of the desktop. It combines a per-pixel opening rim with a 96×64 heat and damage field per affected output/workspace. Returning to a workspace shows its damage at its current age. Pinned damage belongs to the output. At most eight such fields are resident; a saturated budget drops new damage rather than evicting a still-visible trail.

During movement, only the receding edges tear paper away. The field records the area they uncover, including the strip between two widely spaced drag samples. On the surviving paper you see the original print through singed fibers, charcoal and curled lips. A hole shows a shaded matte backing, not the contents of a lower window. Healing shrinks holes and closes cracks before the last discoloration clears.

Falling pieces sample the current wallpaper at their tear sites; the plugin does not keep a texture per flake. Some pieces cling to the trailing edge before they tumble away. Both the damage and debris are drawn **under** windows. The shared Burn `fragment_density`, `ember_density`, wind and gravity settings apply; `window.movement.options.burn.smoke_density` controls only smoke from freshly damaged wallpaper (default `0.22`). Set it and `window.options.burn.ember_density` to `0` to see just the paper.

This is an OpenGL effect. Fullscreen clients follow the framework's existing native path. If Hyprland cannot supply a compatible fadeout (including a fadeout that requires backdrop blur), Burn does not take ownership. Detached closing material is clipped to its originating output. The overlay does not reconstruct covered wallpaper from window pixels.

## Inspect on a private desktop

Build the plugin against the installed Hyprland, then run:

```sh
cmake -S . -B build -G Ninja -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure -R burn
/usr/bin/python tests/nested/burn_evidence.py build/burn-review --record
```

Use a new output directory for each run. The harness starts a private virtual KWin on its own D-Bus session with nested Hyprland, loads `build/hyprimate.so` only there, paints a labelled contour-map background, and maps real GTK clients with printed text and graphics. It needs `dbus-run-session`, KWin, Hyprland, `hyprctl`, `wayland-info`, `grim`, GTK 3, gtk-layer-shell, PyGObject, pycairo and Pillow. `--record` also needs `wf-recorder`; omit it for PNGs only. The matrix saves the full output at intermediate and settled stages without changing the active compositor.

If Aquamarine cannot allocate the second virtual output on your driver, add `--single-output`. The harness still checks workspace isolation, but omits the second-monitor comparison and records `other_output: null` in the manifest.

- Compare `*-open.png` with `*-native.png`: the same print should appear first at the center, framed by burned **wallpaper**, and fit the native geometry when settled.
- Inspect the area behind the moving window in `*-trail.png`, then the same area in the close and healed frames. A fresh scorch should retain map contours and labels. Changing workspace must not move it onto another workspace or monitor.
- The `movement-*.png` sequence isolates paper with smoke and embers disabled. Compare the same printed corridor in `movement-diagonal`, `movement-repairing`, `movement-reheated`, and `movement-stopped`. `movement-samples.json` records the probe regions, window rectangles, and compositor RSS during repeated moves. Recording cadence is screencopy frame spacing, not GPU render time.
- Compare `consume-fall-close-mid.png` and `curl-natural-close-mid.png` at native resolution. Look for desaturated but readable print, changes in the silhouette of the surviving sheet, and detached pieces moving separately from the fire front. Use the recording to evaluate flutter, not just a still.
- `measurements.json` compares settled/native, exposed trail/native wallpaper, other workspace/output, healed and post-unload images. A native endpoint match alone does not validate an animation.

For interactive inspection from a running graphical session, `tests/nested/run.sh --no-build --style burn` starts the project's disposable nested compositor. Use Alt+Space to float a window, Alt+drag to move it, and Alt+C to close it before its trail cools.
