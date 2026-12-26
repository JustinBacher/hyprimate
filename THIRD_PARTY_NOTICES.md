# Third-party notices

These notices are separate from the license for Hyprimate's own code and
documentation. See [Credits](CREDITS.md) for research references and artwork
provenance. When distributing a prebuilt `hyprimate.so`, include `LICENSE`, `NOTICE`, this
file, and `CREDITS.md` with it. If you build against different dependency
versions, preserve the notices from the versions you used as well.

## MIT-licensed code

**[nlohmann/json](https://github.com/nlohmann/json)** is the header-only JSON
parser used by the shader package loader. Its implementation is compiled into
`hyprimate.so`. The [v3.12.0 license](https://github.com/nlohmann/json/blob/v3.12.0/LICENSE.MIT)
and the copyright notices in its C++ headers identify:

```text
Copyright (c) 2013-2025 Niels Lohmann <https://nlohmann.me>
Copyright (c) 2008-2009 Björn Hoehrmann <bjoern@hoehrmann.de>
Copyright (c) 2009 Florian Loitsch <https://florian.loitsch.com/>
Copyright (c) 2016-2021 Evan Nemerson <evan@nemerson.com>
Copyright (c) 2018 The Abseil Authors
```

**[Hash without Sine](https://www.shadertoy.com/view/4djSRW)** by David Hoskins
is the reference for the hash variants in Burn (including ground debris), Lava,
and Planet Hop. The [LYGIA reference](https://github.com/patriciogonzalezvivo/lygia/blob/main/generative/random.glsl)
and a [published port](https://gist.github.com/davidar/5f9677a0ccfbd63d7a8657ad9af3a856)
credit Hoskins and identify the original implementation as MIT. The exact path
by which the variants reached this project is not recorded.

```text
Copyright (c) 2014 David Hoskins
```

**[musl libc](https://musl.libc.org/)** v1.2.6 supplies the deterministic
`sin`, `cos`, `asin`, `exp`, `expm1`, `atan2`, `hypot`, and `pow`
implementations are fetched at configure time from the pinned release tarball (SHA-256 d585fd3b…0512a), with only project shims and the adapter kept in `third_party/musl-math`. They are compiled into the
first-party WebAssembly effect packages and the native test oracles. musl's
`COPYRIGHT` file is fetched with them, installed as `musl-COPYRIGHT` under `${CMAKE_INSTALL_DATADIR}/licenses/hyprimate`, and identifies:

```text
Copyright © 2005-2020 Rich Felker, et al.
```

The `exp`, `pow`, and their data tables carry an MIT notice from Arm:

```text
Copyright (c) 2018, Arm Limited.
```

The trigonometric, `asin`, `atan`, `atan2`, and `expm1` sources come from
FreeBSD msun. They carry this notice, which also permits use and distribution:

```text
Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.

Developed at SunSoft, a Sun Microsystems, Inc. business.
Permission to use, copy, modify, and distribute this
software is freely granted, provided that this notice
is preserved.
```

**[PicoSHA2](https://github.com/okdshin/PicoSHA2)** v1.0.1 provides SHA-256
for the optional GLES2 sidecar's shader cache. The sidecar install includes the
[upstream license](https://github.com/okdshin/PicoSHA2/blob/v1.0.1/LICENSE)
as `picosha2-LICENSE`.

```text
Copyright (C) 2017 okdshin
```

The following MIT terms apply to the notices above:

```text
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## glslang (multiple bundled notices)

The offline semantic validator (`hyprimate-validate`) statically links a pinned
build of **[glslang](https://github.com/KhronosGroup/glslang)** for GLSL ES
parse/link validation. glslang is **not** linked into the plugin release graph
(`hyprimate.so`); it is statically linked into the standalone package-author
tool and the optional `libhyprimate-gles2-compat.so` sidecar.
The pinned commit is
[e1b562a8bed273a02f30b59b66a5d499793cede5](https://github.com/KhronosGroup/glslang/commit/e1b562a8bed273a02f30b59b66a5d499793cede5)
(tagged as 16.6.0). Built static-only with binaries, tests, HLSL output and the
SPIRV-Tools optimizer disabled; SPIR-V generation is enabled for the offline
GLES 2.0 translator toolchain.

glslang is not covered by a single license. Upstream's
[`LICENSE.txt`](https://github.com/KhronosGroup/glslang/blob/e1b562a8bed273a02f30b59b66a5d499793cede5/LICENSE.txt)
states that glslang proper requires a number of licenses: the core of
glslang-proper minus the preprocessor is under 3-Clause BSD, and the same file
also bundles 2-Clause BSD and MIT notices (Copyright 2020 The Khronos Group
Inc.), the Apache License 2.0, and GPLv3 with the special Bison exception
(upstream notes Bison was removed and glslang can be built from the source
grammar without Bison files). The preprocessor carries additional notices,
including NVIDIA Corporation's 2002 license text and a Khronos Group
2014-2016 permission notice.

The full upstream `LICENSE.txt` is not reproduced here. It is staged verbatim
with the package SDK as `licenses/glslang-LICENSE` next to this file, and any
distribution of `hyprimate-validate` must carry that full file so all bundled
notices are preserved. The sidecar install carries the same verbatim upstream
notice as `glslang-LICENSE` in its license directory; that distribution must
include it as well.

## SPIRV-Cross (Apache 2.0)

The optional `libhyprimate-gles2-compat.so` sidecar statically links
[SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) pinned to tag
`vulkan-sdk-1.4.370.0`. It is **not** linked into `hyprimate.so`. The full
pinned `LICENSE` is staged verbatim as `spirv-cross-LICENSE` alongside the
glslang notice and must accompany the distributed sidecar.

## Hyprland SDK (BSD 3-Clause)

Hyprimate builds against the [Hyprland](https://github.com/hyprwm/Hyprland)
headers and runs inside the user's compositor. The compositor is not bundled.
The SDK notice below is from [Hyprland v0.57.2](https://github.com/hyprwm/Hyprland/blob/v0.57.2/LICENSE).

```text
BSD 3-Clause License

Copyright (c) 2022-2026, vaxerski
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## SLIBS GLES raster-compute reference (public domain)

`src/compute/SlibsBackend.cpp` adapts the raster-computation sequence in
[`gpgpu_gles.h`](https://github.com/yui0/slibs/blob/ce1a1bf1186d201fc600b1d34bbd1f9ef217b143/gpgpu_gles.h),
pinned to commit `ce1a1bf1186d201fc600b1d34bbd1f9ef217b143` of
[SLIBS](https://github.com/yui0/slibs). That file identifies its author and
copyright:

```text
Cat's eye
©2017-2023 Yuichiro Nakada
```

The pinned [SLIBS README's per-file license table](https://github.com/yui0/slibs/blob/ce1a1bf1186d201fc600b1d34bbd1f9ef217b143/README.md)
identifies `gpgpu_gles.h` as **public domain**. This designation is specific to
that file and is not an attribution of the repository's other licenses or of
Hyprimate's Apache 2.0 license to the original.

The corroborating [`gpgpu_glsl.h`](https://github.com/yui0/slibs/blob/ce1a1bf1186d201fc600b1d34bbd1f9ef217b143/gpgpu_glsl.h)
at that revision is also listed as **public domain**, and identifies
`©2017-2018 Yuichiro Nakada`. Its legacy `attribute`/`varying` and GLES unsized
RGBA path is a reference only, not a second compiled implementation.

The adaptation retains the upstream `gpu_make_texture` / `gpu_set_input` /
`gpu_set_output` / draw dataflow as a private typed MRT raster pass, but does
not copy the header. It replaces the vertex buffers with a vertex-ID fullscreen
triangle; compiles with Hyprimate's checked shared shader compiler; generates
ES 3.00 typed outputs; uses immutable typed field textures allocated by the
compute device; reuses one private FBO and VAO; checks output attachment
completeness; uses `CLAMP_TO_EDGE` and nearest sampling in the device's texture
setup; and scopes/restores the touched raster state. It does not use the
upstream assertions, `glGetError` checks, process exits, GLFW/GBM/EGL setup,
legacy single-color output, per-draw FBO allocation, CPU reads, or texture
transfer helpers. Shared typed transfer and format-availability probing are
implemented by the compute device, not this adaptation.

## Tracy profiler (BSD 3-Clause, opt-in development builds only)

[Tracy Profiler](https://github.com/wolfpld/tracy) v0.11.1, pinned to commit
[5d542dc09f3d9378d005092a4ad446bd405f819a](https://github.com/wolfpld/tracy/commit/5d542dc09f3d9378d005092a4ad446bd405f819a)
(the `v0.11.1` tag), is fetched by `cmake/HyprimateTracy.cmake` behind a
SHA256-checked source archive. It is only compiled into opt-in profiling
builds: `HYPRIMATE_TRACY=ON` (the default is OFF) is honored only in Debug or
RelWithDebInfo development configurations, and the option is ignored with a
warning for `Release` and `MinSizeRel` builds. Tracy source and definitions
never reach the release plugin `hyprimate.so`; when the feature is off or not
valid for the configuration, the `HYPRIMATE_TRACE` call-site macros expand to
no-ops and no Tracy target, include path, definition, or link interface is
added. Because `TracyClient.cpp` is compiled into the static libraries those
development builds link, any distribution of a Tracy-enabled binary must carry
the license notice below, taken verbatim from upstream's
[`LICENSE`](https://github.com/wolfpld/tracy/blob/5d542dc09f3d9378d005092a4ad446bd405f819a/LICENSE)
at the pinned commit:

```text
Tracy Profiler (https://github.com/wolfpld/tracy) is licensed under the
3-clause BSD license.

Copyright (c) 2017-2024, Bartosz Taudul <wolf@nereid.pl>
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in the
      documentation and/or other materials provided with the distribution.
    * Neither the name of the <organization> nor the
      names of its contributors may be used to endorse or promote products
      derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL <COPYRIGHT HOLDER> BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## Other system libraries and older builds

libpng, OpenGL ES/EGL, Lua, and the other shared libraries supplied by the host
or package manager are not bundled in `hyprimate.so`. See their own packages
for license notices.

The optional WASM CPU runtime links the [Wasmtime C API](https://github.com/bytecodealliance/wasmtime/tree/v51.0.0/crates/c-api).
Wasmtime 51 is distributed under the [Apache 2.0 license with the LLVM exception](https://github.com/bytecodealliance/wasmtime/blob/v51.0.0/LICENSE).
If distributing a build with the Wasmtime library, carry its SDK license and
the notices for the exact distribution you ship. No Wasmtime source or binary
is bundled in this repository.

Older builds of Cloth statically linked [Jolt Physics 5.6.0](https://github.com/jrouwe/JoltPhysics/tree/v5.6.0).
Jolt is not in current builds. Distributions of those older binaries should
include [Jolt's original MIT notice](https://github.com/jrouwe/JoltPhysics/blob/v5.6.0/LICENSE).
