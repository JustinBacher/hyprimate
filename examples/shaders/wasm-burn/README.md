# Burn window-local Open and Close

This opt-in WASM lifecycle package renders the window-local native Burn material.
The native renderer remains selectable and is the reference. It uses the shared
`BurnSimulation` and native material, including the close sheet grid, curled
flakes, particles, depth testing, and premultiplied client texture. Open settles
the host fade only after an accepted mapped projection; Close runs until both the
sheet and debris have disappeared. At that point it completes rather than
presenting the original flat window.

This is not full native Burn: detached wallpaper rim, ground scorch, ground
debris, Move and Resize are excluded. No scene, wallpaper or output lease is
acquired. Close requires the host's authorized fixed, unblurred source crop;
blurred, recentered and other unavailable producer/crop modes fail closed.
Only stationary integral captures at scale 1 are supported. A retained
Open-to-Close transition is accepted only when its latest positive Open history
was committed, and capture, screen and placement remain unchanged; other
retained transitions and motion are rejected. If the native close bounds are
entirely offscreen, a transparent one-pixel pose keeps the solver running until
its real terminal state.

Build with `WASI_SDK_PATH=/path/to/wasi-sdk ./examples/shaders/wasm-burn/build.sh
/path/to/staging/wasm-burn`. Select the staged `effect.json` for window Open
and/or Close using the ordinary shader package configuration. Shared options
match native Burn; `consume` is 0 for curl (the default) or 1 for consume, and
`debris_direction` is 0 natural, 1 fall, 2 rise or 3 wind. Duration comes from
the selected window animation duration.
The source shader is staged directly from the native material, so rebuild after
changing that material. No generated WASM or generated fragment is checked in.

For same-driver qualification, build `shader-burn-package-replay` with WASM
support enabled and run it against the staged `effect.json`, once on the target
GLES driver and once with an actual Mesa GLES 3.0 context, for example:

```
EGL_PLATFORM=surfaceless ./build/shader-burn-package-replay /path/to/staging/wasm-burn/effect.json
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true MESA_GLES_VERSION_OVERRIDE=3.0 ./build/shader-burn-package-replay /path/to/staging/wasm-burn/effect.json --require-es30
```

The replay compares phase-matched private RGBA output to `CBurnMaterial` using an
asymmetric translucent client. A larger high-density fixture exercises aged
flakes, subdivided curl fragments and post-sheet debris for consume and curl in
every direction; the default-density small crop cannot emit flakes. It also covers
native state bounds, retained positive-history Open-to-Close, uncommitted and
zero-history rejection, fixed-placement rejection, offscreen
completion and exact terminal transparency. It also checks committed replay
does not run the guest or upload again. Both NVIDIA GLES 3.2 and actual Mesa
GLES 3.0 passed: 140 phase-matched Open and 928 Close frames per context.

```sh
python tests/nested/window_open_lifecycle_evidence.py /tmp/burn-local-live \
  --plugin build/hyprimate.so --render-node /dev/dri/renderD128 \
  --style burn --burn-close --manifest /path/to/staging/wasm-burn/effect.json
```

The [private NVIDIA Close run](/var/tmp/hyprimate-burn-construction-final.r5cnrR/burn-close/observations.json)
verified isolated crops, fresh curl and consume, and an interrupted package
Open. The three owning closes erased exactly to the background; the protected
control had zero package draws and no source copy. These are lifecycle
witnesses, not phase-matched screenshots or proof of detached ground parity.
