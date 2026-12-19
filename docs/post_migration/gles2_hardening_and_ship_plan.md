# GLES 2.0 Hardening, Full-Suite Verification, and Ship Plan

- **Date:** 2026-12-19
- **Baseline commit:** `36e2fc4` (`main`, 21 commits ahead of `origin/main` `012201b`)
- **Scope:** Close every correctness bug, verification gap, documentation sync item, and structural debt item remaining after the P0–P3 work in [post_cleanup_followups_and_roadmap.md](post_cleanup_followups_and_roadmap.md).
- **Explicit exclusions:**
  - `L-05` (stock workspace atomic suppression) remains waived.
  - `README.md` is user-owned — do not edit it. User-facing GLES 2.0 docs go to `JustinBacher/hyprimate.wiki.git`.
  - Do not expand GLES 2.0 feature scope (e.g., dynamic VBOs/UBOs, `wasm-*` ES2 lowering, float compute fields, environment/workspace capture, or transform feedback) in this plan.

---

## 1. Priority 0 — Correctness & Spec-Portability Fixes (Ship Blockers)

Land all five fixes in one focused commit (or two tight commits: raster + compute) with targeted regression tests before running the full ship-verification pass.

### P0-1. Fix single-pass depth allocation, resize invalidation, and final-pass depth FBO checks
- **Locations:**
  - `src/shader/GlesRuntime.cpp:1480-1503` (`Instance::initialize` GLES 2.0 path)
  - `src/shader/GlesRuntime.cpp:3586-3626` (`Instance::Impl::execute_gles2` final-pass depth borrow)
  - `src/shader/Gles2RasterTargets.cpp:312-323` (`max_renderbuffer` signedness)
- **Problems:**
  1. `Instance::initialize` only calls `Gles2RasterTargets::create(...)` when `prepared.package.passes.size() > 1` (`L1489`). Any **single-pass** package with `depth_test != DepthTest::Disabled` allocates no `gpu.gles2_targets` and unconditionally fails at render (`L3591-L3593`: `"final depth pass has no runtime-owned depth buffer"`). (`effects/depth` has two passes, which masked this.)
  2. `reuse` (`L1482`) treats `passes.size() == 1` as unconditionally reusable even when `capture` dimensions change, which would keep a stale-sized depth renderbuffer across resizes.
  3. `execute_gles2` attaches the `gpu.capture`-sized `GL_DEPTH_COMPONENT16` renderbuffer to the caller's `target.framebuffer` (`L3594-L3619`) without checking `extent == gpu.capture` or verifying `glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE` before drawing.
  4. `max_renderbuffer` in `Gles2RasterTargets.cpp:312` is `std::size_t` (unsigned), making `max_renderbuffer <= 0` (`L320`) ineffective if `GL_MAX_RENDERBUFFER_SIZE` ever returns a negative error value.
- **Actions:**
  1. In `src/shader/GlesRuntime.cpp:1480-1503`, compute:
     ```cpp
     const bool needs_targets =
         prepared.package.passes.size() > 1 ||
         prepared.package.passes.back().depth_test != DepthTest::Disabled;
     ```
     Use `!needs_targets || m_impl->gpu.capture == capture` in `reuse`, and gate `Gles2RasterTargets::create(...)` on `if (needs_targets)`. (`Gles2RasterTargets::create` already handles `passes.size() == 1` with final-pass depth cleanly.)
  2. In `src/shader/GlesRuntime.cpp:3586-3620`, reject before attaching when `extent != gpu.capture`, and verify `glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE` immediately after `glFramebufferRenderbuffer(..., depth)` so `depth_lease` unwinds cleanly on an incompatible caller FBO.
  3. Change `max_renderbuffer` in `src/shader/Gles2RasterTargets.cpp:312` from `std::size_t` to `GLint`.
- **Done when:** New regression tests in `src/shader/tests/Gles2RasterExecutionTests.cpp` verify:
  - A 1-pass depth-tested package renders and depth-occludes accurately on GLES 2.0.
  - Re-initializing that 1-pass depth instance at a new size reallocates the depth renderbuffer and renders cleanly at the new extent.
  - Rendering a final-pass depth effect into a target whose extent differs from `Instance::initialize` declines cleanly without mutating the caller's FBO attachment or leaving GL errors.

### P0-2. Preserve `depth_write = false` when `depth_clear = true`
- **Location:** `src/shader/Gles2RasterExecution.cpp:1294-1303`.
- **Problem:**
  ```cpp
  if (depth_test_ != DepthTest::Disabled) {
      glEnable(GL_DEPTH_TEST);
      glDepthFunc(depth_test_ == DepthTest::Less ? GL_LESS : GL_LEQUAL);
      glDepthMask(depth_write_ ? GL_TRUE : GL_FALSE);
      if (depth_clear_) {
          glDepthMask(GL_TRUE);
          glClearDepthf(1.0F);
          glClear(GL_DEPTH_BUFFER_BIT);
      }
  }
  ```
  When `depth_clear_` is `true` and `depth_write_` is `false`, `glDepthMask(GL_TRUE)` is never restored to `GL_FALSE` before `glDrawArrays`.
- **Action:** Set `glDepthMask(depth_write_ ? GL_TRUE : GL_FALSE)` *after* the `if (depth_clear_)` block (keeping `glDepthMask(GL_TRUE)` inside `if (depth_clear_)` right before `glClear(GL_DEPTH_BUFFER_BIT)`).
- **Done when:** A regression test in `src/shader/tests/Gles2RasterExecutionTests.cpp` runs a two-pass shared-depth sequence where pass 1 has `clear: true, write: false` (drawing near geometry) and pass 2 draws farther geometry against the same depth attachment — confirming pass 2 is **not** occluded (proving pass 1 cleared depth without writing to it).

### P0-3. Bind and verify `a_vertex_id` attribute location explicitly
- **Location:** `src/shader/Gles2RasterExecution.cpp:800-826`.
- **Problem:** ESSL 1.00 does not support `layout(location = N)` on `attribute` variables. Unlike `src/compute/Gles2Compute.cpp:1143` (`glBindAttribLocation(program, 0, "hc_position")`), `Gles2RasterPass::prepare` calls `glLinkProgram` without `glBindAttribLocation` and never queries `glGetAttribLocation` — it blindly assigns `prepared.vertex_id_location_ = static_cast<GLint>(vertex_id.location)`. This works by coincidence on Mesa llvmpipe (single attribute gets slot 0), not across arbitrary ES2 drivers.
- **Action:**
  1. Validate `vertex_id.location < static_cast<std::uint32_t>(max_vertex_attribs)` (using `GL_MAX_VERTEX_ATTRIBS`).
  2. Call `glBindAttribLocation(prepared.program_, vertex_id.location, vertex_id.name.c_str())` **before** `glLinkProgram(prepared.program_)`.
  3. After linking, query `const GLint actual = glGetAttribLocation(prepared.program_, vertex_id.name.c_str());` and decline cleanly if `actual < 0` or `actual != static_cast<GLint>(vertex_id.location)`.
- **Done when:** Unit/runtime test confirms `Gles2RasterPass::prepare` succeeds with a non-zero reflected `vertex_id.location` (e.g., `location = 1`) and renders identical pixels while preserving attribute slot `1` state on the software-VAO fallback path.

### P0-4. Fix `Gles2ComputeExecutor` lifecycle double-delete, shader leak, and `GL_CURRENT_PROGRAM` clobber
- **Locations:**
  - `src/compute/Gles2Compute.cpp:979-991` (`Gles2ComputeExecutor::release`)
  - `src/compute/Gles2Compute.cpp:1085-1216` (`Gles2ComputeExecutor::build_targets`)
  - `src/compute/Device.cpp:556-583` (`Device::prepare` GLES 2.0 branch)
- **Problems:**
  1. `Gles2ComputeExecutor::release()` deletes every GL handle in `state_` without calling `state_.reset()`. Calling `release()` directly followed by `~Gles2ComputeExecutor()` (or calling `release()` twice) double-deletes textures, programs, framebuffer, and VBO. (`Device::release()` only dodges this because it calls `abandon()` immediately after `release_gl()`.)
  2. `build_targets()` calls `glUseProgram(program)` (`L1159`) without saving/restoring `GL_CURRENT_PROGRAM`, and `Device::prepare` on the ES2 branch (`Device.cpp:556-583`) does not call `state.can_change_program()` or save/restore `GL_CURRENT_PROGRAM`. Preparing a GLES 2.0 compute kernel leaves its program bound on the caller's GL context.
  3. Any error return inside the `for` loop in `build_targets()` (`L1137-L1156`) returns before `glDeleteShader(*vertex)` (`L1214`), leaking the compiled vertex shader; and a failed `initialize`/`initialize_gpu`/`prepare_gpu` leaves `state_` partially populated instead of rolling back cleanly.
- **Actions:**
  1. End `Gles2ComputeExecutor::release()` with `state_.reset();` (making `release()` idempotent and safe before destruction).
  2. Wrap `*vertex` in `hyprimate::ScopeExit` inside `build_targets()` so it is deleted on every exit path.
  3. Save/restore `GL_CURRENT_PROGRAM` inside `build_targets()` (via `ScopeExit`), and call `state.can_change_program()` in `Device::prepare` before `executor->prepare_gpu(...)` on the ES2 branch.
  4. On `build_targets()` failure in `initialize()`, `initialize_gpu()`, and `prepare_gpu()`, call `release()` before returning the error so failed initialization leaves the executor cleanly uninitialized with zero leaked GL objects.
- **Done when:** Regression tests in `src/compute/tests/Gles2ComputeTests.cpp` and `src/compute/tests/Gles2DeviceTests.cpp` verify:
  - Calling `executor.release()` twice (and then destroying `executor`) raises zero GL errors and allows re-initialization.
  - Calling `Device::prepare(...)` on GLES 2.0 leaves the caller's previously bound `GL_CURRENT_PROGRAM` unchanged.
  - A forced compile/link failure during `prepare_gpu` leaves zero leaked GL objects and clean GL error state.

### P0-5. Tighten uniform reflection column checks and clean comment typo
- **Locations:**
  - `src/shader/Gles2RasterExecution.cpp:308-331` (`parameter_type_matches`)
  - `src/shader/Gles2RasterExecution.cpp:745-760` (builtin uniform type check)
  - `src/shader/GlesRuntime.hpp:218-219` (`Program::bind_field` doc comment)
- **Actions:**
  1. Check `binding.columns == 1` in `parameter_type_matches(...)`, and check `binding->columns != spec->columns` in the builtin uniform loop (`L746-L749`).
  2. Delete the stale truncated comment line `L218` above `Program::bind_field` in `src/shader/GlesRuntime.hpp`.
- **Done when:** A reflection test in `src/shader/tests/Gles2RasterExecutionTests.cpp` confirms a `mat4` uniform named after a `vec4` parameter (or mismatched matrix/vector builtin) declines at `prepare()`.

---

## 2. Priority 1 — Full Verification, Docs Sync, and Repo Hygiene (Ship Gate)

Complete all four items before pushing the accumulated commits on `main`.

### P1-1. Clean untracked workspace clutter and update `.gitignore`
- **Problem:** ~9.3 GB of untracked artifacts sit in the workspace root (`build-tracy/` 2.1 GB, `build-tracy*.log`, `roadmap-build/`, `review.html`, `.gemini/`, `.omp/`). Because `build-tracy/` is not in `.gitignore`, code indexers (including Gortex) index the entire Tracy checkout and WASI sysroot inside it.
- **Action:**
  1. Add `/build-*/`, `/roadmap-build/`, `/build-*.log`, `/.gemini/`, `/.omp/`, and `/review.html` to `.gitignore` (keeping `build/` and `build-wasm/` covered by `/build/` + `/build-*/`).
  2. Remove stale local logs (`build-tracy*.log`, `roadmap-build/`, `review.html`) and confirm `git status` is clean. (Keep `build-tracy/` only if actively profiling; once `.gitignore` excludes `/build-*/`, indexers and `git status` will ignore it either way.)
- **Done when:** `git status -sb` shows only intended tracked changes and zero untracked build/log/tool directories.

### P1-2. Build all targets and run the complete 192-test CTest suite
- **Problem:** `build/` currently only has ~21 GLES2/shader/compute test binaries compiled; `hyprimate.so`, `hyprimate-validate`, and ~170 of the 192 registered CTests (including `plugin-symbol-tests`, `tracy-plugin-symbol-audit`, `offline-shader-validation`, `package-sdk-standalone`, WASM math/size/worker tests, and replay suites) have not been built or run since `c9ef7be`–`36e2fc4`.
- **Action:**
  1. Run a full build of the default + test + sidecar targets in `build/`:
     ```bash
     cmake --build build -j
     ```
     Verify `build/hyprimate.so`, `build/hyprimate-validate`, `build/libhyprimate-gles2-compat.so`, and all WASM packages build cleanly with zero warnings in touched TUs.
  2. Run the full CTest suite (excluding only opt-in or hardware-only tests if any require manual flags — record exact pass/skip/fail counts):
     ```bash
     ctest --test-dir build --output-on-failure -j8
     ```
  3. Explicitly confirm these critical gates pass:
     - `plugin-symbol-tests` and `tracy-plugin-symbol-audit` (verifies `hyprimate.so` exports no Tracy, `glslang`, or `SPIRV-Cross` symbols)
     - `offline-shader-validation` and `package-sdk-standalone`
     - `shader-wasm-math-parity`, `shader-wasm-module-size-tests`, `shader-window-worker-tests`
     - All `gles2-*` tests, `gles2-effect-parity-tests`, `gles2-compute-tests`, `gles2-compute-uint-tests`, `gles2-compute-device-tests`, `compute-es30-tests`, `compute-es31-tests`, `shader-gles-tests`, and `shader-gles-es30-tests`.
- **Done when:** Full CTest run is green on `HEAD` after P0 fixes, with zero skipped-due-to-missing-binary tests.

### P1-3. Sync roadmap checklist and publish GLES 2.0 Wiki documentation
- **Locations:**
  - `docs/post_migration/post_cleanup_followups_and_roadmap.md:188-190` (checklist items 13–15)
  - `JustinBacher/hyprimate.wiki.git` (user-facing documentation)
- **Action:**
  1. Publish the GLES 2.0 runtime requirements and limits section in `JustinBacher/hyprimate.wiki.git` covering:
     - **Hyprland host floor vs. portable runtime:** Hyprland 0.57 requires GLES 3.0+; GLES 2.0 compatibility applies to the compositor-independent runtime when a caller supplies a live ES 2.0 context.
     - **`GL_FRAGMENT_PRECISION_HIGH` floor:** Required for GLES 2.0 admission; `mediump`-only fragment GPUs (e.g., Mali-400 / VideoCore IV) cleanly decline so the caller falls back to ordinary presentation.
     - **`highp` range/precision gate for 32-bit `uint` emulation & packed compute:** Requires queried `highp` float precision ≥ 23 bits (`range >= [16, 32]`) and `highp` int range `>= [31, 30]` on stages using 32-bit `uint`; ordinary raster effects (e.g., `fade`) only need `GL_FRAGMENT_PRECISION_HIGH`.
     - **Optional sidecar build/install flags:** `-DHYPRIMATE_INSTALL_GLES2_COMPAT=ON` (and `-DHYPRIMATE_BUILD_GLES2_COMPILER=ON` if cached OFF); GLES 3.0+ paths never load `libhyprimate-gles2-compat.so`.
     - **Supported GLES 2.0 subset & known boundaries:** Ordered multi-pass raster, native/split MRT, persistent/ping-pong phases, immutable R8 3D volume atlases, static `gl_VertexID` meshes + `GL_DEPTH_COMPONENT16` depth, byte-exact packed `uint32` compute + raster `bind_field` sampling (`texelFetch`), and explicit exclusions (float compute fields, dynamic VBOs/UBOs, WASM effects, environment/workspace capture, transform feedback).
  2. Update `docs/post_migration/post_cleanup_followups_and_roadmap.md` to mark checklist items 13, 14, and 15 `[x]` (noting the verified scope accurately so it matches reality without overclaiming).
- **Done when:** Wiki commit is ready/pushed (with user sign-off) and `post_cleanup_followups_and_roadmap.md` matches the verified tree.

### P1-4. Hook check and push `main`
- **Action:**
  1. Verify formatting across all tracked C++ files (`clang-format --dry-run --Werror`) and verify `.githooks/pre-commit` and `.githooks/pre-push` pass cleanly without `--no-verify`.
  2. Present the final commit list (`origin/main..HEAD`) and test summary to the user for explicit push approval, then push `main`.
- **Done when:** `main` is pushed and matches `origin/main` with all gates green.

---

## 3. Priority 2 — Structural Cleanup & Hardening (Post-Push Follow-Up PRs)

None of these block pushing `main`; tackle them as small, independent follow-up PRs to keep the codebase easy to navigate and maintain.

### P2-1. Eliminate the `src/compute` ↔ `src/shader` directory layer inversion
- **Problem:** `src/compute/Gles2Compute.cpp:17` includes `"shader/Gles2SidecarLoader.hpp"` and `src/compute/Compute.cmake:12` links `gles2-sidecar-loader`, while `src/shader/` depends on `src/compute/`. CMake targets are acyclic (`gles2-sidecar-loader -> compute-gles -> shader-gles`), but the directory graph now cycles.
- **Observation:** `Gles2SidecarLoader.hpp` only depends on `gl/Gles2VolumeAtlas.hpp` and `Gles2Sidecar.h` — zero `src/shader/` runtime types.
- **Action:** Move `Gles2Sidecar.h`, `Gles2SidecarLoader.hpp`, `Gles2SidecarLoader.cpp`, and the `gles2-sidecar-loader` CMake target into `src/gl/` (updating `#include` paths in `src/compute/Gles2Compute.cpp`, `src/shader/Gles2*`, `src/shader/GlesProgram.cpp`, `src/shader/Runtime.cmake`, and `src/compute/Compute.cmake`).
- **Done when:** Zero `#include "shader/..."` directives exist under `src/compute/` and the directory graph is strictly `shared / gl -> compute -> shader -> window / workspace -> compositors`.

### P2-2. Extract GLES 2.0 runtime orchestration out of `GlesRuntime.cpp`
- **Problem:** `src/shader/GlesRuntime.cpp` has grown to **3,973 lines**, mixing ES3/WASM/continuation/window-lifecycle execution with `execute_gles2` and the ES2 `Instance::initialize` branch. `src/shader/Gles2RasterExecution.cpp` (1,356 lines) also mirrors the `BUILTINS` table and `gate_builtin()` policy from `src/shader/GlesProgram.cpp`.
- **Action:**
  1. Move `Instance::Impl::execute_gles2` and the ES2 branch of `Instance::initialize_profile` into a new `src/shader/Gles2InstanceExecution.cpp` TU (still part of `shader-gles`, sharing `GlesRuntimePrivate.hpp`).
  2. Share the builtin uniform metadata / gate table in an internal header (`GlesBuiltinTable.hpp`) or helper so ES2 and ES3 cannot drift when new builtins are added.
- **Done when:** `GlesRuntime.cpp` drops below ~3,500 lines with clean separation between ES3 and ES2 instance execution, and builtin definitions have a single source of truth.

### P2-3. Consolidate GLES 2.0 extension queries into `Gles2Capabilities`
- **Locations:** `src/gl/Gles2Capabilities.hpp`, `src/shader/Gles2RasterTargets.cpp:173-177`, `src/shader/Gles2RasterExecution.cpp:636-640`.
- **Problem:** `Gles2RasterTargets::create` and `Gles2RasterPass::prepare` both re-call `glGetString(GL_EXTENSIONS)` to probe `GL_OES_texture_npot` and `GL_EXT_blend_minmax` because `Gles2Capabilities` does not capture them yet.
- **Action:** Add `texture_npot` and `blend_minmax` (`Gles2ExtensionCapability`) to `Gles2Capabilities` in `src/gl/Gles2Capabilities.hpp`, populate them once in `query_gles2_capabilities()`, add unit coverage in `tests/Gles2CapabilitiesTests.cpp`, and read them from `capabilities` in `Gles2RasterTargets.cpp` and `Gles2RasterExecution.cpp`.
- **Done when:** Neither `Gles2RasterTargets.cpp` nor `Gles2RasterExecution.cpp` calls `glGetString(GL_EXTENSIONS)`.

### P2-4. Optional GLES 2.0 translator hardening (only if real ES2 targets hit them)
- **MRT-split disk caching (`src/shader/Gles2SidecarModule.cpp:852-855`, `src/shader/Gles2ShaderCache.cpp`):** Currently `hyprimate_gles2_translate_mrt_sources` bypasses the on-disk cache and live-translates via `glslang` + `SPIRV-Cross` on every `Program::initialize`. Extend `Gles2ShaderCache` with an MRT-split cache format (`HYPG2MC1`, keyed identically to `Gles2PairSourceCacheKey`) if strict ES2 GPUs without `GL_EXT_draw_buffers` show noticeable startup latency.
- **Provoking-vertex `flat` varying guard (`src/shader/Gles2Compiler.cpp:356-362`):** `to_interpolation_qualifiers()` currently strips `flat` unconditionally so `effects/depth`'s per-panel `flat out int panel` compiles in ESSL 1.00. Document this assumption (uniform per-triangle `flat` values only) or emit a warning/diagnostic in `hyprimate-validate --capabilities` whenever a shader declares `flat` varyings so authors aren't surprised if a future effect relies on non-uniform provoking-vertex interpolation.

---

## 4. Execution Order Checklist

### Ship Gate (Required Before Pushing `main`)
- [x] **1. P0-1 — Fix single-pass depth allocation, resize invalidation, final-pass depth FBO check, and `GLint max_renderbuffer`** (`src/shader/GlesRuntime.cpp`, `src/shader/Gles2RasterTargets.cpp`, `src/shader/tests/Gles2RasterExecutionTests.cpp` · Risk: low)
- [x] **2. P0-2 — Restore `glDepthMask(depth_write_)` after `glClear(GL_DEPTH_BUFFER_BIT)`** (`src/shader/Gles2RasterExecution.cpp`, `src/shader/tests/Gles2RasterExecutionTests.cpp` · Risk: very low)
- [x] **3. P0-3 — Explicitly `glBindAttribLocation` before link and verify `glGetAttribLocation` for `a_vertex_id`** (`src/shader/Gles2RasterExecution.cpp`, `src/shader/tests/Gles2RasterExecutionTests.cpp` · Risk: low)
- [x] **4. P0-4 — Fix `Gles2ComputeExecutor::release()` double-delete, `build_targets()` `*vertex` leak, and `GL_CURRENT_PROGRAM` clobber** (`src/compute/Gles2Compute.cpp`, `src/compute/Device.cpp`, `src/compute/tests/Gles2ComputeTests.cpp`, `src/compute/tests/Gles2DeviceTests.cpp` · Risk: low)
- [x] **5. P0-5 — Check `binding.columns` in ES2 uniform reflection & remove duplicate comment line on `Program::bind_field`** (`src/shader/Gles2RasterExecution.cpp`, `src/shader/GlesRuntime.hpp`, `src/shader/tests/Gles2RasterExecutionTests.cpp` · Risk: very low)
- [x] **6. P1-1 — Add `/build-*/`, `/roadmap-build/`, and scratch/tool paths to `.gitignore` and clean untracked clutter** (`.gitignore` · Risk: none)
- [x] **7. P1-2 — Build all targets (`hyprimate.so`, `hyprimate-validate`, `libhyprimate-gles2-compat.so`, WASM packages, tests) and pass the full 192-test CTest suite** (`build/` · Risk: low)
- [x] **8. P1-3 — Publish GLES 2.0 requirements/floor docs to `JustinBacher/hyprimate.wiki.git` and check off items 13–15 in `post_cleanup_followups_and_roadmap.md`** (`docs/post_migration/post_cleanup_followups_and_roadmap.md`, Wiki · Risk: none)
- [ ] **9. P1-4 — Verify `clang-format` + `.githooks/pre-push` and push `main` (with user approval)** (git · Risk: none)

### Post-Push Structural Cleanup (Optional Follow-Up PRs)
- [ ] **10. P2-1 — Relocate `Gles2Sidecar.h` + `Gles2SidecarLoader.*` into `src/gl/` to eliminate the `src/compute` ↔ `src/shader` directory cycle** (`src/gl/`, `src/compute/`, `src/shader/` · Risk: low)
- [ ] **11. P2-2 — Extract ES2 instance execution out of `GlesRuntime.cpp` and share the builtin uniform table** (`src/shader/` · Risk: low–med)
- [ ] **12. P2-3 — Capture `GL_OES_texture_npot` and `GL_EXT_blend_minmax` once in `Gles2Capabilities`** (`src/gl/Gles2Capabilities.hpp`, `src/shader/Gles2RasterTargets.cpp`, `src/shader/Gles2RasterExecution.cpp`, `tests/Gles2CapabilitiesTests.cpp` · Risk: very low)
- [ ] **13. P2-4 — Optional: cache MRT-split sidecar translations on disk and flag `flat` varying caveats in `hyprimate-validate --capabilities`** (`src/shader/Gles2ShaderCache.cpp`, `src/shader/Gles2SidecarModule.cpp`, `sdk/` · Risk: low)
