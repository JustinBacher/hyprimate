# Minimal Window Worker Starter (`worker`)

A minimal `window_lifecycle` worker v1 package that receives move-event jobs in C (`simulation.c`), reports capture-sized pose bounds, stages a fullscreen triangle vertex buffer, and samples the source window unchanged via a shared GLSL helper (`common.glsl`).

Use this directory as a starting skeleton for custom worker-driven window effects.

## Build and validate with the package SDK

Copy this directory to a working location, then compile and validate it outside the Hyprimate source tree:

```sh
cp -r /path/to/sdk/examples/shaders/worker /tmp/my-worker-src
WASI_SDK_PATH=/opt/wasi-sdk python3 /path/to/sdk/bin/build-package.py \
    /tmp/my-worker-src /tmp/my-worker --source simulation.c
/path/to/sdk/bin/hyprimate-validate /tmp/my-worker/effect.json
```

Point a Hyprland `window.movement.effect` entry at `/tmp/my-worker/effect.json` to test it in a compositor.

See `docs/wasm-effects.md` and `include/hyprimate_window_worker_v1.h` (or `include/hyprimate_window_worker_v3.h` for v3 handoff/publication) for the full ABI reference.
