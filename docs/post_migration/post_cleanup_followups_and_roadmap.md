# Post-Cleanup Follow-Ups, Library Decisions, and GLES 2.0–3.1 Roadmap

- **Date:** 2026-12-15
- **Baseline commit:** `5a3a6a0` (203 commits after the 2026-12-13 [architectural_audit_report.md](architectural_audit_report.md))
- **Waived items:** `L-05` (stock workspace atomic suppression) is explicitly waived and excluded from this plan.

---

## 1. Priority 0 — Fix Immediately (Regression & Working-Tree Hygiene)

### P0-1. Fix every-frame `/proc/self/statm` syscall regression in `LiveProfiler::sample_memory()`
- **Location:** `src/perf/LiveProfiler.cpp:988-994` (invoked every presented frame from `src/compositors/hyprland/perf/RuntimeProfiler.cpp:133`).
- **Problem:** Moving `process_memory()` outside `mutex` placed it **before** the `MEMORY_INTERVAL` (250 ms) gate:
  ```cpp
  void sample_memory(std::uint64_t id) noexcept {
      if (!enabled()) return;
      const auto stamp = now();
      const auto sampled = process_memory();
      std::lock_guard lock(mutex);
      if (!enabled() || !state || stamp - state->memory_time < MEMORY_INTERVAL) return;
  ```
  While profiling is enabled, the compositor render thread opens, reads, parses, and closes `/proc/self/statm` plus calls `sysconf(_SC_PAGESIZE)` at 60–240 Hz and discards ~96–99% of reads, perturbing the frame timings being measured.
- **Action:**
  1. Track the last sample timestamp in a `std::atomic<std::uint64_t>` (reset to `0` on `start()`/`reset()`) and return early *before* `process_memory()` when `stamp - last_memory_time.load(std::memory_order_relaxed) < MEMORY_INTERVAL` (keeping the authoritative check under `mutex` as well).
  2. Update the stale doc comment on `ReportScratch` (`src/perf/LiveProfiler.cpp:314-322`) to reflect that `report()` constructs `ReportScratch` per call (`src/perf/LiveProfiler.cpp:1063`) rather than pinning persistent thread-local storage.
- **Done when:** Profiler unit tests verify `process_memory()` is not invoked more than once per `MEMORY_INTERVAL` during rapid `sample_memory()` calls, and existing `test_live_profiler.py` / profiler tests pass.

### P0-2. Delete dead `attempt_teardown_step` helper in `PluginRuntime.cpp`
- **Location:** `src/compositors/hyprland/PluginRuntime.cpp:63-72`.
- **Problem:** `attempt_teardown_step` has 0 callers after commit `5a3a6a0` replaced it with `attempt()` (`src/compositors/hyprland/PluginRuntime.cpp:324-337`).
- **Action:** Delete lines 63–72.
- **Done when:** Clean compile with `-Wunused-function` produces zero warnings in `PluginRuntime.cpp`.

### P0-3. Remove stray `.orig` patch artifacts and refresh stale `build/` outputs
- **Locations:**
  - `src/workspace/planet_hop/PlanetDepth.cpp.orig`
  - `src/workspace/planet_hop/PlanetPackage.cpp.orig`
  - `src/workspace/planet_hop/tests/PlanetDepthIoTests.cpp.orig`
- **Action:** Delete the three untracked `.orig` files and run a fresh build + full CTest / symbol-audit pass so local `build/` outputs match `HEAD`.

---

## 2. Priority 1 — Structural & Compile-Time Hygiene (Incremental)

These are not runtime bugs, so tackle them opportunistically or in focused cleanup PRs.

### P1-1. Move non-template implementations out of private mega-headers
Extracting helper types into header-only files kept logic modular, but widened transitive header LOC parsed by multiple TUs:

| Header hub | Current header size / fan-out | Recommended action |
|---|---|---|
| `src/compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp` + `WorkspacePreviewService.hpp` (345L) + `WorkspaceCaptureBank.hpp` (265L) + `WorkspaceSafetyOracle.hpp` (113L) + `WorkspaceRenderOutputState.hpp` (111L) | 703L hub pulling 11.2k–11.9k transitive local header LOC (77–81 headers) into 8 workspace files | Move non-template method bodies of `WorkspacePreviewService`, `WorkspaceCaptureBank`, `WorkspaceSafetyOracle`, and `WorkspaceRenderOutputState` into `.cpp` TUs and forward-declare where possible. |
| `src/shader/GlesRuntimePrivate.hpp` | 1,234L (nearly doubled from 696L), parsed by 5 `Gles*.cpp` TUs | Move the ~210L of inline `ContinuationState` methods (`L683-L867`) and large helper bodies out-of-line into a `.cpp` TU. |
| `src/compositors/hyprland/window/ContinuationObservationRegistry.hpp` (861L) + `ContinuationLayerPool.hpp` (361L) | Included via `HyprContinuationOutputImpl.hpp` (338L) into both continuation TUs (~9.2k–9.7k hdr-LOC) | Move non-template methods of `ContinuationObservationRegistry` and `ContinuationLayerPool` into `.cpp` files (keeping only `StableStore<T, N>` in header). |

### P1-2. Prune dead `CWindowAnimations` style probes and simplify `.tpp` glue
- **Context:** Production now instantiates a single style in a single TU (`ProductionStyles = StyleList<SShaderModule>` in `src/compositors/hyprland/window/HyprWindowAnimations.hpp:13`, instantiated in `HyprWindowAnimations.cpp`), and 12 compiled `Window*.cpp` controllers exist in `hyprimate-core`.
- **Remaining debt:** `src/window/WindowAnimations*.tpp` still spans 4,337 lines with **98 `if constexpr (requires ...)` probes** across 56 `Style::` symbols and heavy `std::function_ref` callback-struct wiring (e.g., `NativeWarp::FinishHooks` at `src/window/WindowAnimationsMapped.tpp:77-102`).
- **Specific dead-in-production probes (8 symbols not implemented on `SShaderModule` / `SPackageWindowBackend`, used only by legacy fake styles in `tests/WindowAnimationsTests.cpp`):**
  - `MAP_TRANSLATED_RESIZE_TO_MOVE`
  - `NATIVE_PROTECTED_MAPPED`
  - `accepts_close_crop`
  - `invalidate_mapped_publication`
  - `mapped_native_publication`
  - `moves`
  - `prepare_continuation`
  - `warm`
- **Action:** Retire unused legacy fake-style contracts in `tests/WindowAnimationsTests.cpp` and remove those 8 dead probes from `WindowAnimations*.tpp` so the orchestrator contract matches what production actually supports.

### P1-3. Decompose `CHyprFenceContinuationOutput::Fence::event()`
- **Location:** `src/compositors/hyprland/window/HyprContinuationOutput.cpp:226` (762 lines).
- **Action:** Split per-event-kind handlers (`begin`, `compose`, `commit`, `present`, `revoke`, etc.) into private helper methods so each state transition is readable in isolation.

### P1-4. Add a tiny internal `ScopeExit` helper
- **Action:** Add a ~25-line header-only `hyprimate::ScopeExit` in `src/shared/` to replace the ~15 one-off RAII cleanup structs (`ScratchGuard`, `BorrowGuard`, `Release`, `ClearContinuation`, `HeldSlot`, `WasmNameGuard`, etc.) without introducing an external dependency (`GSL` / `Boost.Scope`).

---

## 3. Priority 2 — High-ROI Tooling & Third-Party Libraries

### Adopted / Recommended Additions

1. **`Tracy` (dev/benchmark opt-in only — NEVER linked into release `hyprimate.so`)**
   - **Purpose:** Nanosecond cross-thread timeline correlating Hyprland's main render thread, `WindowWorkerPool` Wasmtime lanes, lock waits, and GPU queries (complementing `LiveProfiler`, which stays for headless JSON CI gates).
   - **Constraint:** Strictly behind a `BUILD_TESTING`/dev CMake toggle so Tracy's background threads/sockets never ship in a reloadable compositor `.so`.

2. **Pinned musl libm subset (MIT) inside first-party WASM guests + native oracles** (replaces the original CORE-MATH plan)
   - **Purpose:** Remove `hyprimate_math_v1` host crossings from first-party solvers with transcendentals that are bit-identical across `wasm32-wasi` and native oracles.
   - **Outcome:** `third_party/musl-math` vendors unmodified musl v1.2.6 sources for `sin`, `cos`, `asin`, `exp`, `expm1`, `atan2`, `hypot`, and `pow`, built with `hm_` prefixes, no FMA, and `-ffp-contract=off` on both targets. CORE-MATH was dropped because its fuel cost exhausted the Paper and Swarm budgets. musl still costs 106–350 fuel per call against 33–53 for host imports, so Swarm's per-frame catch-up cap went from 30 to 20 fixed steps to keep its densest tick inside `FuelPerTick`. `hyprimate_math_v1` stays for ABI v1 third-party guests.

3. **`libFuzzer` CI harnesses (test/CI only, zero production footprint)**
   - **Targets:** The four untrusted-input boundaries:
     - `src/shader/Package.cpp` (manifest JSON + limits + path rules)
     - `src/shader/PackageValidation.cpp` (semantic validation)
     - `src/gl/GlslTokens.hpp` (GLSL lexer + splice/comment handling)
     - `scan_module()` in `src/wasm/WasmRuntime.cpp:322-346` (WASM binary/LEB128 section scanner)

4. **`glslang` (in `sdk/validate` / offline SDK, never in release `hyprimate.so`)**
   - **Purpose:** Retire the live EGL/GLES context requirement (`gl_harness::CContext` + `shader-gles`) in `sdk/validate.cpp` (`hyprimate-validate`) for shader compilation checks, giving package authors real GLSL ES 3.00/3.10 AST, type, and semantic diagnostics offline on headless machines while catching Mesa-vs-NVIDIA portability quirks.
   - **Bonus:** Serves directly as the SPIR-V front-end for the GLES 2.0 lowering pipeline in Section 4, while keeping `hyprimate.so` free of compiler weight.

### Explicitly Evaluated and Rejected (Decision Record)

- **Graphics/RHI abstractions (`wgpu`, `SDL3 GPU`, `Diligent Engine`, `NVRHI`, `LLGL`, `bgfx`, `Sokol GFX`, `ANGLE`, `libplacebo`, `GPU.js`):** All assume device/swapchain/state-cache ownership and clash with borrowing a host compositor's live EGL/GLES context (`CRawGlState`). (`libplacebo` only becomes relevant if a target compositor exposes a Vulkan plugin render API; `ANGLE` does not downgrade ESSL 300 → 100.)
- **Heavy shader compilers in `hyprimate.so` (`Slang`, `Tint`, `Naga`, `Shaderc` in-process):** `Slang`/`Tint`/`Naga` do not emit GLSL ES 1.00 (`#version 100`); shipping compilers inside the live GLES 3.x plugin adds 15–50 MB for zero runtime gain.
- **Generic thread pools / event loops (`Boost.Asio`, `Taskflow`, `BS::thread_pool`):** Hyprland owns the main loop, and `WindowWorkerPool` requires thread-pinned Wasmtime fibers, start spacing, and Close preemption.
- **Heavy physics / linear algebra (`Jolt Physics`, `Eigen`):** Incompatible with ≤512 KiB freestanding single-threaded WASM guests and unnecessary for explicit XPBD/spring/particle window solvers.
- **Stdlib replacements & utility suites (`Abseil`, `Folly`, `EASTL`, `Microsoft GSL`, `GSL-lite`, `Boost.Scope`, `GLM`, `foonathan/memory`, `ConcurrentQueue`, `toml++`, `SLIBS`, `GPGPU-with-GLES`):** C++26 already covers vocabulary types; `SlibsBackend.cpp` already cleanly adapts and surpasses `SLIBS`; `SlotPool`, `StableStore`, and `WindowWorkerPool`'s SPSC ring enforce domain-specific reentrancy/generational/pinning invariants these libraries do not provide.

---

## 4. Priority 3 — GLES 2.0–3.1 Portability Roadmap

### Goal & Constraints
- **Author experience:** Authors write one normal package using **GLES 3.1** vertex/fragment shaders and optional portable `kernel` compute passes—**no formal author tiers or manual capability annotations**.
- **Runtime behavior:** Works transparently across **GLES 2.0 (GLSL ES 1.00 `#version 100`), GLES 3.0 (`#version 300 es`), and GLES 3.1 (`#version 310 es` + compute)** regardless of host compositor.
- **Zero cost on GLES 3.0+:** Keep all GLES 2.0 translation and fallback machinery strictly inside compositor-independent `src/gl/`, `src/compute/`, and `src/shader/` (ADR 0002), never statically linked into the GLES 3.x fast path.

**Host constraint:** Hyprland 0.57.0 requests GLES 3.2, retries GLES 3.0, and
aborts if neither context can be created. GLES 2.0 compatibility in this roadmap
applies to the compositor-independent runtime when a caller supplies a live ES2
context. It does not let the Hyprland plugin run on GLES2-only hardware. Keep the
portable-runtime and compositor acceptance criteria separate.

### Minimal Library Stack for GLES 2.0 Support
1. **`glslang` + `SPIRV-Cross`** (only in `hyprimate-validate` / `sdk/build-package.py` and/or a lazily `dlopen`'d `libhyprimate-gles2-compat.so` sidecar with an on-disk cache keyed by paired sources, capability facts, and translator revision):
   - `glslang` parses author GLES 3.1/3.0 GLSL to SPIR-V (also giving `hyprimate-validate` offline AST/type diagnostics without needing an EGL context).
   - A small (~250–350L) **`Gles2Compiler : public spirv_cross::CompilerGLSL`** subclass compiles SPIR-V with `options.version = 100; options.es = true;` and handles the few constructs `SPIRV-Cross` does not lower automatically.
2. **Keep & extend `src/compute/KernelSource.cpp` + `SlibsBackend.cpp`:** No third-party library turns compute shaders into multi-pass GLES 2.0 FBO fragment passes; extending your existing 660-line portable compute backend is smaller and faster than any generic alternative.
3. **Optional `glad2` (generated `.h`/`.c` with per-context `GladGLES2Context`):** Zero external `.so`, no global mutable state, replaces growing hand-typed `PFNGL*PROC` tables across GLES 2.0 + ~8 extensions + 3.0 + 3.1.

### Automatic Lowering & Bit-Exact 32-Bit `uint` on GLES 2.0
From a scan of all 159 shaders across 35 packages, bitwise/`uint` usage falls into three buckets:
- **6 of 10** bitwise-using shaders only do small constant power-of-two shifts/masks for quad corners (`(gl_VertexID << 1) & 2`, `gl_VertexID & 1`) — lowered directly to plain `float` `mod()`/`floor()` with zero overhead.
- **2** (`examples/shaders/wasm-window-compute/advance.glsl`, `effects/wasm-smoke/phase-marker.glsl`) use small unsigned arithmetic or test-only diagnostics.
- **2** (`effects/compute-particles/seed.glsl`, `examples/shaders/wasm-claw/claw.glsl`) use full 32-bit wraparound `uint` PRNG bit-mixing (`v * 747796405u`, `^`, `>> 16u`).

Rather than rejecting `uint`/bitwise shaders on GLES 2.0, `Gles2Compiler` emits a ~120-line helper prelude (only when a shader uses `uint`/bitwise ops) representing `uint` as **`highp vec2(lo16, hi16)`**:
- **Add/Sub/Not:** 1–4 ALU ops (`65535 + 65535 = 131,070 < 2^24`, exact).
- **Exact 32×32 → 32-bit Multiply:** ~12 ALU ops, zero loops (8-bit split of `a.x` keeps every partial product `≤ 255 × 65535 = 16,711,425 < 2^24`).
- **Bitwise `AND`/`OR`/`XOR`:** constant 16-iteration parallel `vec2` loop (zero lookup textures, branchless, strict GLES 2.0 Appendix A compliant).
- **`RGBA8` texture storage:** The packed compute executor uses one RGBA8 texel per unsigned lane. A multi-lane field stores adjacent lanes in a wider row rather than issuing a draw per lane. The ES2 and ES3.1 tests compare the logical bytes for scalar and four-lane fields.

**Capability floor:** The portable GLES2 runtime requires **`GL_FRAGMENT_PRECISION_HIGH`**. A `mediump`-only context declines the effect so its caller can fall back to ordinary presentation. Shaders that need uint emulation additionally require the queried highp range and precision for the stage that uses it; ordinary Fade does not require that stronger profile. Hyprland itself still requires GLES3. Document those distinct requirements in the GitHub Wiki (`JustinBacher/hyprimate.wiki.git`).

### Phased Implementation Plan

1. **Phase A — Offline Translator Spike & Capability Analysis (`hyprimate-validate`):**
   - Wire `glslang` + `SPIRV-Cross` into `hyprimate-validate` (`sdk/PackageSdk.cmake`).
   - Add offline GLES 3.0/3.1 semantic validation and automatic capability reporting across all 159 existing shaders.
2. **Phase B — `Gles2Compiler` (`SPIRV-Cross` Subclass):**
   - Implement virtual overrides in `Gles2Compiler : spirv_cross::CompilerGLSL` for:
     - `gl_VertexID` → synthetic `a_vertex_id` float VBO attribute (with small power-of-two `<<`/`>>`/`&` fast-pathed to plain `float` `floor()`/`mod()`)
     - `textureSize` / `texelFetch` → injected `uniform vec2 hypr_texsize_<name>` + `texture2D((vec2(p) + 0.5) / size)`
     - Full 32-bit `uint` / bitwise lowering via `highp vec2(lo16, hi16)`
     - Extension pragma emission (`GL_OES_standard_derivatives`, `GL_EXT_shader_texture_lod`, `GL_EXT_draw_buffers`) when available
     - Uniform/attribute reflection output for ES 2.0 `glBindAttribLocation` (including `vec2` uniform uploads for lowered `uint` uniforms)
3. **Phase C — GLES 2.0 + Extensions Runtime Backend (`src/gl/` & `src/shader/`):**
   - The portable runtime can prepare and draw a single ordinary final raster pass on a live ES2 context. The authored Fade is tested on software EGL for its rendered pixels, source-over composition, read-only frame replay and caller GL state. A direct raster pass can sample immutable R8 package volumes through an atlas; real runtime tests verify nearest and trilinear sampling. Multi-pass, window lifecycle, compute and specialized targets are not part of that direct route.
   - Build and install the optional sidecar with `-DHYPRIMATE_INSTALL_GLES2_COMPAT=ON` (also set `-DHYPRIMATE_BUILD_GLES2_COMPILER=ON` if an existing build cached it OFF). The default install does not ship it; the GLES 3+ path does not load it.
   - Introduce capability-tiered GL helpers (optionally backed by `glad2` `GladGLES2Context`) and add a `libhyprimate-gles2-compat.so` lazy-load + disk cache path so GLES 3.0+ hosts pay zero cost.
   - Gate GLES 2.0 package admission on `GL_FRAGMENT_PRECISION_HIGH` (gracefully declining `mediump`-only fragment GPUs).
   - Implement core GLES 2.0 fallbacks: software VAO binder (or `OES_vertex_array_object`), `glTexImage2D` storage, per-texture `glTexParameteri` (replacing sampler objects), fullscreen quad blit (replacing `glBlitFramebuffer`), `glClearColor`+`glClear` (replacing `glClearBufferfv`), `OES_element_index_uint` / `u16` batch splitting, `EXT_instanced_arrays` / uniform-loop instancing, and `OES_texture_half_float` + `EXT_color_buffer_half_float`.
   - Add `MESA_GLES_VERSION_OVERRIDE=2.0` CTest coverage alongside the existing `--require-es30` harness (`CMakeLists.txt:177`), including unit tests verifying `highp vec2` `uint32` lowering bit-for-bit against GLES 3.0+.
4. **Phase D — Multi-Pass & Emulation Passes + Wiki Docs (for strict GLES 2.0 / full package coverage):**
   - **Compute on GLES 2.0:** Extend `src/compute/KernelSource.cpp` + `SlibsBackend.cpp` to emit `#version 100` multi-pass FBO fragment passes (1 pass per output attachment when `EXT_draw_buffers` is absent, packing `R32UI` 1:1 into `RGBA8` and `RGBA32UI` across 4× `RGBA8` textures).
   - **MRT splitting:** When `GL_EXT_draw_buffers` is unavailable, emit *K* single-output fragment variants in `Gles2Compiler` and run *K* passes.
   - **3D textures (`wasm-smoke`):** Flatten `(W, H, D)` volumes into 2D tile atlases with manual trilinear lookup in `Gles2Compiler`.
   - **Transform Feedback (if needed on ES 2.0):** Lower to ping-pong FBO render-to-texture + vertex texture fetch when `GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS > 0`, otherwise cleanly decline on vertex-texture-less GPUs.
   - **Wiki documentation:** Document the `GL_FRAGMENT_PRECISION_HIGH` requirement (and clean fallback on `mediump`-only GPUs such as Mali-400 / VideoCore IV) in `JustinBacher/hyprimate.wiki.git` once GLES 2.0 support lands.

---

## 5. Execution Order Checklist

- [x] **1. P0-1 — Throttle `process_memory()` before lock in `LiveProfiler::sample_memory()` & fix `ReportScratch` comment** (`src/perf/LiveProfiler.cpp` · Risk: very low)
- [x] **2. P0-2 — Delete dead `attempt_teardown_step` helper** (`src/compositors/hyprland/PluginRuntime.cpp` · Risk: none)
- [x] **3. P0-3 — Remove the 3 stray `.orig` files and run a fresh build + full test suite** (`src/workspace/planet_hop/*.orig`, `build/` · Risk: none)
- [x] **4. P2-3 — Add CI `libFuzzer` harnesses for the 4 untrusted-input boundaries** (`Package.cpp`, `PackageValidation.cpp`, `GlslTokens.hpp`, `WasmRuntime.cpp` · Risk: low)
- [x] **5. P2-4 — Integrate `glslang` in `sdk/validate` to retire its EGL/GLES context requirement for offline shader validation** (`sdk/validate.cpp`, `sdk/PackageSdk.cmake` · Risk: low)
- [x] **6. P1-1 — Move non-template method bodies out of `Workspace*`, `GlesRuntimePrivate.hpp`, and `Continuation*` mega-headers** (`src/compositors/hyprland/{workspace,window}/`, `src/shader/` · Risk: low)
- [x] **7. P1-2 — Prune the 8 dead-in-production `WindowAnimations*.tpp` style probes** (`src/window/`, `tests/WindowAnimationsTests.cpp` · Risk: low–med)
- [x] **8. P1-3 & P1-4 — Split `CHyprFenceContinuationOutput::Fence::event()` and add internal `ScopeExit`** (`HyprContinuationOutput.cpp`, `src/shared/` · Risk: low)
- [x] **9. P2-1 — Add dev/bench-only opt-in `Tracy` integration** (`src/perf/`, `CMakeLists.txt` · Risk: low)
- [x] **10. P2-2 — Switch first-party WASM guests and native oracles to a pinned musl libm subset** (`third_party/musl-math`, `effects/`, `sdk/`, `src/wasm/` · Risk: low–med)
- [x] **11. P3 Phase A — Offline `glslang` + `SPIRV-Cross` spike & capability analysis in `hyprimate-validate`** (`sdk/` · Risk: low)
- [x] **12. P3 Phase B — Implement `Gles2Compiler` (`SPIRV-Cross` subclass) with `gl_VertexID`, `texelFetch`/`textureSize`, and `highp vec2` `uint` lowering** (`src/shader/` · Risk: medium)
- [x] **13. P3 Phase C — Build GLES 2.0 + extensions runtime backend (`libhyprimate-gles2-compat.so`, `GL_FRAGMENT_PRECISION_HIGH` gate, disk cache, `MESA_GLES_VERSION_OVERRIDE=2.0` CTest)** (`src/gl/`, `src/shader/` · Risk: medium–high)
- [x] **14. P3 Phase D — Implement strict GLES 2.0 lowering passes (multi-pass FBO `RGBA8`-packed `uint32` compute + raster `bind_field` sampling, MRT split, 3D-to-2D tile atlas, static `gl_VertexID` meshes + `GL_DEPTH_COMPONENT16` depth)** (`src/compute/`, `src/shader/` · Risk: medium–high)
- [x] **15. P3 Docs — Document the GLES 2.0 `GL_FRAGMENT_PRECISION_HIGH` requirement, `highp` range/precision gate, sidecar flags, and supported subset in the GitHub Wiki** (`JustinBacher/hyprimate.wiki.git` · Risk: none)
