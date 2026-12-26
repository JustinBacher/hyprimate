# Bubble package

`bundled:bubble` supplies `window.style = "bubble"` for Open, translated
Move, and fixed retained Close. The same package carries the window state
through interruptions. Independent Resize does not start Bubble. Missing,
denied, or failed effects leave ordinary compositor presentation. Existing
Bubble tuning applies; the old per-event `backend` switches are removed.

Open and Move can use an authorized live lower scene for refraction. Without
that input the window renders without a refracting backdrop. Interrupted Close
uses compositor-owned blur where authorized, or fades the film without a
backdrop. Close never reuses mapped refraction pixels. The Bubble screen-share
warning still applies to mapped refraction.

Source-free wake paint needs a separate capture-safe continuation grant. Stock
Hyprland cannot prove contributor privacy through retirement or exclude paint
from all capture paths, so the package leaves detached wakes off on stock.
The private fenced-host and offscreen controls exercise the wake without
granting permission to draw it on stock.

## Build and verify

Normal builds generate and install the runtime bundle. To build just the
package, run from the repository root:

```sh
cmake -S . -B build -DHYPRIMATE_COMPOSITORS=none
cmake --build build --target bubble-package
```

CMake finds or fetches the WASI SDK; pass `-DWASI_SDK_PATH=/path/to/wasi-sdk`
at configure time to select a local SDK. The package manifest, WASM, shaders,
and RGBA16F film table are in `build/generated-shaders/bubble/`. Use
its `effect.json` to select the local copy without installing it.

For the offscreen checks, reconfigure with tests enabled and build the replay
targets. With `BUILD_TESTING=ON`, `bubble-package` also builds
`fuel-probe.wasm` and `screen-oracle.wasm` in
`build/generated-shaders/bubble-probes/`. Neither probe is installed.

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target bubble-package shader-bubble-lifecycle-replay \
  bubble-wake-parity-tests shader-bubble-screen-replay shader-bubble-fuel-probe
ctest --test-dir build --output-on-failure \
  -R '^(shader-bubble-(lifecycle(-es30)?|screen)-replay|bubble-wake-parity(-es30)?-tests)$'
build/shader-bubble-fuel-probe build/generated-shaders/bubble-probes/fuel-probe.wasm
```

The lifecycle replay and wake tests verify reviewed golden PNGs, package bounds,
live lower-scene refraction, and CPU oracle (`Bubble` / `BubbleWake`) behavior;
the screen replay checks the numerical oracle. See the
[cutover record](../../docs/unified-runtime.md#bubble-package-only-cutover)
for stock witnesses and their scope.
