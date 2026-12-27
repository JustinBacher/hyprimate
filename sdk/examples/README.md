# Hyprimate SDK Examples

Author-facing reference examples and shader-runtime feature fixtures for Hyprimate's shader/WASM package runtime and C++ compute API. Built-in shipping effects live in [`effects/`](../../effects/); standalone package authoring tools and ABI headers live in [`sdk/`](../).

## Shader & WASM packages (`sdk/examples/shaders/`)

- **[`worker/`](shaders/worker/README.md)**: Minimal `window_lifecycle` worker v1 starter package staged into the relocatable author SDK alongside `window-compute`, `compute-stencil`, and `compute-particles`. See [sdk/README.md](../README.md).
- **[`window-compute/`](shaders/window-compute/README.md)** (*Aperture*): Compact C WASM + portable 64×64 compute field Open reveal using `window_lifecycle` v1 and `gpu_update.run_parameter`. Also staged into the standalone package SDK.
- **[`claw/`](shaders/claw/effect.json)**: Full C++ WASM Close effect (`window_lifecycle` v1) that rips a closing window into 3D curling canvas shreds with procedural tear/fiber GLSL. Build via `cmake --build build --target shader-claw-package` (see [docs/shaders.md](../../docs/shaders.md)).
- **GLSL & compute examples**: `compute-particles`, `compute-stencil`, `depth`, `diffusion`, `environment-emitter`, `fade`, `motion`, `particles`, `private-blend`, `reactive-burn`, `reactive-water`, `refraction`, `wallpaper`, `workspace`, and `workspace-stack` (installed as `bundled:<name>` examples and used by the runtime/GLES2/compute test suites).

## Host C++ compute API (`sdk/examples/compute/`)

- **[`compute/main.cpp`](compute/main.cpp)**: Standalone C++ executable (`compute-example`) demonstrating the host `hyprimate::compute` lifecycle (EGL resolver, kernel preparation, ping-pong `FieldPair`, `KernelSet` batching, zero-readback texture sampling, and context-bound cleanup). See [docs/compute.md](../../docs/compute.md).
