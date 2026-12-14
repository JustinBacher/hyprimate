# Burn window material and scoped ground continuation

This bundled WASM package is the only production renderer for `window.style = "burn"`.
It shares `BurnSimulation` and the material with the native replay reference, including the close sheet grid, curled
flakes, particles, depth testing, and premultiplied client texture. Open settles
the host fade only after an accepted mapped projection; Close runs until both the
sheet and debris have disappeared. At that point it completes rather than
presenting the original flat window.

Open, Move and Resize opt into the generic adapter's synchronous Shape-source
mapped blur path. The adapter prepares the native Shape coverage, private color
and matte as one transaction; mapped admission rejects workers, normalized
profiles and non-Shape blur sources. The matte represents surviving material
coverage independently of client alpha and excludes source-free rim, soot and
diagnostic ground/visual emissions. Move and Resize do not start a Burn
open/close animation; they deliver approved geometry samples to the scoped
ground effect.

Open and Close accept fixed captures whose edges align to device pixels. The
Close blur pass remains native-unwarped, separate from the retained source.
Fixed Close can sample an authorized partial crop; it never reads outside the
isolated snapshot. Unavailable crop or placement modes leave ordinary
compositor presentation. Retained Open-to-Close requires a committed positive
Open step and unchanged capture, output scale and placement. A fully offscreen
tail can advance to completion without exposing a window image.

## Build

A normal build and install stages the bundle. For the standalone package or
offscreen replay, run from the repository root:

```sh
cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target wasm-burn-package
```

CMake finds or fetches the WASI SDK; pass `-DWASI_SDK_PATH=/path/to/wasi-sdk`
at configure time to select a local SDK. Use
`build/generated-shaders/wasm-burn/effect.json` as an explicit window effect
without installing the bundle. `consume` is 0 for curl and 1 for consume;
`debris_direction` is 0 natural, 1 fall, 2 rise or 3 wind.
The default bundle takes these settings and durations from the existing Burn
options. Remove any `options.burn.backend` setting. The material and WASM
assets are generated from checked-in sources.

## Diagnostic continuation

The diagnostic continuation consumes host-approved bounded value records in
order and uses the native `CBurnGround` grid and movement solver. Its Store is
output-scoped, so random consumption is isolated per output; native's single
global inter-output random stream is intentionally not reproduced by passing
hidden or protected events across output boundaries. Source-free field pixels
are an oracle, not a wallpaper substitute or permission to sample a
framebuffer.

To reproduce effects that depend on the fully composed background, a generic
post-wallpaper lease would have to be issued only at the actual
post-background-roots/fadeouts, pre-Bottom stage for an authorized normal
submission. It binds output incarnation, submission/exclusion epoch, physical
target/color attachment, GLES context/owner, source protection and destination
eligibility; it provides an output-local physical crop, logical-to-crop UV
origin and two basis vectors (including output transform and scale), color
format/orientation, valid bounds and filter-tap padding. The crop covers the
draw footprint, warp/fold taps and all paper-flake birth-sample positions,
including bilinear taps. Its damage provenance must cover every background root
and fadeout used, including animated sources, and stale backing must be refreshed
before use. The host revalidates source and destination at synchronous use;
the guest may neither retain nor export the borrowed image or its handles.
Missing identity, protection, repair/fence or source coverage denies the lease.
This is separate from source-free rendering and is not `currentFB`, an original
wallpaper file, or an unrestricted whole-screen capture.

The host must route the union of approved old/new capture sweeps to all eligible
destination outputs, map each destination to its own authorized scope, preserve
a stable owner across Move/Resize, and deliver initial/terminal retained Close
and Open events after validation. Hidden scopes need independent clocks and
may not leak records across trust partitions. Revoke/lock/export, output changes
and terminal healing require old-footprint repair through accepted clean
composition; a private field draw does not certify that repair.
`burn-ground-routed-tests` exercises routed native state without a compositor.
`shader-burn-ground-package-replay` matched RGBA8 field channels, opening
order and debris against the native solver on NVIDIA GLES 3.2 and actual
Mesa GLES 3.0. It includes diagonal Move and Resize across two separately
seeded output Stores, interruption, and terminal healing. The diagnostic
atlas checks ordered opening and debris values; it does not render their
native material or prove sampled parity. The linked guest was 157,295 bytes,
below the 512 KiB module limit.
`burn-material-tests` separately exercises the native ground shader and flake
material with synthetic private textures, including opening over scorch,
surviving print and flake birth UVs. It does not test an authorized compositor
lease or package material parity.


## Same-driver qualification

Enable tests and run the material and ground replays against the staged
manifest on the target GLES driver and on software Mesa with an exact GLES
3.0 context:

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target wasm-burn-package shader-burn-package-replay shader-burn-ground-package-replay
manifest=build/generated-shaders/wasm-burn/effect.json
for replay in shader-burn-package-replay shader-burn-ground-package-replay; do
  EGL_PLATFORM=surfaceless "build/$replay" "$manifest"
  EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true MESA_GLES_VERSION_OVERRIDE=3.0 \
    "build/$replay" "$manifest" --require-es30
done
```

The replay compares phase-matched private RGBA output to `CBurnMaterial` using an
asymmetric translucent client. A larger high-density fixture exercises aged
flakes, subdivided curl fragments and post-sheet debris for consume and curl in
every direction; the default-density small crop cannot emit flakes. It also covers
retained Open-to-Close, uncommitted and zero-history rejection, scaled
device-aligned captures, partial-crop material inputs, and exact terminal
transparency. Committed replay must not run the guest or upload again. These
private textures are not evidence of compositor capture or mirror exclusion.

For the nested Close witness, configure for Hyprland instead of the
compositor-free build above. The harness defaults to the active compositor's
render device; use `--render-node` only to select a device explicitly for
headless or CI runs.

```sh
cmake -S . -B build -DHYPRIMATE_COMPOSITORS=hyprland
cmake --build build --target hyprimate
python tests/nested/window_open_lifecycle_evidence.py /tmp/burn-local-live \
  --plugin build/hyprimate.so --style burn --close \
  --manifest build/generated-shaders/wasm-burn/effect.json
```

The [private hardware-backed Close run](/var/tmp/hyprimate-burn-construction-final.r5cnrR/burn-close/observations.json)
verified isolated crops, fresh curl and consume, and an interrupted package
Open. The three owning closes erased exactly to the background; the protected
control had zero package draws and no source copy. These are lifecycle
witnesses, not phase-matched screenshots or proof of detached ground parity.
