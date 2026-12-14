# Cloth normalized Resize worker

This package supplies Cloth's default Resize path. It shares the Move guest
and solver. It acquires on translating Resize; a size-only change does not
start a new effect. A denied source leaves ordinary compositor presentation.

The v3 guest emits an extent-independent 57×57 grid, with front and back normal copies and sorted U16 triangle indices. The current capture's aspect ratio determines vertex lighting. Each owner-drawn pose carries a Cloth-owned checkpoint for the [Open/Close worker](../wasm-cloth-transition/). The solver retains ordered motion segments when the two-step job allowance is exhausted, rejecting excessive integration debt rather than discarding a reversal. The 128 million fuel value is a configured ceiling, **not a measurement**.

The normal build installs the bundle. To build just this package, run from the
repository root:

```sh
WASI_SDK_PATH=/opt/wasi-sdk cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target wasm-cloth-resize-package
```

Use `build/generated-shaders/wasm-cloth-resize/effect.json` to test without installing.
For a separate install-time override, see [staging first-party packages](../../docs/shaders.md#installed-first-party-packages).
When the host authorizes mapped blur,
the package uses the native window shape to submit coverage for its mesh.
The retained motion-to-Close bridge is limited to scale 1.
