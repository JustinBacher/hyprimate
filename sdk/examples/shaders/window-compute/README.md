# Aperture: pre-paint WASM, compute and GLSL

Build and stage from the repository checkout with a WASI SDK:

```sh
WASI_SDK_PATH=/opt/wasi-sdk bash sdk/examples/shaders/window-compute/build.sh /tmp/aperture
```

Or build from a staged package SDK outside the repository:

```sh
WASI_SDK_PATH=/opt/wasi-sdk python3 /path/to/sdk/bin/build-package.py \
    /path/to/sdk/examples/shaders/window-compute /tmp/aperture --source aperture.c
/path/to/sdk/bin/hyprimate-validate /tmp/aperture/effect.json
```

Select `/tmp/aperture/effect.json` in `window.open.effect` and set
`window.open.effect_duration = 1200`. The distributable is the staged
package directory (`effect.json`, `aperture.wasm`, `advance.glsl`,
`reveal.frag`), not the WASI SDK or the Hyprimate source tree.

The guest places the opening window at its approved goal and stages
three parameter values. One portable kernel advances an initially
zero, 64×64 `uvec2` ping-pong field. It retains both cell coverage and a
seeded edge offset. The fragment shader samples that field directly and
modulates the premultiplied window image. There is no CPU field copy
or readback. Only a successful owned draw advances the GPU field;
capture replay samples the committed field, without invoking the guest
or stepping the kernel. The GLES backend is selected by Hyprimate.

See [the pre-paint ABI](../../../../docs/wasm-effects.md#window-pre-paint-profile-v1)
and [portable compute](../../../../docs/compute.md).
