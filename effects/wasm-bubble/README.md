# Bubble package

`bundled:wasm-bubble` supplies `window.style = "bubble"` for Open, translated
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

Normal builds generate and install the runtime bundle. For a locally staged
copy, run `WASI_SDK_PATH=/path/to/wasi-sdk bash effects/wasm-bubble/build.sh STAGE/wasm-bubble`
and configure `HYPRIMATE_STAGED_SHADER_DIR=STAGE`. The generated shaders use
the shared Bubble material and the build produces its RGBA16F film table.

`shader-bubble-lifecycle-replay` checks the window lifecycle against the
reference renderer. `bubble-wake-parity-tests` checks the screen renderer
offscreen; `shader-bubble-screen-replay` also checks its numerical oracle.
CMake builds `fuel-probe.wasm` and `screen-oracle.wasm` only with
`BUILD_TESTING=ON`. To build them by hand, pass a diagnostics output directory
as the second argument to `build.sh`. Neither probe is installed. See the [cutover record](../../../docs/unified-runtime.md#bubble-package-only-cutover)
for stock witnesses and their scope.
