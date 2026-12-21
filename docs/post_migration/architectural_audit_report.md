# Hyprimate — Comprehensive Architectural, Structural & Idiomatic C++26 Design Audit

**Audit Date:** 2026-12-13  
**Scope:** Entire first-party codebase (`src/`, `sdk/`, `config/`, `effects/`, `examples/`, `tools/`, `tests/`, `CMakeLists.txt`, `flake.nix`, `hyprpm.toml`) — ~181k LOC in `src/`, ~12k LOC in `effects/`, ~1.5k LOC in `sdk/`, ~3.6k LOC in `config/`, ~13.6k LOC in `tools/`, ~70k LOC in `tests/`.  
**Audit Posture:** Read-only design audit (zero source modifications). All Critical and High findings were cross-validated directly against source files, build scripts, and compiled archive/plugin symbol tables (`build/libhyprimate-core.a` vs `build/hyprimate.so`).

---

## 1. Executive Summary

Hyprimate has just completed a major, high-discipline architectural milestone (as of 2026-12-13): **every built-in window effect** (`liquid`, `paper`, `cloth`, `swarm`, `bubble`, `smoke`, `burn`, `construction`) and **every built-in workspace effect** (`rotation`, `cube`, `planet_hop`, `lava`) now executes exclusively through the unified **package runtime** (GLSL + Wasmtime 51 WASM CPU workers + dual-backend GLES 3.0/3.1+ GPU compute).

The codebase exhibits unusually strong systems engineering foundations in its core invariants—compositor independence (ADR-0002), style independence (ADR-0001), handle-based state ownership (ADR-0003), fail-closed privacy and snapshot provenance checks, strict GL storage verification, and extensive offscreen EGL / nested-compositor qualification tests.

However, because the package-only migration proceeded incrementally one effect at a time under strict parity gates, the repository now exhibits **two competing architectures occupying the same tree**:

1. **Extensive post-cutover scar tissue left live in the build and runtime:** 54 of 63 object files (**85.7%**) compiled into `libhyprimate-core.a` have zero strong symbols linked into `hyprimate.so`; two invasive ELF/GOT patching subsystems (`IndexedMeshRedirect` and `CHyprglassCompat`) remain actively installed in production despite having **zero reachable live callers**; legacy native-style fallback state machines still control third-party workspace packages (causing an active capture-bloat bug); and 3 production WASM bundles still regex-scrape shaders out of test-only native directories.
2. **Organic concentration into 5,000-line multi-mode monoliths & localized security/lifetime gaps:** As synchronous lifecycles, v1–v4 continuations, async v3 workers, posed blur, and capture lanes were layered onto the runtime, five central hubs grew into 1,000–5,200 line god objects (`CWorkspaceAnimation::Impl`, `GlesRuntime`/`GlesWindowLifecycle`, `CWindowAnimations*.tpp`, `HyprContinuation*`, `WasmRuntime`). Beneath those seams sit **six Critical findings**, including two concrete security vulnerabilities for untrusted third-party packages (manifest path traversal / arbitrary file-to-GPU-buffer read in `Package.cpp`, and a `WorkerCall*` type-confusion dereference in `WasmRuntime.cpp`), an unload use-after-unmap crash from unpurged pass elements in `PluginRuntime.cpp`, and active dead GOT patching.

Addressing the findings in the dependency-ordered roadmap (Section 6) will eliminate the security and unload-safety defects immediately, cut production compile scope and memory footprints dramatically, and consolidate the post-cutover runtime onto a single clean package-only architecture.

---

## 2. Current Architecture & Dependency Relationships

### 2.1 High-Level Layered Topology

```mermaid
flowchart TD
    subgraph Host["Compositor Adapter: src/compositors/hyprland/ (29.4k LOC -> hyprimate.so)"]
        PR["PluginRuntime (composition root, EventBus, config)"]
        HW["window/ (Transformer, CloseRenderer, HyprWindowPort, PackageWindowStyle, Swarm/ShaderLiveStyle)"]
        HC["window/HyprContinuation* (4.9k LOC: Fence ABI + Stock)"]
        HS["shader/ (WindowRenderer, SceneShader, ShaderWallpaper, HyprEnvironmentInteractions)"]
        HWS["workspace/ (WorkspaceAnimation 5.2k LOC, Capture, Previews, StyleDispatch)"]
        HGL["gl/ (CompositorContext, NativeResource, NativeRetirement, RawGlBracket, dead IndexedMesh)"]
        HPERF["perf/RuntimeProfiler"]
    end

    subgraph Core["Compositor-Independent Runtime Core (ADR-0002)"]
        WC["src/window/ core (WindowAnimations*.tpp 5.0k LOC, ContinuationBroker, SlotPool, Tracker)"]
        WSC["src/workspace/ core (WorkspaceTurn.hpp 1.0k LOC, Transition, CapturePlan, Inventory, PlanetScene)"]
        SH["src/shader/ (Package, Validation, GlesRuntime 5.1k LOC, ContinuationConsumer)"]
        WASM["src/wasm/ (WasmRuntime 2.1k LOC, WindowWorkerPool)"]
        COMP["src/compute/ (Device, FieldStorage, KernelSource, NativeBackend, SlibsBackend)"]
        GL["src/gl/ (RawGlState, Storage, EglContext, ShaderCompile, GotRedirect)"]
        PERF["src/perf/ (LiveProfiler, GpuTimer, GpuStopwatch, OutputTimingPair)"]
        SHARED["src/shared/ + src/plugin/ + config/generated/"]
    end

    subgraph Dual["Dual-Compiled Simulation Models & Packages"]
        MOD["src/window/<style>/ (54/63 TUs in hyprimate-core: 0 live symbols in hyprimate.so)"]
        SDK["sdk/include/ (C/C++ ABI v1/v3/v4)"]
        EFF["effects/ (12 generated WASM bundles + 19 bundled GLSL/compute packages)"]
    end

    PR --> HW & HC & HS & HWS & HGL & HPERF
    HW --> WC & SH & HGL & HWS
    HC --> WC & SH & HGL
    HS --> SH & HGL & HW
    HWS --> WSC & SH & HGL
    SH --> WASM & COMP & WC & GL & SDK
    WASM --> SDK & WC
    COMP --> GL
    MOD -. "compiled separately via WASI clang++" .-> EFF
    SDK --> EFF
    WC --> SHARED & PERF
    WSC --> SHARED
```

### 2.2 Ownership & Execution Flow Model

1. **Plugin Lifecycle (`PluginRuntime::Impl`):** `PLUGIN_INIT` validates Hyprland's commit hash ABI and instantiates `CPluginRuntime`, which owns `StyleResources<ProductionStyles>`, `CHyprWindowPort`, `ContinuationBroker`, `CHyprContinuationOutput`/`CHyprStockContinuationOutput`, `CHyprContinuationPresentation`, `HyprWindowAnimations`, `CAnimationCloseRenderer`, `CHyprglassCompat` (dead), `CWorkspaceAnimation`, `ShaderWallpaper`, `RuntimeProfiler`, `IndexedMeshRedirect` (dead), and 10 EventBus listeners.
2. **Window State Ownership (ADR-0003):** `CWindowAnimations<CHyprWindowPort, StyleList<SSwarmModule, SShaderModule>>` owns per-window lifecycle state (`m_tracked`, `m_entries`, `m_tombstones`) across Open -> Move/Resize -> Close. Per-style state lives in `CSlotPool<Slot<State>>` accessed by generation-checked handles. Both production styles inherit `SPackageWindowBackend`, delegating GPU/WASM work to `shader::WindowRenderer` -> `shader::Instance` -> `wasm::WindowWorkerPool` (1–4 background lane threads).
3. **Detached Continuations:** Producer windows stage records via `ContinuationBroker` (3-bank `collecting -> sealed -> inflight`), which authorizes screen-space consumers (`ContinuationConsumer` driven by `CHyprContinuationPresentation` + `CHyprStockContinuationOutput` / `CHyprContinuationOutput`). On stock Hyprland 0.57.2, detached continuations fail closed where commit-to-present association cannot be proven.
4. **Workspace Transitions:** `CWorkspaceAnimation::Impl` intercepts 13 Hyprland functions, orchestrates reversible kinematics via `WorkspaceTurn<TurnPort>`, captures workspace endpoints/planes via `RENDER_MODE_FULL_FAKE`, leases non-aliasing textures via `WorkspaceCaptureViews`, and renders exclusively via `SceneShader` (all 4 workspace styles are package-only).

### 2.3 Empirical Build, Linkage & Compilation Metrics

| Metric | Observed Measurement | Architectural Implication |
|---|---|---|
| **Archive linkage (`libhyprimate-core.a` -> `hyprimate.so`)** | **9 of 63** `.o` files have strong `T` symbols linked into `hyprimate.so`; **54 of 63 (85.7%)** have **0** strong symbols linked. | Production (`BUILD_TESTING=OFF`) compiles 54 retired simulation TUs purely for the linker to discard them. |
| **Live production window styles** | `ProductionStyles = StyleList<SSwarmModule, SShaderModule>` (both `SelfDrawn`, both package-backed). | All `MeshDrawn`, `ScreenContract`, `IndexedMeshRedirect`, `CHyprglassCompat`, `CSheetShade`, `CSolidFill`, and `allow_native_fallback` paths are dead in `hyprimate.so`. |
| **Header inclusion amplification** | `PluginRuntime.cpp` parses **79** first-party headers (**15,833 LOC**); 7 Hyprland window TUs each parse **6,700–9,000** header LOC (driven by 4,957 LOC of `WindowAnimations*.tpp` with no `extern template`). | Severe incremental build latency and `hyprimate.so` DWARF bloat (106.7 MB `RelWithDebInfo`). |
| **Static-graph call-cycle resolution** | Of 17 cycles reported by graph analysis, **1 is true mutual recursion** (`BubbleDebris.cpp`: `debris <-> impact_cache`); the remaining C++ cycles are bare-name collisions or overload indirections (`observe_window <-> observe_window_with_output_layout`). | Real structural coupling is concentrated in mega-classes and horizontal includes (`window/ -> workspace/WorkspaceCaptureScope.hpp`, `workspace/ -> window/BackendParameters.hpp`), not cyclic recursion. |
| **Plugin binary size (`RelWithDebInfo`)** | `hyprimate.so`: 106.7 MB; `libhyprimate-core.a`: 17.5 MB; `libshader-package.a`: 14.5 MB; `libshader-gles.a`: 10.4 MB; `libcompute-gles.a`: 4.4 MB; `libshader-wasm.a`: 2.4 MB. | Heavy template instantiation + debug info; runtime hot-reload also threatened by missing `-fno-gnu-unique` on 3 linked static libs. |

---

## 3. Architectural Strengths Worth Preserving

1. **Mechanically Enforced Compositor & Style Independence (ADR-0001 / ADR-0002):** Automated Python guards ([test_compositor_independence.py](file:///home/justin/projects/hypr-bubble/tests/test_compositor_independence.py), [test_style_independence.py](file:///home/justin/projects/hypr-bubble/tests/test_style_independence.py)) keep `src/window/`, `src/workspace/`, `src/shader/`, `src/wasm/`, `src/compute/`, `src/gl/`, and `src/perf/` completely free of Hyprland/Aquamarine headers, enabling fast offscreen EGL testing without a running compositor.
2. **Context-Owner Verification & Leak-Free Native Resource Retirement:** [CompositorContext.hpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/gl/CompositorContext.hpp#L47-L48) pairs `EglContextId` with `WP<CHyprOpenGLImpl>` to defeat EGL handle recycling; [NativeRetirement.hpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/gl/NativeRetirement.hpp#L11-L126) avoids leaking plugin deleters into host `SP<T>` control blocks while amortizing cleanup to 8 entries/frame; [GpuTimer.cpp](file:///home/justin/projects/hypr-bubble/src/perf/GpuTimer.cpp#L25-L76) uses a `GLsync` liveness witness; and [Storage.hpp](file:///home/justin/projects/hypr-bubble/src/gl/Storage.hpp#L91-L186) validates actual driver storage after every GL allocation.
3. **Fail-Closed Security & Privacy Discipline:** Consistent fail-closed validation across [HyprWallpaperSource.cpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/HyprWallpaperSource.cpp#L24-L257) (rejects DMA-BUF, subsurfaces, non-SDR, viewport subrects), [WorkspaceCaptureViews.cpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceCaptureViews.cpp#L21-L121) (non-aliasing texture/color-space verification), [ContinuationBroker.cpp](file:///home/justin/projects/hypr-bubble/src/window/ContinuationBroker.cpp#L33-L40) (strict `Fence` vs `Stock` evidence isolation), [ContinuationConsumer.cpp](file:///home/justin/projects/hypr-bubble/src/shader/ContinuationConsumer.cpp#L432-L648) (post-borrow wallpaper revalidation), [PlanetDepth.cpp](file:///home/justin/projects/hypr-bubble/src/workspace/planet_hop/PlanetDepth.cpp#L13-L72) (`O_NONBLOCK|O_CLOEXEC`, `fstat`, size caps), and [Package.cpp](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L116-L146) (`with_open_asset` `openat` + `O_NOFOLLOW` pattern).
4. **Resilient Allocation-Free & Re-Entrancy-Safe Primitives:** [SlotPool.hpp](file:///home/justin/projects/hypr-bubble/src/window/SlotPool.hpp#L1-L168) (pointer-stable fixed-block pool with saturating generation counters preventing ABA), [CloseBatch.hpp](file:///home/justin/projects/hypr-bubble/src/window/CloseBatch.hpp#L26-L219) (`CallbackLifetime::Ticket`, 16-item inline stack sort with allocation-free OOM fallback), [WorkspaceHookLifetime.hpp](file:///home/justin/projects/hypr-bubble/src/workspace/WorkspaceHookLifetime.hpp#L10-L72) (pinned re-entrancy-deferred hook teardown), and [WorkspaceCapturePlan.hpp](file:///home/justin/projects/hypr-bubble/src/workspace/WorkspaceCapturePlan.hpp#L14-L361) (pure value-semantic capture safety/budget policies).
5. **Clean Dual-Backend Compute Runtime (`src/compute/`):** Compact 5-file architecture (2,072 LOC) keeping strict GLES 3.0 link compatibility via `GlResolver`, dynamic hazard-tracking barrier elision (`Device.cpp:117-132`), lock-free off-thread field deferred retirement (`FieldStorage.cpp:138-152`), cold sentinel-texel probing (`NativeBackend.cpp:146-243`), and thorough GL context-compatibility checks (`can_change_program`).
6. **High-Rigor Numerical Simulation Engineering:** [PaperContact.cpp](file:///home/justin/projects/hypr-bubble/src/window/paper/PaperContact.cpp) (conservative-advancement CCD with 6-axis diagonal slab culling and rigid-transport impact zones), [ClothSolver.cpp](file:///home/justin/projects/hypr-bubble/src/window/cloth/ClothSolver.cpp) (conflict-free level-batched deterministic XPBD with geodesic pin limits), [LiquidMesh.cpp](file:///home/justin/projects/hypr-bubble/src/window/liquid/LiquidMesh.cpp) (zero-allocation C++23/26 `std::mdspan` + strong wrapper types + analytical `sech^2` saturation), and [PlanetScene.cpp](file:///home/justin/projects/hypr-bubble/src/workspace/planet_hop/PlanetScene.cpp) (floating-origin double-precision scene projection).
7. **Post-Link Symbol Checking & Isolated Dev Wrapper:** [check_plugin_symbols.sh](file:///home/justin/projects/hypr-bubble/tools/check_plugin_symbols.sh) catches unresolved host imports at build time; [tools/dev/CMakeLists.txt](file:///home/justin/projects/hypr-bubble/tools/dev/CMakeLists.txt) keeps sanitizers/benchmarks outside production builds; and [burn/Style.cmake](file:///home/justin/projects/hypr-bubble/src/window/burn/Style.cmake#L1-L6) / [smoke/Style.cmake](file:///home/justin/projects/hypr-bubble/src/window/smoke/Style.cmake#L21-L22) establish the exact target-isolation pattern needed for remaining styles.

---

## 4. Systemic Design Deficiencies & Root Causes

Cross-subsystem analysis reveals **seven systemic root causes** responsible for the vast majority of individual findings across the codebase:

| ID | Systemic Root Cause | Concrete Manifestations Across Subsystems |
|---|---|---|
| **SR-1** | **Incomplete Post-Cutover Retirement** | 54/63 `hyprimate-core` TUs dead in `hyprimate.so` (**C-04**); active GOT patching for dead `IndexedMesh` & `HyprglassCompat` (**C-03**); dead native-workspace state corrupting third-party Legacy packages (**C-05**); dead `SheetRenderer`/`SolidFill`/`allow_native_fallback`/`warm_style`/`HYPRIMATE_ENABLE_WASM` (**M-01**); 3 WASM bundles regex-scraping test-only native shaders (**H-09**); orphaned `EdgeStyleConfig.hpp`, `PaperWorkers`, `ClothWorkers` (**H-13**). |
| **SR-2** | **Monolithic Multi-Mode Orchestrators & Header-Template Overuse** | Five mega-classes/files: `CWorkspaceAnimation::Impl` (5,200L, **C-05**), `GlesRuntime`+`GlesWindowLifecycle` (5,111L, **H-01**), `CWindowAnimations*.tpp` (4,957L header template + 76 duck-typed hooks + 29 flat booleans, **C-06**), `HyprContinuation*` (4,885L concrete-base inheritance monolith, **H-02**), `WorkspaceTurn.hpp` (1,033L header template + brittle `+ 1` revision coupling, **H-07**), `PackageValidation.cpp` (1,165L `validate()`, **M-05**). |
| **SR-3** | **Uneven Security & Lifetime Hardening Across Trust Boundaries** | 5 of 8 asset loaders in `Package.cpp` bypass `with_open_asset()` (**C-01**); `WasmRuntime.cpp` dereferences `WorkerCall*` on a `consumer_store` continuation context (**C-02**); `PluginRuntime::~Impl()` omits `"hyprimate-continuation"` and `"hyprimate-shader-wallpaper"` from pass purges and has constructor-unwind UAF (**C-03b / C-03 -> C-05**); `PluginImports.hpp` rounds RELRO end down & ignores `dl_iterate_phdr` return (**H-03**); `ContinuationConsumer` rejects already-committed ticks (**H-05**); `SwarmLiveStyle` writes unchecked magic parameter indices (**H-06**). |
| **SR-4** | **Ununified Cross-Cutting Primitives & File-Scope Mutable Globals** | 4 independent raw-GL state guards (`RawGlState.hpp`, `GlesState.hpp`, `SlibsBackend.cpp`, `FieldStorage.cpp`, **H-08**); 4 DRM wide-format size helpers with inconsistencies (**H-04**); 3 GLSL scanners (**M-05**); 2 diverged `spring_curve` implementations (**M-06**); 15+ local `Vec2`/`Vec3`/`Box` operator copies (**M-11**); file-scope mutable globals bridging `ShaderWallpaper`/`HyprEnvironment`, `WorkspaceAnimation`, `RuntimeProfiler`, `GpuStopwatch`, `NativeResource` (**H-07 / H-10 / M-04**). |
| **SR-5** | **Effect-Specific Privileges, Routing & Probes in Generic Infrastructure** | `WindowProgramOrigin::TrustedSwarm` (**H-06**); `WorkspaceScene::PlanetHop`, `automatic_planet`, `ImportProfile::PaperOpenFiberProbe`, `BubbleWallpaper` used by generic `WindowRenderer`, `requires_fixed_close(Style::Liquid)`, `SmokeEvidence.hpp` inverting `src/perf/ -> src/window/`, inline `HYPRIMATE_SMOKE_DIAGNOSTICS` matching `"pressure"` + `glFinish()`, `HYPRIMATE_BURN_TAIL_COST`, uncached `HYPRIMATE_CLOTH_RESIZE_TRACE`, unprefixed `PaperCrumple` `TUNE()` (**H-06 / H-11 / M-07**). |
| **SR-6** | **Dual-Target Host/WASM Build, ABI & Packaging Drift** | Global header glob rebuilding all 11 WASM packages serially in `mktemp -d` with 12 inconsistent `build.sh` scripts (**H-09**); `-D__SSE2__=1` UB shim in Cloth WASM (**H-12**); `HYPRIMATE_PAPER_COMPACT_CLOSE_CONTACT` host/WASM solver divergence & ODR (**H-11**); `WindowWorker.cpp` compiled twice with/without `HYPRIMATE_WORKER_TEST_HOOK` (**H-15**); `#ifdef __wasm32__` / `MATH_MODE` leaving production WASM paths untested on native (**H-14**); unsequenced RNG draws breaking native/WASM parity (**H-14**); broken SDK staging & missing `libwasmtime.so` `INSTALL_RPATH` / `-fno-gnu-unique` (**H-10 / M-03**). |
| **SR-7** | **Hot-Path Driver Sync Storms & Over-Provisioned Inline Memory** | `RawGlState` ~200 GL calls for single blits/mipmaps/clears (**H-08**); `NativeBackend::submit` 6×`glGetIntegeri_v`/output/dispatch + `SlibsBackend` per-dispatch `glCheckFramebufferStatus` (**H-16**); `GlesRuntime` per-frame `glGetStringi` loop (**M-08**); `LiveProfiler` 7.2 MiB retained state + mutex over `/proc` I/O (**H-10**); `ContinuationBroker`+`HyprContinuationOutput` ~1.8 MB eager `[256]` arrays (**H-07b -> M-02**); Cloth 32 MiB WASM memory / 8 MiB stack (**M-09**); `BubbleScreen` 56 KB/frame stack copy + 85% dead `BubbleWake` capacity (**M-10**); `PaperInteractionHandoff` 45 KB FNV-1a/frame & unbatched math crossings (**M-09**); `LiquidLifecycle` 2× bicubic sampling (**M-12**). |

---

## 5. Detailed Findings Catalog

### Critical Findings

#### C-01. Arbitrary Local File Read, Path Traversal & FIFO-Hang TOCTOU in `Package.cpp` Asset Loading
- **Severity:** Critical | **Scope:** Subsystem (`src/shader/`) | **Confidence:** High
- **Evidence:**
  - Hardened helper: [Package.cpp:116-146](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L116-L146) (`with_open_asset`: rejects absolute/`..`, walks directory with `openat(..., O_NOFOLLOW | O_NONBLOCK)` + `fstat` `S_ISREG`) — used **only** by `read_wasm_asset` (`:147`), `read_raw_texture_asset` (`:265`), and `read_mesh_indices` (`:275`).
  - Vulnerable callers bypassing it via `read_file(base / expand(text(...)))` ([Package.cpp:92-115](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L92-L115)):
    1. PNG textures: [Package.cpp:378](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L378)
    2. Binary `buffers.*.path` (up to 32 MiB): [Package.cpp:441](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L441)
    3. Vertex/fragment shaders (`stage()`): [Package.cpp:505](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L505)
    4. Shader `helpers`: [Package.cpp:515](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L515)
    5. Compute `kernel` files: [Package.cpp:547](file:///home/justin/projects/hypr-bubble/src/shader/Package.cpp#L547)
- **Root Cause & Impact:** `std::filesystem::path::operator/` discards `base` when the RHS is absolute, and `expand()` expands `~/...` to `$HOME/...`. Any untrusted third-party `effect.json` can reference `"/etc/passwd"`, `"~/.ssh/id_rsa"`, `"../../secret"`, or a symlink. Through `buffers.*.path`, up to 32 MiB of arbitrary host file bytes are loaded directly into a GPU buffer readable by package shaders (enabling visual/pixel exfiltration). Additionally, `read_file()` has an `is_regular_file()` -> `std::ifstream` TOCTOU race and omits `O_NONBLOCK`, allowing a FIFO swap to hang the compositor main thread.
- **Proposed Solution, Alternatives & Tradeoffs:**
  - Route all 5 asset loaders through a single `read_bounded_asset(base, name, label, limit)` built on `with_open_asset()`, and restrict `expand()` strictly to the user-configured top-level manifest path in `PackageSelection.cpp` / `load_package()`.
  - *Alternative:* `weakly_canonical()` prefix checks — rejected because canonicalization retains TOCTOU/symlink-swap windows.
  - *Tradeoff:* Rejects any manifest referencing external files via `~/` or `../`; packages are already contractually required to be self-contained.
  - **Estimated Complexity:** Small | **Regression Risk:** Low.

---

#### C-02. Host Pointer Type Confusion (Sandbox Escape / Memory Corruption) in `WasmRuntime.cpp` for v3 Worker + Continuation Packages
- **Severity:** Critical | **Scope:** Subsystem (`src/wasm/` ↔ `src/shader/`) | **Confidence:** High
- **Evidence:**
  - [WasmRuntime.cpp:1009](file:///home/justin/projects/hypr-bubble/src/wasm/WasmRuntime.cpp#L1009): `Module::prepare()` allows `continuations = true` with `ImportProfile::WindowWorkerV3` / `WindowWorkerV3Obstacles`.
  - [GlesWasm.cpp:106](file:///home/justin/projects/hypr-bubble/src/shader/GlesWasm.cpp#L106) -> [WasmRuntime.cpp:1067-1075,1100-1110](file:///home/justin/projects/hypr-bubble/src/wasm/WasmRuntime.cpp#L1067-L1110): `Instance::initialize_continuation()` instantiates a consumer Store using `allowed(spec, module.impl_->profile, true)` — which links `hyprimate_window_worker_v3::publication` (`Operation::WorkerPublication`) and all other `WorkerV3ImportModule` imports into the consumer Store!
  - [WasmRuntime.cpp:716-735](file:///home/justin/projects/hypr-bubble/src/wasm/WasmRuntime.cpp#L716-L735): `host_callback()`'s continuation-phase guard checks `continuation` only for `Continuation*ImportModule`, **not** `WorkerV3ImportModule` (nor does it reject worker ops when `state->consumer_store == true`).
  - [WasmRuntime.cpp:793-795](file:///home/justin/projects/hypr-bubble/src/wasm/WasmRuntime.cpp#L793-L795): When a continuation consumer guest invokes `hyprimate_window_worker_v3::publication(ptr)`, `host_callback` executes:
    ```cpp
    operation == Operation::WorkerPublication ?
        (static_cast<WorkerCall*>(state->host_context)->exchange &&
         static_cast<WorkerCall*>(state->host_context)->exchange->presentation_checkpoints ? 48 : 24) :
    ```
    where `state->host_context` is actually `GlesRuntime.cpp`'s `ContinuationCall*` (an unrelated host stack struct), NOT a `WorkerCall*`!
- **Root Cause & Impact:** `initialize_continuation()` reuses the producer module's `ImportProfile` during linker population instead of restricting a consumer Store strictly to consumer-phase imports (`Continuation*`, `Parameter`/`SetParameter`/`OutputInfo`/`Upload`/`UploadIndices`, `Math`). An untrusted WASM package declaring a v3 worker + continuation can trigger arbitrary host pointer dereference (crash or memory-disclosure/corruption UB) inside the compositor process.
- **Proposed Solution, Alternatives & Tradeoffs:**
  - In `initialize_reserved()`, pass `bool consumer_store` into `allowed()` and refuse to link (or trap immediately in `host_callback()` on) any `Worker*` or `Window*` producer import when `consumer_store == true`.
  - Remove the unsafe `static_cast<WorkerCall*>(state->host_context)` from generic `host_callback()` completely by storing `std::uint32_t worker_publication_bytes` directly on `InstanceState` (set only by `run_worker()`), eliminating raw `void*` downcasting across unrelated call contexts.
  - **Estimated Complexity:** Small | **Regression Risk:** Low (and immediately coverable by a regression test in `src/wasm/tests/RuntimeTests.cpp`).

---

#### C-03. Active Process-Wide ELF/GOT Patching for 100%-Dead Features (`IndexedMeshRedirect` & `CHyprglassCompat`)
- **Severity:** Critical | **Scope:** Systemic (`src/compositors/hyprland/`, `src/gl/`, `src/plugin/`) | **Confidence:** High
- **Evidence:**
  - [HyprWindowAnimations.hpp:14-16](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprWindowAnimations.hpp#L14-L16) & [StyleTypes.hpp:8-10](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/StyleTypes.hpp#L8-L10): `ProductionStyles = StyleList<SSwarmModule, SShaderModule>`; **both** satisfy `SelfDrawn` (zero `MeshDrawn` styles) and **both** satisfy `is_shader_backed_style(...) == true`.
  - **Dead `IndexedMeshRedirect`:** [WindowAnimationsDraw.tpp:346-375](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimationsDraw.tpp#L346-L375) never instantiates the `!SelfDrawn` branch calling `CHyprAnimationCanvas::submit_mesh()` -> `render_indexed_mesh()`. Yet [PluginRuntime.cpp:291-297](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/PluginRuntime.cpp#L291-L297) unconditionally runs `m_indexed_mesh->install()` (`IndexedMeshMode::On` default at [IndexedMesh.cpp:102](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/gl/IndexedMesh.cpp#L102)), calling `mprotect(PROT_WRITE)` on Hyprland's RELRO GOT (`GotRedirect.cpp:183-208`, x86-64-only, fixed 1024-byte `/proc/self/maps` line buffer, double-`reset()` `RTLD_NODELETE` handle leak at `:233-245`) and intercepting **every `glDrawArrays` call in the entire Hyprland compositor** for zero callers!
  - **Dead `CHyprglassCompat`:** [AnimationTransformer.cpp:329-341](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/AnimationTransformer.cpp#L329-L341) gates `prepare_window_underlay()` on `!is_shader_backed_style(...)` (unconditionally `false` in `hyprimate.so`). Yet [PluginRuntime.cpp:197,512,600-602](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/PluginRuntime.cpp#L512) polls all loaded plugins on every `render_pre`, patches `hyprglass`'s GOT via `PluginImports.hpp` (which has its own RELRO crash bugs, see **H-03**), introduces the documented unload crash risk `BD5` ([HyprglassCompat.cpp:159-160](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprglassCompat.cpp#L159-L160)) and unchecked `*s_active` dereferences (`:213, 228`), and intercepts every glass draw only to bail out!
- **Root Cause & Impact:** Native mesh renderers were retired from `ProductionStyles` without removing their compositor-level binary hooks. Every production Hyprland session pays runtime RELRO mutation, per-draw `glDrawArrays` interception, per-frame plugin-table scanning, and `dlclose` pinning / unload crash risk for **zero functional behavior**.
- **Proposed Solution, Alternatives & Tradeoffs:**
  - Remove `m_indexed_mesh` and `m_glass` from `CPluginRuntime::Impl`; remove `IndexedMesh.cpp`, `GotRedirect.cpp`, and `HyprglassCompat.cpp` from `hyprimate.so` in [hyprland.cmake:82,89-90](file:///home/justin/projects/hypr-bubble/tools/compositors/hyprland.cmake#L82-L90); and remove dead underlay plumbing (`prepare_window_underlay`, `window_underlay_target`, `CContentSourcePass` outer-peer path) from `AnimationTransformer.{hpp,cpp}`.
  - *Alternative:* Gate `m_indexed_mesh` on `if constexpr` `MeshDrawn` — stops runtime patching in 3 lines but preserves dead code and binary surface.
  - **Estimated Complexity:** Small | **Regression Risk:** Low (provably unreachable no-ops today).

---

#### C-04. Unload Use-After-Unmap & Constructor-Unwind Lifecycle Bugs in `CPluginRuntime::Impl`
- **Severity:** Critical | **Scope:** Subsystem (`src/compositors/hyprland/`) | **Confidence:** High
- **Evidence:**
  1. **Unpurged pass elements on plugin unload (jump-to-unmapped-DSO crash):** [PluginRuntime.cpp:334-349](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/PluginRuntime.cpp#L334-L349) strips 7 hardcoded pass names from `currentPass` and `context.m_pass` (including stale `"hyprimate-burn-ground"`), but **omits both `"hyprimate-continuation"`** ([HyprStockContinuationOutput.cpp:103](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprStockContinuationOutput.cpp#L103)) **and `"hyprimate-shader-wallpaper"`** ([ShaderWallpaper.cpp:318](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/ShaderWallpaper.cpp#L318), whose own `remove_queued()` at `:347` only strips `context.m_pass`, missing `currentPass`). Hyprland still owns those `UP<IPassElement>` objects whose vtables/destructors live in `hyprimate.so` after `dlclose`.
  2. **Constructor unwind UAF (`m_continuation` vs `m_continuation_presentation`):** [PluginRuntime.cpp:131-132](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/PluginRuntime.cpp#L131-L132) declares `m_continuation` *before* `m_continuation_presentation`, wires `m_continuation->set_callbacks(m_continuation_presentation.get())` at `:270,285`, and then calls `std::make_unique<RuntimeProfiler>(...)` at `:289` (which throws `std::runtime_error` at [RuntimeProfiler.cpp:171](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/perf/RuntimeProfiler.cpp#L171) if `registerHyprCtlCommand` fails). On throw, reverse member destruction destroys `m_continuation_presentation` first, leaving a dangling callback pointer invoked by `~CHyprContinuationOutput() -> shutdown() -> revoke_all() -> on_revoked()`.
  3. **Teardown ordering hazards:** `CHyprStockContinuationOutput` does not override `shutdown()`, leaving `m_save_hook`/`m_commit_hook` armed until destruction *after* `m_continuation_broker->shutdown()` and `m_animations.end_all()`; `m_port` (`:129`) outlives `m_animations` (`:133`) with privacy listeners capturing raw `m_module`; and `~Impl()` (implicitly `noexcept`) calls allocating `m_animations.end_all()` ([WindowAnimations.tpp:858](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimations.tpp#L858)).
- **Root Cause & Impact:** Manual central pass-name strings drifted as new passes were added, and manual teardown ordering in `~Impl()` diverges from member declaration order (which governs exception unwind). Causes compositor crashes on plugin unload or partial-init failure.
- **Proposed Solution, Alternatives & Tradeoffs:**
  - Make `CHyprContinuationOutput::shutdown()` virtual; have `CHyprStockContinuationOutput::shutdown()` unhook capture hooks and purge `"hyprimate-continuation"` from both `currentPass` and `context.m_pass`; make each pass-producing subsystem purge its own pass names via a shared helper (removing the central hardcoded list in `PluginRuntime.cpp:337-343`).
  - Have `CHyprContinuationPresentation` unregister itself in its own destructor (RAII callback registration) and order members strictly by lifetime dependency (`m_port` privacy disconnect before `m_animations` teardown); make `CWindowAnimations::reset(false)` allocation-free.
  - **Estimated Complexity:** Medium | **Regression Risk:** Low.

---

#### C-05. 54 of 63 Object Files (85.7%) in `hyprimate-core` Are Retired Native Models Compiled on Every Production Build
- **Severity:** Critical | **Scope:** Systemic (Build & Module Boundaries) | **Confidence:** High
- **Evidence:**
  - [CMakeLists.txt:118-182](file:///home/justin/projects/hypr-bubble/CMakeLists.txt#L118-L182) compiles 63 `.cpp` files into `libhyprimate-core.a` unconditionally even when `BUILD_TESTING=OFF`.
  - Direct `nm -C --defined-only` verification against `build/hyprimate.so` confirms only **9** files have strong `T` symbols linked into `hyprimate.so`: `ContinuationBroker`, `EdgeFrame`, `LiveProfiler`, `PlanetScene`, `SwarmSprite`, `WindowAnimationClock`, `WindowAnimationGeometry`, `WindowTracker`, and `WorkspaceTransition`.
  - All **54 other `.cpp` files** — `Bubble*` (15), `Construction*` + `studies/*` (16), `Cloth*` (8, including 1,277 LOC of retired native threading `ClothWorkers`/`ClothFlutter`/`ClothPlayback`/`ClothRecording`/`ClothSimulation`), `Paper*` (6, including retired `PaperWorkers`), `Liquid*` (4), `Swarm` simulation (3), `SheetFrame` (1), and `RotationGeometry` (1) — contribute **zero** symbols to `hyprimate.so`, yet compile natively on every user `hyprpm`/`nix` install in addition to being cross-compiled a second time by `effects/{bubble,burn,cloth*,construction,liquid,paper-*,smoke,swarm}/build.sh`.
  - By contrast, [burn/Style.cmake:1-6](file:///home/justin/projects/hypr-bubble/src/window/burn/Style.cmake#L1-L6), [smoke/Style.cmake:21-22](file:///home/justin/projects/hypr-bubble/src/window/smoke/Style.cmake#L21-L22), and [cube/Style.cmake:3](file:///home/justin/projects/hypr-bubble/src/workspace/cube/Style.cmake#L3) properly isolate their oracle models under `if(BUILD_TESTING)`.
  - Additionally, `generate-{bubble,swarm}-shaders`, `generate-construction-atlas`, `bubble` probes (`fuel-probe.wasm`, `screen-oracle.wasm`), and `smoke --capture-state` are defined outside `if(BUILD_TESTING)`.
- **Root Cause & Impact:** Target boundaries were not updated after cutting all effects over to WASM packages. Every clean release build wastes substantial CPU time compiling 54 heavy physics/simulation TUs, risks accidental coupling back into dead native models, and obscures what code actually ships in `hyprimate.so`.
- **Proposed Solution, Alternatives & Tradeoffs:**
  - Slim `hyprimate-core` to the **8** genuinely shared host-runtime TUs (moving `SwarmSprite.cpp` into `swarm-sprite-assets` until Cairo removal **H-17**).
  - Move the 54 test/parity simulation TUs into `if(BUILD_TESTING OR HYPRIMATE_BUILD_BENCH)` per-style oracle libraries (`paper-oracle`, `cloth-oracle`, `liquid-oracle`, `bubble-oracle`, `construction-oracle`, `swarm-oracle`, `rotation-oracle`), matching `burn-oracle` and `smoke-test-model`, and gate test-only asset generators/probes under `if(BUILD_TESTING)`.
  - **Estimated Complexity:** Medium | **Regression Risk:** Low (linker immediately verifies all live symbols in `hyprimate.so`).

---

#### C-06. Monolithic Window & Workspace Orchestrators (`CWindowAnimations` 5.0k LOC Header Template & `CWorkspaceAnimation::Impl` 5.2k LOC God Object)
- **Severity:** Critical | **Scope:** Systemic (`src/window/`, `src/compositors/hyprland/workspace/`) | **Confidence:** High
- **Evidence:**
  1. **`CWindowAnimations<Port, StyleList<Styles...>>`** ([WindowAnimations.hpp](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimations.hpp) + 4 `.tpp` files = **4,957 lines**):
     - Instantiated redundantly across **7 Hyprland TUs** with zero `extern template`, forcing 6.7k–9.0k first-party header lines per TU.
     - Relies on **~76 unconstrained `if constexpr (requires ...)` duck-typed hooks** (`~60` on `Style`, `16` on `Port`/`Canvas`), already causing silent drift: **4 hardcoded `Styles::KIND == config::Style::Bubble` ADR-0001 violations** ([WindowAnimations.tpp:377,451,467,862](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimations.tpp#L377), missed by `test_style_independence.py`), 3 vs 2 cascaded `authorize_projected_mapped` overloads (`Mapped.tpp:1157` vs `Close.tpp:635`), `Screen::before_windows` probed despite omission from `ScreenContract`, and ~10 dead legacy hooks (`MeshDrawn`, `ScreenContract`, `warm`, `moves`, `SWEEPS_LARGE_MOVES`, `NATIVE_PROTECTED_MAPPED`, `mapped_native_publication`).
     - `Record` ([WindowAnimations.hpp:155-217](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimations.hpp#L155-L217)) is a flat **55-field / 29-boolean (~1 KB)** bag stored in a reallocating `std::vector`, causing **re-entrancy dangling-pointer bugs** across port/style callbacks ([WindowAnimationsMapped.tpp:1073-1120](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimationsMapped.tpp#L1073-L1120) calls `Style::project_mapped` unguarded by `InFlightDraw`, [WindowAnimationsClose.tpp:969-1121](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimationsClose.tpp#L969-L1121), [WindowAnimationsDraw.tpp:296-320](file:///home/justin/projects/hypr-bubble/src/window/WindowAnimationsDraw.tpp#L296-L320)), false aborts on unrelated `m_entries` reallocations, inconsistent `!entry.ending` filtering (`suppresses()` stays `true` mid-`end()`), and `dying_views()` returning a re-entrantly clobberable `std::span` into `mutable m_views`.
  2. **`CWorkspaceAnimation::Impl`** ([WorkspaceAnimationImpl.hpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp) + 4 `.cpp` files = **5,200 lines**):
     - Mixes 9 concerns across 45+ shared mutable members on `Impl` and 40+ on `MonitorState`, while still carrying dead pre-cutover native-style machinery (`RENDER`, `m_style_draw_depth`, `style_ready`, `m_style_warm_pending`, `release_styles`, `WorkspaceStyle::renderer`).
     - **Active semantic bug ([WorkspaceStyleDispatch.cpp:188,228-289](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceStyleDispatch.cpp#L228-L289)):** Uses `!AUTHORED` (`profile == Legacy`) as a proxy for "built-in native style." When a user loads an explicit third-party Legacy workspace package (`workspace.effect = "/path/to/fade.json"`), `WorkspaceStyleDispatch` configures `m_travel`, `m_individual_windows`, `m_native_hud`, `m_uses_previews`, `m_layered`, and `m_uses_wallpaper` from whichever unrelated `settings.style` (e.g., `planet_hop`) sits in config—allocating 6+ wasted full-monitor FBOs, wallpaper FBOs, per-window FBOs, and stripping shell layers via `m_native_hud = true`!
- **Root Cause & Impact:** Both orchestrators evolved from multi-native-style static dispatch into package-only runtimes by layering ad-hoc boolean flags, duck-typed probes, and split `.cpp`/`.tpp` files over one mutable object instead of retiring obsolete dispatch seams and extracting phase-typed state machines.
- **Proposed Solution, Alternatives & Tradeoffs:**
  - **Immediate (Small, Low Risk):**
    1. Fix the `!AUTHORED` Legacy workspace bug and delete dead native-workspace style machinery (`RENDER`, `m_style_draw_depth`, `style_ready`, `m_style_warm_pending`, `release_styles`, `WorkspaceStyle::renderer`).
    2. Add `extern template class CWindowAnimations<CHyprWindowPort, ProductionStyles>;` instantiated in one `.cpp` TU; delete the 4 hardcoded `Style::Bubble` branches (extending `test_style_independence.py` to scan `src/window/WindowAnimations*`); guard `project_mapped` with `InFlightDraw` and filter `!entry.ending` uniformly; replace `dying_views()` span with a callback enumerator.
  - **Structural (Large, Medium Risk):**
    1. Decompose `CWindowAnimations` into a **non-template core compiled into `hyprimate-core`** talking to typed `IWindowPort` + `IWindowEffectBackend` interfaces (virtual dispatch at 60–240 Hz is ~2 ns vs milliseconds of GLES/WASM), move `Record` into a pointer-stable `CSlotPool<Record>` with `std::variant<MappedPhase, PendingCapturePhase, DyingOwnedPhase, DyingNativePhase>`, and split Mapped/Close/Draw controllers.
    2. Decompose `CWorkspaceAnimation::Impl` along 6 seams: `WorkspaceHookBridge`, `WorkspaceSafetyOracle`, `WorkspaceCaptureBank` (with RAII `BudgetedFramebuffer`), `WorkspaceSceneCapturer`, `WorkspacePreviewService`, and `WorkspacePresentationPass`.
  - **Estimated Complexity:** Small (immediate fixes) / Large (structural decomposition) | **Regression Risk:** Low (immediate) / Medium (structural, guarded by `WindowAnimationsTests` and nested witnesses).

---

### High Findings

#### H-01. `src/shader/Gles*` 5,111-Line Multi-Mode God Object (`Instance`) & `WindowRenderer` 35-Stub Pimpl / Unbound-VAO Bug
- **Severity:** High | **Scope:** Systemic (`src/shader/`, `src/compositors/hyprland/shader/`) | **Confidence:** High
- **Evidence:**
  - [GlesRuntime.hpp:245-410](file:///home/justin/projects/hypr-bubble/src/shader/GlesRuntime.hpp#L245-L410), [GlesRuntimePrivate.hpp:519-695](file:///home/justin/projects/hypr-bubble/src/shader/GlesRuntimePrivate.hpp#L519-L695), [GlesRuntime.cpp:2302-3067](file:///home/justin/projects/hypr-bubble/src/shader/GlesRuntime.cpp#L2302-L3067) (765-line, 11-parameter `render_impl()`), [GlesWindowLifecycle.cpp](file:///home/justin/projects/hypr-bubble/src/shader/GlesWindowLifecycle.cpp) (1,995L): `Instance::Impl` multiplexes 5 runtimes (legacy, sync lifecycle, worker v1–v3, recursive `capture_lane` with aliasing `shared_ptr` at `:1913`, continuations) across ~60 fields and 4 mutable side-channel flags in `PairTransactionGuard` (`:1924-2005`).
  - [WindowRenderer.cpp:151-182](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/WindowRenderer.cpp#L151-L182): Compiles `alpha_program` via `gl::build_program` **per window animation instance** on the first `alpha_coverage` frame and issues `glDrawArrays(GL_TRIANGLES, 0, 3)` under `CRawGlBracket<1>` **without binding a clean/empty VAO** (if Hyprland leaves a VAO with enabled vertex attrib arrays bound, this causes GL errors or UB). Plus 35 1-line Pimpl pass-through stubs (`:225-457`), a 442-line 5-mode `draw()` (`:692-1133`), and redundant `observe_window*` overloads (`:314-326`, `GlesWindowLifecycle.cpp:729-756`).
- **Proposed Solution:** Immediately cache `alpha_program` + an owned empty VAO per `CompositorContextOwner` (deleting per-window shader compilation and fixing the unbound-VAO draw). Consolidate `observe_window*` / `project_window*` into typed request structs. Structurally separate `GpuResourceStore` + `WasmExecutionUnit` composed behind typed `EffectInstance`, `WindowLifecycleInstance`, and `ContinuationInstance` facades, replacing `PairTransactionGuard` flags with a parameter-passed `RenderExecutionContext`.
- **Complexity:** Small (VAO/cache fix) / Large (facade split) | **Regression Risk:** Low / Medium.

---

#### H-02. 4,885-Line Continuations Monolith: Concrete-Base Inheritance Abuse, Copy-Paste Drift Bugs & Unchecked Static Hooks
- **Severity:** High | **Scope:** Subsystem (`src/compositors/hyprland/window/Hypr*Continuation*`) | **Confidence:** High
- **Evidence:**
  - `CHyprStockContinuationOutput final : public CHyprContinuationOutput` ([HyprStockContinuationOutput.hpp:34](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprStockContinuationOutput.hpp#L34), 1,348L `.cpp`) reaches into `protected std::unique_ptr<Impl> m` ([HyprContinuationOutputImpl.hpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprContinuationOutputImpl.hpp), 837L) while duplicating ~600+ lines of security-critical logic from [HyprContinuationOutput.cpp](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprContinuationOutput.cpp) (2,233L).
  - **Concrete drift bugs already present:**
    - `begin_paint` drift: [HyprContinuationOutput.cpp:2217](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprContinuationOutput.cpp#L2217) hardcodes `CBox{0, 0, layer.width, layer.height}` ignoring `destination.x/.y`, whereas [HyprStockContinuationOutput.cpp:1328](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprStockContinuationOutput.cpp#L1328) honors `destination.x/.y`.
    - `acquire_layer` / `with_layer_target` drift: Stock has idle eviction and post-render aliasing revalidation; Fence base does not.
    - Virtual `invalidate()` called from `~CHyprContinuationOutput() -> shutdown() -> revoke_all()` ([HyprContinuationOutput.cpp:629,770,864](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprContinuationOutput.cpp#L629)).
    - Unchecked static trampoline dereferences: [HyprStockContinuationOutput.cpp:146-148,187-189](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/HyprStockContinuationOutput.cpp#L146-L148) dereference `self->m_save_hook->m_original` / `m_commit_hook->m_original` without null checks (unlike `AnimationCloseHooks.cpp:82,90`).
- **Proposed Solution:** Immediately fix `begin_paint` destination coordinates, add null guards in static hook trampolines, and override `shutdown()` (per **C-04**). Structurally extract `ContinuationLayerPool` and `ContinuationObservationRegistry` as composed collaborators shared by a clean abstract `CHyprContinuationBase` with sibling `CHyprStockContinuationOutput` and `#ifdef`-gated `CHyprFenceContinuationOutput` implementations; move `#ifdef HYPRIMATE_CONTINUATION_WITNESS` file-polling harness into a separate diagnostic decorator.
- **Complexity:** Large (staged incrementally) | **Regression Risk:** Medium.

---

#### H-03. `PluginImports.hpp` ELF / `PT_GNU_RELRO` Safety Bugs
- **Severity:** High | **Scope:** Local (`src/plugin/PluginImports.hpp`) | **Confidence:** High
- **Evidence:** [PluginImports.hpp:110-171](file:///home/justin/projects/hypr-bubble/src/plugin/PluginImports.hpp#L110-L171) (`writable_plugin_imports`):
  1. Ignores `dl_iterate_phdr` return value (`:145`): if no phdr matches `map->l_addr`, all raw GOT pointers are returned **unverified**.
  2. Rounds `PT_GNU_RELRO` `END` **down** (`(info->dlpi_addr + p_vaddr + p_memsz) & ~(PAGE - 1)` at `:156`), shrinking the protected range on sub-page RELRO layouts and misclassifying read-only RELRO slots as writable -> **SIGSEGV** on write; also ignores slot end (`address + sizeof(void*)`).
  3. Omits `DT_SYMENT`/`DT_RELAENT`/`DT_STRSZ` validation, assumes glibc relocated `d_ptr` (unlike hardened sibling `GotRedirect.cpp:22-120`), uses non-atomic `*slots[i] = ...` writes, and omits `clear()` at the top of `PluginImportOwnership::install()` (`:17-29`).
- **Proposed Solution:** If `CHyprglassCompat` is retired per **C-03**, retire `PluginImports.hpp` (or keep only test-only after fixing: check `dl_iterate_phdr(...) != 0`, round RELRO `END` *up*, validate dynamic table entry sizes, `clear()` in `install()`, and use `std::atomic_ref<void*>`).
- **Complexity:** Small | **Regression Risk:** Low.

---

#### H-04. ADR-0002 GLES Storage, Native Retention, VRAM Budget Accounting & Format-Symmetry Bugs
- **Severity:** High | **Scope:** Subsystem (`src/shader/`, `src/compositors/hyprland/{shader,workspace}/`) | **Confidence:** High
- **Evidence:**
  1. **Non-transactional depth reallocation & monotonic budget drift:** [GlesInstanceStorage.cpp:656-675,690-720](file:///home/justin/projects/hypr-bubble/src/shader/GlesInstanceStorage.cpp#L690-L720) (`prepare_output_depth`, `prepare_window_depth`) delete the old RBO *before* allocating the replacement (violating ADR-0002 OOM preservation), and `window_depth.allocated += bytes` (`:718`) is **never decremented** on deletion, causing `owned_budget_bytes()` to drift upward across resizes until false budget exhaustion.
  2. **Incomplete `Instance::abandon()` propagation:** [GlesRuntime.cpp:3083-3090](file:///home/justin/projects/hypr-bubble/src/shader/GlesRuntime.cpp#L3083-L3090) uses fragile `owner.use_count() == 2` and omits `owner->compute_device->abandon()` (unlike [GlesProgram.cpp:1221-1226](file:///home/justin/projects/hypr-bubble/src/shader/GlesProgram.cpp#L1221-L1226)); `Program::Impl::upload()` ([GlesProgram.cpp:1092-1156](file:///home/justin/projects/hypr-bubble/src/shader/GlesProgram.cpp#L1092-L1156)) skips per-object `gl_ok` before `glTexSubImage*`, and `discard_errors()` caps at 8 iterations.
  3. **Missing `gl::retain_native` & wide-format undercount in `SceneShader`:** [SceneShader.cpp:234-246,297-308](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/SceneShader.cpp#L234-L246) creates `state.black` and `state.publication` without `gl::retain_native()` yet releases with `gl::release_native()`, undercounts 7 wide 64-bpp formats by 2× at `:297`, and sizes `instance.initialize()` with old `publication` bytes before reallocation (`:255-264` vs `:288-309`).
  4. **Permanent VRAM budget leak on partial allocation:** [WorkspaceCaptureBuffers.cpp:301-339,482-529](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceCaptureBuffers.cpp#L301-L339) overwrites capture FBOs on retry without subtracting prior FBO bytes from `entry.allocated_bytes`.
  5. **Asymmetric `same_encoding` breaking 10-bit direct compositing:** [HyprShaderTarget.cpp:32-53](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/HyprShaderTarget.cpp#L32-L53) accepts `(XBGR8888, ABGR8888)` but rejects `(ABGR8888, XBGR8888)` and rejects 10-bit `XBGR2101010`/`XRGB2101010` vs `ABGR2101010`.
  6. **`DisturbanceAtlas.hpp`:** [DisturbanceAtlas.hpp:47-156](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/DisturbanceAtlas.hpp#L47-L156) checks `glGetError()` without draining pre-existing errors, lacks `ids.size() <= MAX_INTERACTIONS` clamp, and uploads zeros via `glTexSubImage2D` instead of `glClearBufferfv`.
- **Proposed Solution:** Allocate-then-swap for depth RBOs + live-size byte computation; explicit context-liveness flag shared with `compute::Device`; `gl::retain_native()` on `SceneShader` FBOs; RAII `BudgetedFramebuffer` handle in `WorkspaceCaptureBuffers`; single shared `gl::drm_bytes_per_pixel()` + symmetric `same_encoding()`; drain errors + clamp + `glClearBufferfv` in `DisturbanceAtlas`.
- **Complexity:** Medium | **Regression Risk:** Low.

---

#### H-05. `ContinuationConsumer` Post-Commit Rejection Bug, Mutate-After-Callback & Unsafe Destructor
- **Severity:** High | **Scope:** Subsystem (`src/shader/ContinuationConsumer.cpp`) | **Confidence:** High
- **Evidence:**
  - [ContinuationConsumer.cpp:696-702](file:///home/justin/projects/hypr-bubble/src/shader/ContinuationConsumer.cpp#L696-L702): After `accept_continuation()` succeeds, if `release_layers(committed())` triggers synchronous revocation (`m_revoke = true`), line 698 returns `false` **before** `m_tick.reset()`. `~Call()` (`:160`) then calls `retire_now()` (`:208-211`), invoking `reject_continuation()` and `reject_screen()` on an **already accepted and committed** tick!
  - [ContinuationConsumer.cpp:192-202](file:///home/justin/projects/hypr-bubble/src/shader/ContinuationConsumer.cpp#L192-L202): `release_layers()` invokes `m_host.release_layer(layer)` before clearing `draws[i].layer` and decrementing `m_bytes`.
  - [ContinuationConsumer.cpp:167](file:///home/justin/projects/hypr-bubble/src/shader/ContinuationConsumer.cpp#L167): `~ContinuationConsumer()` calls `retire()` -> `m_instance.release()` (`glDelete*`), unsafe on lost context unless callers manually invoke `abandon()` first (`HyprContinuationPresentation.cpp:144-146`).
- **Proposed Solution:** Commit `m_committed = 1 - m_committed; m_tick.reset(); ...` *immediately* after `accept_continuation()` succeeds; clear local slot/bytes *before* invoking `m_host.release_layer`/`retire_scope`; default `~ContinuationConsumer()` to `abandon()` (with debug `assert(m_retired)`).
- **Complexity:** Small | **Regression Risk:** Low.

---

#### H-06. Unchecked Magic Parameter Indices in `SSwarmModule` & `TrustedSwarm` / Effect-Specific Privilege Leaks
- **Severity:** High | **Scope:** Systemic (`src/compositors/hyprland/window/`, `src/shader/`, `src/wasm/`) | **Confidence:** High
- **Evidence:**
  - **Out-of-bounds / silent corruption hazard:** [SwarmLiveStyle.cpp:152-167](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/swarm/SwarmLiveStyle.cpp#L152-L167) copies parameter indices `[0, 17)` and `[50, 54)` with **zero bounds checks** and no name verification; any parameter addition/rename in `effects/swarm/effect.json` corrupts sprite metrics or indexes out of bounds.
  - **Bundled-origin privileges violating package-only contract ([package-only-runtime-plan.md:68](file:///home/justin/projects/hypr-bubble/docs/migration/package-only-runtime-plan.md#L68)):** `WindowProgramOrigin::TrustedSwarm` (`PackageWindowStyle.cpp:54-61,90-121,359-360,1650`) grants natural timing (`duration < 0`) and live parameter updates exclusively to Swarm; `WorkspaceScene::PlanetHop` (`Package.hpp:33`, `GlesRuntime.cpp:2449`) and `automatic_planet` (`WorkspaceTurn.hpp:95-99`) bake Planet Hop into generic runtime; `requires_fixed_close(Style::Liquid)` + `"recentered Liquid Close is unsupported"` leaks Liquid into `ShaderLiveStyle.cpp:44`; `ImportProfile::PaperOpenFiberProbe` + a **second Wasmtime `Engine` singleton** (`WasmRuntime.cpp:186-193,1171-1309`) leaks a private Paper benchmark probe into the production WASM runtime; and `WindowRenderer.cpp:1005-1017` hardcodes `BubbleWallpaper` (`src/compositors/hyprland/window/bubble/BubbleWallpaper.cpp`) as the generic stock lower-scene backdrop provider!
- **Proposed Solution:** Immediately replace `SwarmLiveStyle.cpp:164-165` with a precomputed name-derived mask + bounds checks. Promote natural timing (`timing: "natural"`) and live-mutable parameters into generic manifest capabilities; rename `WorkspaceScene::PlanetHop` -> `ItemCards` and relocate `BubbleWallpaper` -> `window/shared/StockLowerScene`; remove `PaperOpenFiberProbe` from production `WasmRuntime` (or move behind a test-only target). This also unlocks collapsing `ProductionStyles` to a single `SShaderModule` once Swarm's sprite atlas uses a generic asset hook.
- **Complexity:** Small (index fix) / Medium (generic capabilities) | **Regression Risk:** Low.

---

#### H-07. `WorkspaceTurn.hpp` (1,033L Header Template), Brittle `+ 1` Revision Coupling & File-Scope Globals Across Shader/Workspace Bridges
- **Severity:** High | **Scope:** Systemic (`src/workspace/`, `src/compositors/hyprland/{shader,workspace}/`) | **Confidence:** High
- **Evidence:**
  - [WorkspaceTurn.hpp](file:///home/justin/projects/hypr-bubble/src/workspace/WorkspaceTurn.hpp) (1,033L) + [WorkspaceInventory.hpp](file:///home/justin/projects/hypr-bubble/src/workspace/WorkspaceInventory.hpp) (307L) are unconstrained duck-typed header templates re-instantiated across 4 Hyprland workspace TUs for 1 production `TurnPort`.
  - **Brittle white-box `+ 1` revision assumptions:** [WorkspaceAnimation.cpp:2591,2667,3039](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceAnimation.cpp#L2591) and [WorkspaceStyleDispatch.cpp:219](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceStyleDispatch.cpp#L219) assert `revision() == old + 1`, silently breaking if any internal step ever bumps revision twice. Also `Impl::queue()` (`WorkspaceAnimation.cpp:2975-3080`) returns `bool` `false` at 7 sites in a `std::uint64_t` function, and `WorkspaceTurn.hpp:487-520,672-674,752-754` silently swallows `catch (...)`.
  - **File-scope mutable globals & dangling-view coupling:** [ShaderWallpaper.cpp:37,360-407,437-438](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/shader/ShaderWallpaper.cpp#L37) implements both `HyprEnvironment.hpp` and `HyprWallpaperSource.hpp::configured_wallpaper_namespace()` via raw globals `active_outputs` and `std::string_view source_namespace` pointing into `Impl::m_namespace`; [WorkspaceAnimation.cpp:306,467-468,1756](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceAnimation.cpp#L467-L468) keeps `output_submission` (holding `WP<>` + raw `CRenderContext*`) and `g_input_method_watcher` as file-scope globals never cleared in `finish_shutdown()` or `clear()`; [RuntimeProfiler.cpp:32,124-172](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/perf/RuntimeProfiler.cpp#L32) sets raw global `identity_port` *after* registering `m_stage`.
- **Proposed Solution:** Compile `WorkspaceTurn` in `src/workspace/WorkspaceTurn.cpp` behind a narrow `IWorkspaceTurnPort` interface; return `{ticket, revision}` structs instead of guessing `old + 1`; eliminate file-scope globals by passing explicit service pointers from `CPluginRuntime` (`EnvironmentService*`, member-owned `InputMethodWatcher`/`output_submission`, and `identity_port` initialized before listeners or passed explicitly).
- **Complexity:** Medium | **Regression Risk:** Low–Medium.

---

#### H-08. `RawGlState.hpp` Breaks Strict GLES 3.0 Linking, Fires ~200 GL Calls on Simple Blits/Clears & Duplicates State Guards 4×
- **Severity:** High | **Scope:** Systemic (`src/gl/`, `src/shader/`, `src/compute/`, `src/compositors/hyprland/`) | **Confidence:** High
- **Evidence:**
  - **GLES 3.0 link-contract break:** [RawGlState.hpp:10,414-420](file:///home/justin/projects/hypr-bubble/src/gl/RawGlState.hpp#L414-L420) includes `<GLES3/gl32.h>` and takes direct link-time addresses of ES 3.2 `gl*i` symbols, while [hyprland-detect.cmake:50-56](file:///home/justin/projects/hypr-bubble/tools/compositors/hyprland-detect.cmake#L50-L56) probes only GLES 3.0 and `GlesState.hpp` / `SlibsBackend.cpp` resolve them via `eglGetProcAddress`.
  - **~175–220 GL calls + `glthread` sync storms on narrow ops:** Every `CRawGlState` entry queries `GL_MAJOR_VERSION`/`GL_MINOR_VERSION`/`GL_EXTENSIONS` (linear scan on ES 3.0/3.1), `GL_MAX_DRAW_BUFFERS`, and saves/restores **all 8–16 draw-buffer slots** — even when [BubbleWallpaper.cpp:166](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/bubble/BubbleWallpaper.cpp#L166) only runs `glBlitFramebuffer`, [WorkspacePreviews.cpp:56](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspacePreviews.cpp#L56) only runs `glGenerateMipmap`, and [CloseSourceCrop.hpp:163](file:///home/justin/projects/hypr-bubble/src/gl/CloseSourceCrop.hpp#L163) only runs `glClearBufferfv`! Also caches `eglGetProcAddress` inside per-template-instantiation function-local statics (`RawGlState.hpp:112-133`) never invalidated on context change.
  - **4+ independent implementations:** `src/gl/RawGlState.hpp` (494L), `src/shader/GlesState.hpp` (595L), `src/compute/SlibsBackend.cpp:40-295`, `src/compute/FieldStorage.cpp:39-102` (plus `PackState` duplicated again in `NativeBackend.cpp:220-235`!).
- **Proposed Solution:** Replace `<GLES3/gl32.h>` direct references with a single non-templated, `EglContextId`-keyed `GlExtensionTable` in `src/gl/`; decompose `CRawGlState` into narrow composable RAII scopes (`TextureBindScope`, `BlitScope`, `ClearScope`, `RasterDrawScope` with opt-in `IndexedDrawBuffers`); migrate `WorkspacePreviews`, `BubbleWallpaper`, and `CloseSourceCrop` onto narrow scopes; and consolidate `GlesState`/`SlibsBackend`/`FieldStorage` onto shared `src/gl/` primitives.
- **Complexity:** Medium | **Regression Risk:** Medium (strong coverage in `RawGlStateTests`, `GlStorageTests`, `CloseSourceCropTests`).

---

#### H-09. Fragile WASM Package Build Pipeline, Global Header Rebuild Storms & Source-of-Truth Shader Scraping
- **Severity:** High | **Scope:** Systemic (`src/shader/Runtime.cmake`, `effects/{bubble,burn,cloth*,construction,liquid,paper-*,smoke,swarm}/`) | **Confidence:** High
- **Evidence:**
  - **Global rebuild storm:** [Runtime.cmake:124-127,190](file:///home/justin/projects/hypr-bubble/src/shader/Runtime.cmake#L124-L127) globs **every `.h`/`.hpp` in `src/`** (except `compositors/`) so touching any unrelated header (`src/perf/`, `src/workspace/`) serially re-executes all 11 `effects/{bubble,burn,cloth*,construction,liquid,paper-*,smoke,swarm}/build.sh` scripts from scratch inside `mktemp -d` with zero `.o` caching and zero `.d` depfiles.
  - **Inconsistent flags & CMake bypass:** All 12 `build.sh` hardcode `-std=c++23` vs host `-std=c++26`, mix `-O2`/`-O3`, omit `--gc-sections`/`--fatal-warnings`/`wasm-cxx-no-io.cpp` on several scripts, and invoke raw `${CXX:-c++} -lpng` / `pkg-config cairo libpng` (`construction/build.sh:13`, `swarm/build-atlas.sh:12`), bypassing CMake's vendored `FetchContent` `libpng`.
  - **Source-of-truth inversion:** `effects/bubble/shaders.py` (40+ brittle exact multi-line `str.replace()` patches), `effects/burn/stage.py` (regex-extracting `R"GLSL(...)GLSL"` from C++ `BurnShaders.hpp`), and `effects/smoke/stage.py` (`assert old in text` rewriting 47 uniforms) synthesize production shaders from test-only native directories.
- **Proposed Solution:** Replace the 12 bash scripts with a unified CMake function `hyprimate_add_wasm_package(...)` using per-package object directories, `-MMD -MF` depfiles, uniform WASI C++26 flags, and CMake host targets for asset bakers. Invert shader ownership so `effects/{bubble,burn,cloth*,construction,liquid,paper-*,smoke,swarm}/` (or shared `.glsl` kernels with simple preambles) are the canonical shader sources with zero regex patching.
- **Complexity:** Large | **Regression Risk:** Medium.

---

#### H-10. Profiling & Packaging Defects (`LiveProfiler` 7.2 MiB + Lock/IO, `GpuTimer` Disjoint Clobber + 4-Slot Leak, `GpuStopwatch` `noexcept` Throw, Missing `INSTALL_RPATH` & `-fno-gnu-unique`)
- **Severity:** High | **Scope:** Systemic (`src/perf/`, Build/Packaging) | **Confidence:** High
- **Evidence:**
  1. **`LiveProfiler.cpp`:** [LiveProfiler.cpp:54-137,517-590](file:///home/justin/projects/hypr-bubble/src/perf/LiveProfiler.cpp#L54-L137) allocates a **~7.2 MiB** `State` retained permanently after `stop()`, holds its global `std::mutex` across synchronous `/proc/self/statm` `fopen`/`fscanf` I/O and full JSON percentile sorting (stalling both compositor and WASM worker threads), performs unguarded `NaN` addition in `worker_overload()`, and stores unowned `std::string_view` in `OutsideInterval::operation`.
  2. **`GpuTimer.cpp`:** [GpuTimer.cpp:106-115,295-299](file:///home/justin/projects/hypr-bubble/src/perf/GpuTimer.cpp#L106-L115) calls `gpu_status(session, GpuStatus::Available)` on **every `GpuScope`** (acquiring `LiveProfiler`'s global mutex per draw AND immediately overwriting `GpuStatus::Disjoint` back to `Available`), permanently leaks its 4 fixed context slots after 4 destroyed/reset EGL contexts, and relies on link-time symbol spoofing in `GpuTimerTests.cpp`.
  3. **`GpuStopwatch.cpp`:** [GpuStopwatch.cpp:45-124](file:///home/justin/projects/hypr-bubble/src/perf/GpuStopwatch.cpp#L45-L124) performs heap allocations (`std::map`/`std::vector`) inside `noexcept` ctor/dtor (`std::terminate` risk on OOM), ignores `EGLDisplay`/`GLsync`/`GL_GPU_DISJOINT_EXT`, and conflicts with `GpuTimer`'s active query.
  4. **Packaging & `dlclose` hazards:** [hyprland.cmake:145-178](file:///home/justin/projects/hypr-bubble/tools/compositors/hyprland.cmake#L145-L178) omits `INSTALL_RPATH "$ORIGIN/wasmtime"` (breaking `cmake --install` for `libwasmtime.so`); `planet-depth`, `planet-package`, and `swarm-sprite-assets` omit `-fno-gnu-unique` and `-frtti` (causing GCC `STB_GNU_UNIQUE` hot-reload `dlclose` retention), and `shader-wasm` omits `-frtti`; `flake.nix` duplicates `libwasmtime.so` and omits explicit `pkgs.cairo`; `fetch_wasm_sdks.cmake:138` rejects `lib64`/multiarch Wasmtime paths.
- **Proposed Solution:** Move `/proc` I/O and JSON sorting outside `LiveProfiler`'s lock and dynamically allocate active rows / `OutputTiming` (cutting 7.2 MiB -> <500 KiB); fix `GpuTimer` to preserve `Disjoint` and reclaim `EGL_BAD_CONTEXT` slots; retire `GpuStopwatch`; centralize `-frtti -fno-gnu-unique` in a single `hyprimate-plugin-options` `INTERFACE` target; add proper `install(TARGETS hyprimate ...)` with `INSTALL_RPATH "$ORIGIN/wasmtime"`.
- **Complexity:** Medium | **Regression Risk:** Low.

---

#### H-11. `PaperCrumple.cpp` Unprefixed Per-Substep `std::getenv`, ODR Violation & Silent Host-vs-WASM Solver Divergence
- **Severity:** High | **Scope:** Subsystem (`src/window/paper/`) | **Confidence:** High
- **Evidence:**
  - [PaperCrumple.cpp:106-120,281,548,570,581](file:///home/justin/projects/hypr-bubble/src/window/paper/PaperCrumple.cpp#L106-L120): `TUNE()` polls unprefixed env vars (`CURVE`, `HEADROOM`, `DWELL`, `PRESS_START`, `LEAD`) via `std::getenv`/`std::atof` on **every 240+ Hz native substep** (`DWELL=1` triggers division by zero at `:558,571`) while compiling out on `__wasi__`.
  - [PaperCrumple.cpp:515-521,684-690,951-960](file:///home/justin/projects/hypr-bubble/src/window/paper/PaperCrumple.cpp#L515-L521) vs [effects/paper-crumple/build.sh:14](file:///home/justin/projects/hypr-bubble/effects/paper-crumple/build.sh#L14) vs [paper/Style.cmake:131-136](file:///home/justin/projects/hypr-bubble/src/window/paper/Style.cmake#L131-L136): Production WASM enables `-DHYPRIMATE_PAPER_COMPACT_CLOSE_CONTACT` (halving Close solver 240->120 Hz, 32->20 sweeps, `Compact` contacts), `hyprimate-core` disables it (so host tests test a **different Close solver** than production!), and `paper-close-cost` compiles `PaperCrumple.cpp` WITH the macro while ALSO linking `hyprimate-core` WITHOUT it (ODR violation!).
- **Proposed Solution:** Replace `TUNE()` with `constexpr double` constants. Promote compact Close fade-out to an unconditional uniform behavior (or a runtime `PaperParams::compact_close_fade` field) and remove the duplicate `PaperCrumple.cpp` entry in `paper/Style.cmake:132`.
- **Complexity:** Small | **Regression Risk:** Low–Medium.

---

#### H-12. Cloth WASM State-Machine Fork & Undefined-Behavior `-D__SSE2__=1` Fake `xmmintrin.h` Shim
- **Severity:** High | **Scope:** Subsystem (`src/window/cloth/`, `effects/cloth*/`) | **Confidence:** High
- **Evidence:**
  - [effects/cloth*/build.sh:12](file:///home/justin/projects/hypr-bubble/effects/cloth/build.sh#L12) passes `-msimd128 -D__SSE2__=1 -I"$PACKAGE"` on `--target=wasm32-wasi` to spoof `ClothSolver.cpp` / `ClothHingeSimd.hpp` into including a fake `effects/cloth/xmmintrin.h` (UB `[lex.name]`, breaks if WASI libc++ branches on `__SSE2__`, leaves ARM64 scalar).
  - [effects/cloth/simulation.cpp:43-425](file:///home/justin/projects/hypr-bubble/effects/cloth/simulation.cpp#L43-L425) forks ~300 LOC of `ClothFlutter`/`ClothPlayback` (`// Keep them in step`), duplicating a latent `BASE_SEED` reset bug (`:314`, `ClothFlutter.cpp:272`); `CMakeLists.txt:187-198` omits `-ffp-contract=off` on `SheetFrame.cpp` while WASM enables it.
- **Proposed Solution:** Replace `-D__SSE2__=1` + fake `xmmintrin.h` with a portable internal `Float4` trait in `ClothHingeSimd.hpp` dispatching cleanly on `__wasm_simd128__` / `__SSE2__` / `__ARM_NEON`; extract a thread-free `ClothMovementPlayback` shared by WASM and oracle (or retire `ClothFlutter`/`ClothWorkers`); align `-ffp-contract=off` on `SheetFrame.cpp`.
- **Complexity:** Medium | **Regression Risk:** Low.

---

#### H-13. Double Manifest Disk-Load + JSON Round-Trip, `MappedParametersCache` NaN Thrash & Cross-Domain `BackendParameters.hpp` Leak
- **Severity:** High | **Scope:** Systemic (`src/window/BackendParameters.hpp`, `src/shader/BackendSelection.hpp`, `PluginRuntime.cpp`, `WorkspaceStyleDispatch.cpp`) | **Confidence:** High
- **Evidence:**
  - **ADR-0001 breach:** [PlanetPackage.cpp:7](file:///home/justin/projects/hypr-bubble/src/workspace/planet_hop/PlanetPackage.cpp#L7) and [WorkspaceStyleDispatch.cpp:3](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceStyleDispatch.cpp#L3) include `"window/BackendParameters.hpp"` because workspace parameter mapping lives in `src/window/`.
  - **Double full disk load + JSON round-trip:** Both [PluginRuntime.cpp:90-92](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/PluginRuntime.cpp#L90-L92) and [WorkspaceStyleDispatch.cpp:106-135](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceStyleDispatch.cpp#L106-L135) call `mapped_parameters_json()` -> `load_package()` (reads WASM/PNG/shaders from disk) -> serialize to JSON string -> pass string to `prepare_window_selection()` / `prepare_scene_program()`, which **reloads the entire package from disk a second time** and re-parses the JSON!
  - **`MappedParametersCache` NaN thrash:** [BackendParameters.hpp:131-173](file:///home/justin/projects/hypr-bubble/src/window/BackendParameters.hpp#L131-L173) compares `shader::Value` via IEEE `==`, causing permanent 100% cache misses on `NaN`. Also `window_backend_duration_ms()` (`:512-549`) lets `Liquid`/`Cloth`/`Burn` bypass `std::isfinite` & `> 0` (returning `+inf`), and `FallbackLatch::m_warned` (`BackendSelection.hpp:181-199`) is 100% redundant with `m_faulted`.
- **Proposed Solution:** Move `BackendParameters` to `src/shader/` (split window/workspace); pass `std::span<const std::pair<std::string_view, shader::Value>>` directly into `prepare_window_selection` / `prepare_workspace_program` on the single loaded `Package` (eliminating `MappedParametersCache`, the duplicate disk load, and heap-string JSON round-tripping); delete dead `Backend::Native` / `allows_native_fallback` / `FallbackLatch::m_warned` scaffolding; unify duration sanitization.
- **Complexity:** Medium | **Regression Risk:** Low–Medium.

---

#### H-14. Unsequenced Stateful RNG Draws & Dual-Target `#ifdef` Divergence Leaving Production WASM Paths Untested on Native
- **Severity:** High | **Scope:** Systemic (`src/window/{burn,bubble,swarm}/`) | **Confidence:** High
- **Evidence:**
  - **Unsequenced RNG UB/divergence:** [BurnGroundMovement.cpp:270](file:///home/justin/projects/hypr-bubble/src/window/burn/BurnGroundMovement.cpp#L270) (`.spin = (DRAW() < .5 ? -1 : 1) * (1.5 + DRAW() * 5)`) and [BubbleMotion.cpp:57](file:///home/justin/projects/hypr-bubble/src/window/bubble/BubbleMotion.cpp#L57) (`draw01() + draw01() + draw01() + draw01()`) invoke stateful RNG calls as unsequenced operands—known to flip evaluation order between native GCC and WASI Clang (as `Bubble.cpp:181-186` explicitly warns elsewhere!).
  - **Production WASM code untested on native:** `CBurnGround`'s dirty bounding box (`cell_left..cell_bottom`, [BurnGround.hpp:66-78](file:///home/justin/projects/hypr-bubble/src/window/burn/BurnGround.hpp#L66-L78)) is `#if defined(__wasm32__)`-only (never exercised by native `burn-ground-tests`, and bounds never shrink as cells heal); `Swarm` defaults `HYPRIMATE_SWARM_MATH_MODE` to `0` on native vs `5` on `__wasi__` ([Swarm.hpp:9-19](file:///home/justin/projects/hypr-bubble/src/window/swarm/Swarm.hpp#L9-L19)), leaving mode 5's axis-cull + batched loop (and its unguarded 11.2 KB stack C-arrays relying implicitly on `HASH_SIDE >= 3`) unexecuted in `swarm-tests`.
- **Proposed Solution:** Bind every RNG draw to its own `const double` statement; run `CBurnGround` dirty bounds (shrinking on heal) and `Swarm` axis-cull/batch logic identically on both host and WASM (limiting `#ifdef` strictly to storage type and `hyprimate_swarm_hypot_batch`), and add `static_assert(HASH_SIDE >= 3)` + `std::array`.
- **Complexity:** Small | **Regression Risk:** Low.

---

#### H-15. `src/wasm/` Concurrency, `noexcept` Termination, Single-Shot CAS Contention & ODR Defects
- **Severity:** High | **Scope:** Subsystem (`src/wasm/`) | **Confidence:** High
- **Evidence:**
  - **`noexcept` crash + premature revocation:** [WasmRuntime.cpp:1974-1990](file:///home/justin/projects/hypr-bubble/src/wasm/WasmRuntime.cpp#L1974-L1990) marks `Instance::cancel_worker()` `noexcept` while returning `std::unexpected(std::string(...))` (throws `std::bad_alloc` -> `std::terminate`), and revokes `publication_receipts` (`:1977-1984`) *before* verifying the owning thread (`:1987`). Also dead unassigned `executed` variable at `:1718,1889`.
  - **Spurious single-shot CAS rejections:** [WasmRuntime.cpp:990-998](file:///home/justin/projects/hypr-bubble/src/wasm/WasmRuntime.cpp#L990-L998) (`StoreReservation::try_acquire`) and [WindowWorker.cpp:102-106](file:///home/justin/projects/hypr-bubble/src/wasm/WindowWorker.cpp#L102-L106) (`reserve_staging`) use single-shot `compare_exchange_strong` without a `while` loop, falsely rejecting valid animations whenever a worker lane concurrently decrements the counter!
  - **Uninterruptible double `sleep_until` in `Lane::run()`:** [WindowWorker.cpp:333-336,357-361](file:///home/justin/projects/hypr-bubble/src/wasm/WindowWorker.cpp#L333-L361) calls `std::this_thread::sleep_until(last_start + StartSpacing)` twice in one iteration (~2.08 ms), blocking plugin `stop()` and urgent Close preemption; also compiles `HYPRIMATE_WORKER_TIMING_TRACE` (`:389-413`) unconditionally into release builds.
  - **Duplicate TU / ODR violation in tests:** [Wasm.cmake:80-83](file:///home/justin/projects/hypr-bubble/src/wasm/Wasm.cmake#L80-L83) and [Runtime.cmake:372-380](file:///home/justin/projects/hypr-bubble/src/shader/Runtime.cmake#L372-L380) compile `src/wasm/WindowWorker.cpp` directly with `-DHYPRIMATE_WORKER_TEST_HOOK` into executables that ALSO link `shader-wasm` (which archives `WindowWorker.cpp` *without* the macro).
- **Proposed Solution:** Add standard `while (current < Limit)` CAS retry loops in `try_acquire()` and `reserve_staging()`; return `std::expected<void, std::string_view>` (or check thread first & drop `noexcept`) in `cancel_worker()`; replace uninterruptible `sleep_until` with timed condvar/futex wait woken by `wake->notify()` and eliminate the duplicate sleep; replace `#ifdef HYPRIMATE_WORKER_TEST_HOOK` ODR shadowing with an optional test-hook struct or separate `shader-wasm-test` library; decompose the 265-line `Lane::run()`.
- **Complexity:** Small–Medium | **Regression Risk:** Low.

---

#### H-16. `src/compute/` Per-Dispatch GL Readback/Completeness Stalls & Unchecked Driver Errors
- **Severity:** High | **Scope:** Subsystem (`src/compute/`) | **Confidence:** High
- **Evidence:**
  - [NativeBackend.cpp:269-282](file:///home/justin/projects/hypr-bubble/src/compute/NativeBackend.cpp#L269-L282): `NativeBackend::submit()` executes **6× `glGetIntegeri_v` per output image on every single compute dispatch** to read back the `glBindImageTexture` it just executed.
  - [SlibsBackend.cpp:306,319](file:///home/justin/projects/hypr-bubble/src/compute/SlibsBackend.cpp#L306): `submit_raster()` calls `glIsTexture` per output AND `glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)` on **every single raster dispatch** despite `Device::prepare` having already run `preflight_outputs()` for that format tuple and `Batch::dispatch` having verified live ownership!
  - [Device.cpp:250-258](file:///home/justin/projects/hypr-bubble/src/compute/Device.cpp#L250-L258) assigns `GLint` GL queries into `unsigned` without `std::max(..., 0)` (unlike `SlibsBackend.cpp:30`), `FieldStorage.cpp:145-152` delays `drain_retirements()` so `statistics().live_bytes` stays stale after `Field::abandon()`, and `Device::prepare()` (`:352,358`) compiles every kernel 2–3× (validation shader + target backend).
- **Proposed Solution:** Gate per-dispatch `glGetIntegeri_v` / `glIsTexture` / `glCheckFramebufferStatus` readback validation to first-use per `(program, format_tuple)` or debug/diagnostics builds (preserving the full cold-start `NativeBackend::probe()` and `preflight_outputs()` contracts); guard GL integer queries with `std::max(..., 0)`; drain retirements in `Device::release()` and account `live_bytes` cleanly.
- **Complexity:** Small | **Regression Risk:** Low (covered by `compute-tests`, `compute-es30-tests`, `compute-es31-tests`).

---

#### H-17. Broken Public SDK Staging & Unnecessary `libcairo` Runtime Dependency in `hyprimate.so`
- **Severity:** High | **Scope:** Subsystem (`sdk/`, `src/window/swarm/`) | **Confidence:** High
- **Evidence:**
  - **Broken SDK staging:** [stage-package-sdk.cmake:27,38](file:///home/justin/projects/hypr-bubble/tools/stage-package-sdk.cmake#L27-L38) compiles `sdk/validate.cpp` with `-std=c++23` and **omits `-I "${root}/sdk/include"`** (required by `GlesRuntime.hpp:21` and `WindowLifecycle.hpp:6`), and omits `hyprimate_continuation_v1.h`, `hyprimate_screen_layer_v1.hpp`, and `wasm-cxx-no-io.cpp` from staged headers; [sdk/build-package.py:60-80](file:///home/justin/projects/hypr-bubble/sdk/build-package.py#L60-L80) omits `-fno-use-cxa-atexit`, `wasm-cxx-no-io.cpp`, and `--gc-sections` for C++ guests; `sdk/README.md:93` still claims packages are opt-in.
  - **Unnecessary `libcairo` in `hyprimate.so`:** [swarm/Style.cmake:40-45](file:///home/justin/projects/hypr-bubble/src/window/swarm/Style.cmake#L40-L45) links `PkgConfig::SWARM_CAIRO` (pulling fontconfig/freetype/pixman/xcb) into `hyprimate.so` **solely** so [SwarmAtlas.cpp:1-112](file:///home/justin/projects/hypr-bubble/src/window/swarm/SwarmAtlas.cpp#L1-L112) can decode one PNG and draw one white square + one white circle — after which [SwarmLiveStyle.cpp:90-97](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/window/swarm/SwarmLiveStyle.cpp#L90-L97) byte-swaps the entire 1.47 MB buffer from Cairo `ARGB32` back to `RGBA8` (while `libpng` is already a project dependency!).
- **Proposed Solution:** Build `hyprimate-validate` as a first-class CMake target, stage all 7 SDK headers + `wasm-cxx-no-io.cpp`, and wire `sdk/tests/standalone.sh` into CTest. Replace Cairo in `SwarmAtlas.cpp` with `libpng` + a 40-line RGBA8 resampler & SDF circle/square fill (eliminating `libcairo` from `hyprimate.so` and the 1.47 MB byte-swap).
- **Complexity:** Small (SDK) / Medium (Cairo removal) | **Regression Risk:** Low.

---

### Medium Findings

#### M-01. Dead Legacy Window Rendering & Fallback Machinery Still Compiled into `hyprimate.so`
- **Severity:** Medium | **Scope:** Subsystem (`src/compositors/hyprland/window/`, `src/window/shared/`) | **Confidence:** High
- **Evidence:** [hyprland.cmake:92-93](file:///home/justin/projects/hypr-bubble/tools/compositors/hyprland.cmake#L92-L93) compiles `SheetRenderer.cpp` (only its 10-line `sheet_canvas_quad()` is called at `WindowAnimationPass.cpp:407`; `CSheetShade`/`render_sheet()` are dead) and `SolidFill.cpp` (0 callers) into `hyprimate.so`; `SSharedStyleResources`, `VisualCache::{buffers,scratch_buffers}` (6 unused vectors per animated window), `PluginRuntime::warm_style()`, `allow_native_fallback`/`backend_faulted` latches, `AnimationTransformer.cpp:695-934`'s always-false `BLUR_MASK`, `BubbleWallpaper`'s legacy `!m_stock`/`m_workspace_source` branches, and [src/window/shared/EdgeStyleConfig.hpp](file:///home/justin/projects/hypr-bubble/src/window/shared/EdgeStyleConfig.hpp) (0 references repo-wide) are all dead. Also `CMakeLists.txt:21` exposes dead `HYPRIMATE_ENABLE_WASM` option (`Wasm.cmake:6-8` fatally aborts if `OFF`), leaving ~150 lines of unreachable `#ifdef HYPRIMATE_ENABLE_WASM` branches.
- **Proposed Solution:** Inline `sheet_canvas_quad()` into `WindowAnimationPass.cpp`, delete the dead files/fields/latches/option, and move test-only `BubbleLiveStyle`/`BubbleVestige`/`SwarmRenderer`/`SwarmSurface` under `tests/`.
- **Complexity:** Medium | **Regression Risk:** Low.

---

#### M-02. `ContinuationBroker` Mixed-Clock Skew, ~1.8 MB Eager `[256]` Arrays & Post-`shutdown()` Gaps
- **Severity:** Medium | **Scope:** Subsystem (`src/window/ContinuationBroker.cpp`, `HyprContinuationOutputImpl.hpp`) | **Confidence:** High
- **Evidence:**
  - [ContinuationBroker.cpp:229,444,463,488,507,599,629](file:///home/justin/projects/hypr-bubble/src/window/ContinuationBroker.cpp#L229) calls real `steady_clock::now()` directly while `expire(w.time)` (`:698-715`) compares injected `w.time` against deadlines stamped with real `steady_clock::now()`; copy-pastes `WindowAnimationClock.cpp` at `:754-762`; omits `m->stopped` checks in `begin_owner_detach`/`commit_*`; leaks `<mutex>` into `Package.hpp` via `ContinuationFacts.hpp::PublicationReceipt`.
  - Eagerly allocates `Producer[256]` (~800 KB) in `ContinuationBroker` + 4 parallel `[256]` arrays (~1+ MB) in `HyprContinuationOutputImpl.hpp:110-145` + 147 KB per `Aggregate` (and 768-element stack array in `ContinuationConsumer.cpp:242`) even when zero continuations are configured, linearly scanning all 256 slots on every tick.
- **Proposed Solution:** Thread explicit `Clock::time_point now` into all mutating methods; lazily allocate/index active producers (`std::bitset<256>` + shared per-declaration `RecordLane` schema -> idle footprint ~800 KB -> ~4 KB); guard post-`shutdown()` methods; split `PublicationReceipt` into its own header.
- **Complexity:** Medium | **Regression Risk:** Low–Medium.

---

#### M-03. Monolithic Config Codegen (3,293L), Duplicate Validator Lambdas & Schema Drift
- **Severity:** Medium | **Scope:** Systemic (`config/`, `tools/generate_config.py`) | **Confidence:** High
- **Evidence:** [hyprland_config_generated.hpp](file:///home/justin/projects/hypr-bubble/config/generated/hyprland_config_generated.hpp) (1,928L header-only) emits ~65 duplicated heap-allocated `std::function` choice validators and one 340-term `if (!addConfigValueV2(...) || ...)` chain; [config_parse_generated.hpp](file:///home/justin/projects/hypr-bubble/config/generated/config_parse_generated.hpp) (755L) re-parses all ~340 settings on every `props_refreshed`; `generate_config.py` hardcodes duplicate style lists, reverses inheritance direction for Swarm, creates asymmetric `.shared` structs (`move.shared.effect` vs `open.effect`), emits collision-prone unqualified enums (`Variant`, `Shape`, `Side`), and leaves stale descriptions in `settings.json` (omitting Swarm and Lava as package-only).
- **Proposed Solution:** Emit a data-driven registration table + shared choice-validator helper in a compiled `.cpp` TU; derive style lists from `settings.json`, qualify enum names by style prefix, use `config/generated/` directly without CMake `copy_if_different`, and update stale descriptions.
- **Complexity:** Medium | **Regression Risk:** Low (guarded by `ConfigInheritanceTests` + `test_config_generator.py`).

---

#### M-04. God-Object State & Re-Entrancy Seams in `PackageWindowStyle`, `AnimationTransformer`, `AnimationCloseRenderer` & `HyprWindowPort`
- **Severity:** Medium | **Scope:** Subsystem (`src/compositors/hyprland/window/`) | **Confidence:** High
- **Evidence:** `SPackageWindowState` has 43 flat fields (`close()` manually copies 7 `accepted_worker_*` fields across a full reset, `PackageWindowStyle.cpp:668-694`); `AnimationTransformer::transform()` is 455 lines; `AnimationCloseRenderer::draw_item()` is 360 lines with 7 overlapping mode booleans on `CloseRenderGuard`; `AnimationTransformer.cpp:278-314` loops `pending[8]` capturing raw `this` without a `CallbackLifetime::Ticket`; `HyprWindowPort.cpp:57-72` iterates `m_privacy_owners` while invoking callbacks; `WindowAnimationPass.cpp:450-457` dereferences `close_guard->pose->pre_blur` unguarded; and `HyprWindowIdentity.cpp` mutates/allocates inside `const` methods.
- **Proposed Solution:** Replace `CloseRenderGuard`'s 7 mode booleans with a typed `std::variant`; group `SPackageWindowState` into explicit sub-structs (`WorkerHandoffState`, `PlainTimingState`, etc.); split `transform()` and `draw_item()`; snapshot handles before iterating `m_privacy_owners` and guard `stock_best_effort_draw` with a `CallbackLifetime::Ticket` (or hoist present-listening to `CHyprWindowPort` keyed by `Handle`).
- **Complexity:** Medium | **Regression Risk:** Low–Medium.

---

#### M-05. Monolithic `PackageValidation.cpp` (1,165L), Hot-Loop `std::regex`, Triple GLSL Scanners & Context-Free Parse Errors
- **Severity:** Medium | **Scope:** Subsystem (`src/shader/`) | **Confidence:** High
- **Evidence:** [PackageValidation.cpp:402-1566](file:///home/justin/projects/hypr-bubble/src/shader/PackageValidation.cpp#L402-L1566) performs 4 duplicated checks (`first_owner_extent`, `ordinary_end`, `continuation_wallpaper`, `compute::sample_source`), constructs `std::regex` inside hot loops (`:385,1430-1431`), maintains a 3rd independent GLSL scanner alongside `GlesProgram.cpp:548-728` and `KernelSource.cpp:39-72`, and `Package.cpp:32-58` emits generic errors without JSON paths.
- **Proposed Solution:** Split `validate()` into cohesive phase functions, share `GlesProgram`'s zero-regex `ShaderTokens` lexer with `PackageValidation.cpp` (removing all `std::regex`), and thread a `JsonPath` stack into `Package.cpp` error formatting.
- **Complexity:** Medium | **Regression Risk:** Low.

---

#### M-06. Diverged `spring_curve` Duplicate, Planet Scene Math Duplication & 4× Depth-PNG Memory Bloat
- **Severity:** Medium | **Scope:** Subsystem (`src/workspace/`, `src/compositors/hyprland/workspace/`) | **Confidence:** High
- **Evidence:** [WorkspaceSpring.cpp:42-76](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/WorkspaceSpring.cpp#L42-L76) (used live by `Lava` and native-timed workspace packages) duplicates [PlanetSpring.cpp:9-73](file:///home/justin/projects/hypr-bubble/src/compositors/hyprland/workspace/planet_hop/PlanetSpring.cpp#L9-L73) while missing 3 bug fixes (`isfinite`/`<=0` guard, cubic Taylor short-time takeoff expansion, overdamped `1/OMEGA` bracketing, and `damping >= 0` clamp); `PlanetPackageScene.hpp` duplicates neighbor-tint and floating-window tangent math from test-only `PlanetGlRenderer.cpp`; [PlanetPackage.cpp:12-50](file:///home/justin/projects/hypr-bubble/src/workspace/planet_hop/PlanetPackage.cpp#L12-L50) expands 8-bit depth PNGs 4× to RGBA8 (up to 64 MiB) and silently drops `read_depth_image` errors.
- **Proposed Solution:** Unify `spring_curve` in `WorkspaceSpring` using `PlanetSpring`'s hardened implementation; share Planet scene math in `PlanetScene.{hpp,cpp}`; support `R8` depth textures and surface load errors cleanly.
- **Complexity:** Small–Medium | **Regression Risk:** Low.

---

#### M-07. Misplaced Diagnostics Harnesses, Uncached Release `std::getenv` & Unconditional `stderr` I/O
- **Severity:** Medium | **Scope:** Systemic (`src/perf/`, `src/shader/`, `src/compositors/hyprland/`) | **Confidence:** High
- **Evidence:** [SmokeEvidence.hpp:11](file:///home/justin/projects/hypr-bubble/src/perf/SmokeEvidence.hpp#L11) includes `window/WindowAnimationFacts.hpp` (inverting `src/perf/ -> src/window/`); [WorkerReceiptMarker.hpp](file:///home/justin/projects/hypr-bubble/src/perf/WorkerReceiptMarker.hpp) shares `inline thread_local` globals across 3 libraries; uncached `std::getenv("HYPRIMATE_CLOTH_RESIZE_TRACE")` runs on **every frame in release builds** (`AnimationTransformer.cpp:935`, `WindowRenderer.cpp:1100`, `GlesWindowLifecycle.cpp:1326`); ~500 lines of `#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS` (matching literal `"pressure"` + `glFinish()`) and 85 lines of `HYPRIMATE_BURN_TAIL_COST` live inline in `GlesRuntime.cpp` / `ContinuationConsumer.cpp`; unconditional `fprintf(stderr, ...)` executes in release paths (`HyprContinuationPresentation.cpp:343,416,425`, `HyprStockContinuationOutput.cpp:176,383`).
- **Proposed Solution:** Relocate evidence/barcode harnesses to `src/diagnostics/`, gate or remove `HYPRIMATE_CLOTH_RESIZE_TRACE` and `stderr` witness prints behind `HYPRIMATE_DIAGNOSTICS` / `LOG(Log::DEBUG, ...)`, and extract inline `SMOKE`/`BURN`/`CLOSE_GUARD_PROBE` blocks behind an optional observer hook.
- **Complexity:** Small–Medium | **Regression Risk:** Low (verify nested test harnesses enable `HYPRIMATE_DIAGNOSTICS=ON` where needed).

---

#### M-08. Per-Frame GL Extension Enumeration, Allocation Churn & `.rodata` Bloat in `src/shader/`
- **Severity:** Medium | **Scope:** Local (`src/shader/`) | **Confidence:** High
- **Evidence:** [GlesRuntime.cpp:60-73,2665](file:///home/justin/projects/hypr-bubble/src/shader/GlesRuntime.cpp#L60-L73) calls `glGetIntegerv(GL_NUM_EXTENSIONS)` and loops over every extension with `glGetStringi` on **every `render_impl()` call**; [PresentationTracker.hpp:18,43-44](file:///home/justin/projects/hypr-bubble/src/shader/PresentationTracker.hpp#L18) reassigns `std::vector<std::byte>` on every owner draw; `expand_screen_layers()` (`Package.cpp:870-927`) compiles identical GLSL programs multiple times across placements; [GlesInstanceStorage.cpp:12](file:///home/justin/projects/hypr-bubble/src/shader/GlesInstanceStorage.cpp#L12) emits a 128 KiB `constexpr` zero array into `.rodata`; and [ShaderSource.cpp:99,106](file:///home/justin/projects/hypr-bubble/src/shader/ShaderSource.cpp#L99) hardcodes `lowp sampler2D` contradicting `precision highp sampler2D;` (`:32`).
- **Proposed Solution:** Cache `primitives_generated_query` in `Limits::query()`, reuse vector capacity in `PresentationTracker`, deduplicate identical `(vertex, fragment)` programs in `GlesProgram`, move `ZEROS` to BSS / FBO clear, and drop explicit `lowp` in `ShaderSource.cpp`.
- **Complexity:** Small | **Regression Risk:** Low.

---

#### M-09. Memory/Stack Bloat & Algorithmic Hotspots in Cloth & Paper Simulation Models
- **Severity:** Medium | **Scope:** Subsystem (`src/window/{cloth,paper}/`) | **Confidence:** High
- **Evidence:**
  - **Cloth:** Every WASM Cloth instance reserves **32 MiB linear memory + 8 MiB shadow stack** (`effects/cloth*/build.sh:25-26`) due to an unused 40-slot ring (3.12 MiB BSS in `cloth`), 78 KB by-value `rest_grid()` copies per frame (`ClothCommon.hpp:40`), 234 KB stack `graph` (`ClothSolver.cpp:380`), 91 KB `make_solver` stack arrays, 52 KB `planes` on stack every step (`ClothSolver.cpp:549`), and 192 KB stack arrays in `SheetFrame.cpp:232-265`. Also `solve_edges()` is scalar despite already being conflict-free level-batched (`ClothSolver.cpp:426-444`), and AoS `Point` forces 32 gather/scatter ops per 4 hinges.
  - **Paper:** [PaperInteractionHandoff.hpp:107-163](file:///home/justin/projects/hypr-bubble/src/window/paper/PaperInteractionHandoff.hpp#L107-L163) allocates 15 KB on stack and computes **3 full 15 KB FNV-1a hashes (45 KB)** + constructs a `PaperInteraction` validator on **every Move/Resize frame**; `PaperTopology::split_edge`/`collapse_split` runs full O(E log E) `rebuild()` per single edge; `PaperCrumple::frame()` runs `3*F` binary searches every frame because `Topology` hides `face_edges_` and lacks a generation stamp; `project_bends()` makes ~10,000+ scalar `hyprimate_math_atan2` Wasmtime FFI calls/tick instead of `hyprimate_math_batch()`.
  - **Retired native workers:** `ClothWorkers.cpp:111` wakes every 2 ms polling `use_count() != 1`; `ClothSimulation.cpp:91` busy-sleeps 1 ms; `PaperWorkers.cpp:191-194` reads `run->load.kind`/`seed` **after moving from `run->load`**.
- **Proposed Solution:** Return `const SheetGrid&` from `rest_grid()`, shrink `cloth` ring 40->8 slots, move large arrays off stack (shrinking WASM stack 8 MiB->512 KB and initial memory 32->8 MiB), add `solve_edges4()`; refactor `PaperInteractionHandoff` to single-pass hashing with zero stack copy; expose `topology_generation()` + `face_edge()` on `PaperTopology`; retire `PaperWorkers`/`ClothWorkers` completely.
- **Complexity:** Medium | **Regression Risk:** Low.

---

#### M-10. Memory Footprint, 56 KB/Frame Stack Copy, Mutual Recursion & Structural Debt in Bubble, Burn & Construction
- **Severity:** Medium | **Scope:** Subsystem (`src/window/{bubble,burn,construction}/`) | **Confidence:** High
- **Evidence:**
  - **Bubble:** `BubbleWake` embeds a 160-slot `BubbleFoam` (~28.2 KB) while permanently clamping budget to 24 slots (85% dead capacity -> ~192 KB wasted BSS in `bubble/screen.cpp`); [BubbleScreen.cpp:100-103](file:///home/justin/projects/hypr-bubble/src/window/bubble/BubbleScreen.cpp#L100-L103) copies the entire ~56 KB `Store` onto the WASM stack and back (`auto candidate = *this; ... *this = candidate;`) on **every moving frame**, plus 23 KB stack `BubbleWakeView` (`:106`); `Bubble` embeds 21.2 KB `mutable BubbleFrame m_prepared` and resets with 28 KB `*this = T{}` stack temporaries; [BubbleDebris.cpp:50-584](file:///home/justin/projects/hypr-bubble/src/window/bubble/BubbleDebris.cpp#L50-L584) is a 500-line mutually recursive function (`debris <-> impact_cache`), paired with 2-slot `thread_local` caches (`BubbleRuptureEvents.cpp:15`, `BubbleDebris.cpp:556`) keyed only on `spherical ? 1 : 0` (thrashing on every frame whenever 2+ flat windows close simultaneously!).
  - **Burn:** `CBurnGround` statically allocates ~2.95 MiB BSS in `burn` (`Cell` uses 24 B of `double` timers vs `float` elsewhere; switching to `float` saves ~1.0 MiB).
  - **Construction:** `studies/` are live production code (not dead prototypes), but reimplement 2-link IK 4–5×, conflate `CrewCarry`/`Crane` inside `IntactTransport` despite `MotionSite` already using `std::variant`, perform a lone `new (std::nothrow)` heap allocation (`ConstructionCloseSite.cpp:185`), and include `<EGL/egl.h>` + `SmokeEvidence.hpp` in `ConstructionGpuDiagnostics.hpp`.
- **Proposed Solution:** Parameterize `BubbleFoam` capacity (160 for formation, 24 for wake); replace `BubbleScreen` full-state copy with a preflight capacity check; move `m_prepared` out of `Bubble`; split `BubbleDebris` into non-recursive `compute_impacts` + `emit_particles` and expand/move caches out of 2-slot TLS; split `IntactTransport` into `MotionSite`'s variant, share one 2-link IK helper, and replace `m_departing` dynamic array with a bounded fixed array.
- **Complexity:** Medium | **Regression Risk:** Low–Medium.

---

#### M-11. SDK ABI Ergonomics, Guest Parameter-Index Fragility & Paper Worker Checkpoint Eviction Bug
- **Severity:** Medium | **Scope:** Systemic (`sdk/`, `effects/`) | **Confidence:** High
- **Evidence:**
  - **Real guest bug:** `effects/paper-worker/simulation.cpp:253-265` and `effects/paper-resize/simulation.cpp:253-265` (~95% copy-pasted) drop all new `publish_eligible` checkpoints once 8 slots fill while `retain_from_serial == 0` (unlike `paper-crumple` and `cloth-transition`, which evict the oldest slot), causing stale close-handoff snaps after long drags!
  - **Fragile lexicographic indexing:** 10 of 12 WASM guests hardcode magic integer enums matching alphabetical JSON key sort order; renaming/adding any parameter silently corrupts reads.
  - **SDK header defects:** [hyprimate_math_v1.h:18](file:///home/justin/projects/hypr-bubble/sdk/include/hyprimate_math_v1.h#L18) checks `#if defined(__wasi__)` instead of `__wasm32__`; [hyprimate_continuation_v1.h:110-118](file:///home/justin/projects/hypr-bubble/sdk/include/hyprimate_continuation_v1.h#L110-L118) lacks `alignof`/`offsetof` checks; [hyprimate_screen_layer_v1.hpp:364](file:///home/justin/projects/hypr-bubble/sdk/include/hyprimate_screen_layer_v1.hpp#L364) uses `std::launder(reinterpret_cast<Record*>(bytes))` without starting object lifetime and omits `~Layer()`; `HyprimateWindowWorkerPublicationV3` is size-polymorphic (24 vs 48 bytes).
  - **Core math & projection duplication:** `src/shared/Core.hpp` lacks arithmetic operators on `Vec2`/`Vec3` and predicates on `Box`, forcing 15+ redundant local copies across `window/`, `workspace/`, and `shader/` (plus `swarm_geometry::Box` and `HyprEnvironmentInteractions::Box` shadowing `hyprimate::Box`); `effects/swarm/projection.hpp` and `effects/burn/simulation.cpp` duplicate projection/mesh loops from test oracles.
- **Proposed Solution:** Fix checkpoint eviction in a shared `CheckpointRing<State, 8>` helper; auto-generate `parameter_indices.hpp` (or expose a 1-time `parameter_index` import); fix SDK header guards/lifetime/struct split; add `constexpr` operators/helpers to `Vec2`/`Vec3`/`Box` in `src/shared/Core.hpp`.
- **Complexity:** Small–Medium | **Regression Risk:** Low.

---

#### M-12. Local Algorithmic & Correctness Defects (`LiquidLifecycle` 2× Sampling, `SlotPool::erase` Ordering, `PackageEdgeFrame` Unchecked Optional, `Smoke::reset`)
- **Severity:** Medium | **Scope:** Subsystem (`src/window/`) | **Confidence:** High
- **Evidence:**
  - **2× wasted bicubic grid sampling:** [LiquidLifecycle.cpp:137-141](file:///home/justin/projects/hypr-bubble/src/window/liquid/LiquidLifecycle.cpp#L137-L141) calls `fit_liquid_pose_gain(pose(), size, nullptr)` and `grid.invalidate()` immediately before `effects/liquid/simulation.cpp:160` recomputes the exact same 1,089-vertex Catmull-Rom + superellipse grid! Also `EdgeTransition::begin()` (`:202-211`) has no max-step cap.
  - **`CSlotPool::erase()` re-entrancy & cache layout:** [SlotPool.hpp:79-92](file:///home/justin/projects/hypr-bubble/src/window/SlotPool.hpp#L79-L92) invokes `slot.value.reset()` (`~T()`) *before* bumping `slot.generation` and decrementing `m_size`; `SHandle` (`:24-28`) has uninitialized default members; `for_each()` strides across empty 1 KB slots without a 64-bit `occupied_mask`.
  - **Unchecked optional & divide-by-zero:** [PackageEdgeFrame.hpp:36](file:///home/justin/projects/hypr-bubble/src/window/shared/PackageEdgeFrame.hpp#L36) dereferences `*rule.fallback` unchecked inside a `noexcept` function; [Core.hpp:77-81](file:///home/justin/projects/hypr-bubble/src/shared/Core.hpp#L77-L81) `smoothstep` divides by zero (`NaN`) when `lower_bound == upper_bound`; [Smoke.cpp:29-31](file:///home/justin/projects/hypr-bubble/src/window/smoke/Smoke.cpp#L29-L31) `Smoke::reset()` wipes `m_rng` and `m_seed`.
- **Proposed Solution:** Pass `&grid` in `LiquidLifecycle::fit_pose()` and drop `grid.invalidate()`; bump generation/size before `~T()` (and push `m_free` after) + add `occupied_mask` and default `INVALID_HANDLE` in `SlotPool.hpp`; guard `PackageEdgeFrame.hpp:36` and `smoothstep`; preserve seed in `Smoke::reset()`.
- **Complexity:** Small | **Regression Risk:** Low.

---

#### M-13. CMake Duplication, Verification Script Drift & `tests/nested/` Scale Risk
- **Severity:** Medium | **Scope:** Systemic (Build & Test Infrastructure) | **Confidence:** High
- **Evidence:** 10× copy-pasted Mesa ES 3.0 software-EGL test setup blocks across `CMakeLists.txt` and `Style.cmake`s (`construction/Style.cmake:45` missing `LIBGL_ALWAYS_SOFTWARE=true`); deprecated `FetchContent_Populate(libpng)` (`CMakeLists.txt:41`, CMake 3.30 CMP0169); `embed_shaders.cmake` emits `std::to_array` without `#include <array>`; `embed_swarm_sprites.cmake` rewrites unconditionally causing rebuilds; `check_unused.sh` lists 3/8 generators while `tools/dev/lib/common.py` lists 8; `tools/dev/policy.json` tracks deleted `BubbleMaterial.cpp` and retired native hot functions; and `tests/nested/` has grown to **140 standalone Python scripts (51,401 LOC)** with repeated compositor-session/IPC boilerplate (top 15 cyclomatic complexity bottlenecks in the entire repository are all nested Python scripts, up to cyclomatic 319 in `private_vkms_hypr_evidence.py`).
- **Proposed Solution:** Add `hyprimate_configure_es30_test()` and umbrella `generate-all` target in `CMakeLists.txt`; fix `FetchContent_MakeAvailable`, `embed_shaders.cmake`, `embed_swarm_sprites.cmake`, and `tools/dev/policy.json`; note nested-harness consolidation onto a shared Python session library as a medium-term maintenance investment.
- **Complexity:** Small–Medium (CMake/tooling) | **Regression Risk:** Low.

---

### Low Findings

- **L-01. Layering & Build Hygiene:** Move `WorkspaceCaptureScope.hpp` out of `compositors/hyprland/workspace/` to `compositors/hyprland/CaptureScope.hpp` (eliminating 8 horizontal `window/perf -> workspace/` includes); move `SStyleSettingsCache` into `namespace hyprimate` and `LIQUID_RENDER_CELLS`/`SUBSTEP_SECONDS` out of `shared/Core.hpp`; add conditional `#ifdef HYPRLAND_TRANSFORM_SCENE_RECEIPT_ABI override #endif` on `CAnimationTransformer::onSceneComposite`; strip global-namespace `using` declarations from `WorkspaceAnimationImpl.hpp`; document the load-bearing `test_style_independence.py` role of `src/window/shader/Style.cmake`.
- **L-02. Local `src/gl/` & Style Hygiene:** Consolidate `WindowRenderer`'s lone `GlProgram.cpp` caller onto `ShaderCompile.hpp`; promote `detail::clear_preexisting_gl_errors()` to `hyprimate::gl`; add `glIsBuffer`/`glIsFramebuffer` guards in `FramebufferAllocationState.hpp` and `Storage.hpp`; check `eglQueryAPI()` in `EglContextId::current()`; use `boolean()` helper at `Package.cpp:1020`.
- **L-03. Minor Model & Perf Correctness Polish:** Guard `surface.size > 0` in `PaperBounds.cpp:14-16`; clear `m_initial_shadow = 0` in `PaperCrumple::reset()`; remove `PaperContact.cpp`'s observer-effect compaction change under `HYPRIMATE_PAPER_CONTACT_METER`; validate `face.crease` finiteness in `PaperRenderMesh.cpp`; add `m_size < MAX_VERTICES` guard in `CubeMesh.hpp::push()`; clamp `HyprEnvironmentInteractions` velocity `dt >= 1e-3` s and shrink its 32-output inline array (`~100+ KB`).
- **L-04. Hyprland Version Pin Ergonomics (`HyprStockContinuationOutput.cpp:209-246`):** Preserve the intentional fail-closed commit-SHA pin, but emit a clear `LOG(Log::INFO/WARN, ...)` in release builds when a newer Hyprland version disables stock capture hooks and use a declarative `constexpr` table of audited releases.
- **L-05. Stock Workspace Atomic Suppression Opportunity (`docs/migration/package-only-runtime-plan.md:118-127`):** Because authored workspace packages already render exclusively into the private `entry->presentation` FBO (never directly into `currentFB`), pre-rendering `entry->presentation` in `queue()` before suppressing `render_original()` is structurally feasible and would eliminate the 1-frame black flash (`CHyprColor(0,0,0,1)`) on late package fault.

---

## 6. Prioritized, Dependency-Ordered Refactoring Roadmap

```mermaid
flowchart LR
    P1["Phase 1: Security, Unload & UB Fixes (1-2 weeks)"] --> P2["Phase 2: Dead-Code Retirement & Build Split (1-2 weeks)"]
    P2 --> P3["Phase 3: Cross-Cutting Primitives & Hot-Path Perf (2-3 weeks)"]
    P3 --> P4["Phase 4: Orchestrator & Runtime Decomposition (3-5 weeks)"]
    P4 --> P5["Phase 5: WASM Pipeline, SDK & Model Modernization (2-3 weeks)"]
```

### Phase 1 — Immediate Security, Unload-Safety & Correctness Fixes (Highest ROI, Low Risk)
*No architectural dependencies; ship first as small, isolated PRs with unit tests.*
1. **Fix `Package.cpp` path traversal / TOCTOU (`C-01`):** Route PNG, `buffer.path`, shader, helper, and compute kernel loaders through `with_open_asset()`. Add negative path-traversal/symlink tests in `PackageTests.cpp`.
2. **Fix `WasmRuntime.cpp` `consumer_store` type confusion & CAS loops (`C-02`, `H-15`):** Restrict `consumer_store` imports, remove `static_cast<WorkerCall*>` from `host_callback`, fix `cancel_worker()` `noexcept`/thread-check order, add CAS retry loops in `StoreReservation::try_acquire` and `reserve_staging`.
3. **Fix `PluginRuntime` unload UAF & constructor-unwind order (`C-04`):** Add virtual `shutdown()` to `CHyprContinuationOutput`/`CHyprStockContinuationOutput`, purge `"hyprimate-continuation"` and `"hyprimate-shader-wallpaper"` from both `currentPass` and `context.m_pass`, fix member order / RAII callback deregistration, add null checks in stock capture hook trampolines, fix fence `begin_paint` destination offset (`H-02`).
4. **Fix concrete runtime bugs across subsystems:** `ContinuationConsumer::result()` post-commit rejection (`H-05`), `SwarmLiveStyle` magic indices (`H-06`), `WorkspaceStyleDispatch` `!AUTHORED` Legacy package bug (`C-06`), `WindowRenderer::draw_alpha_matte()` unbound VAO + shader cache (`H-01`), `GlesInstanceStorage` depth allocation atomicity & budget drift (`H-04`), `HyprShaderTarget::same_encoding` 10-bit symmetry (`H-04`), `SceneShader` `retain_native` (`H-04`), `WorkspaceSpring` convergence (`M-06`), `BurnGroundMovement`/`BubbleMotion` unsequenced RNG (`H-14`), `PaperCrumple` `TUNE()` & `COMPACT_CLOSE_CONTACT` ODR (`H-11`), `paper-worker` checkpoint eviction (`M-11`), `LiquidLifecycle::fit_pose` 2× grid bug (`M-12`), `PackageEdgeFrame`/`SlotPool::erase` (`M-12`).
   - *Exit gate:* Full CTest pass + new security/regression tests for `C-01`, `C-02`, `H-05`, `H-15`.

### Phase 2 — Post-Cutover Dead-Code Retirement & Build/Packaging Hardening
*Depends on Phase 1; shrinks codebase & compile surface dramatically before structural refactors.*
1. **Remove active dead GOT hooks & dead native renderers (`C-03`, `M-01`):** Delete `m_indexed_mesh` and `m_glass` from `PluginRuntime`, remove `IndexedMesh`/`GotRedirect`/`HyprglassCompat`/`SheetRenderer`/`SolidFill`/`SSharedStyleResources`/`EdgeStyleConfig.hpp`/dead native workspace dispatch (`RENDER`, `style_ready`, etc.), remove dead `HYPRIMATE_ENABLE_WASM` `OFF` branches and `allow_native_fallback`/`FallbackLatch::m_warned`. (Fix `PluginImports.hpp` **H-03** if kept for tests, otherwise retire.)
2. **Split `hyprimate-core` (`C-05`):** Move the 54 retired simulation `.cpp` files into `BUILD_TESTING`-gated per-style oracle libraries; gate test-only shader/atlas generators and WASM probes under `BUILD_TESTING`; retire orphaned `PaperWorkers` & `ClothWorkers` (or quarantine under `tests/oracle/`).
3. **Fix packaging & compiler flags (`H-10`, `H-17`, `M-13`):** Add `hyprimate-plugin-options` `INTERFACE` target (`-frtti -fno-gnu-unique` on all plugin-linked static libs); add `install(TARGETS hyprimate ...)` with `INSTALL_RPATH "$ORIGIN/wasmtime"`; fix `stage-package-sdk.cmake` & `sdk/build-package.py` + wire `sdk/tests/standalone.sh` into CTest; deduplicate ES 3.0 CMake test setup.
4. **Add `extern template` for `HyprWindowAnimations` (`C-06` quick win):** Instantiate once in `HyprWindowAnimations.cpp`, cut 7× redundant recompilation, delete the 4 hardcoded `Style::Bubble` branches, and extend `test_style_independence.py` to cover `src/window/WindowAnimations*`.
   - *Exit gate:* `BUILD_TESTING=OFF` compiles only 8–9 `hyprimate-core` TUs; `readelf -d` verifies `INSTALL_RPATH`; `check_plugin_symbols.sh` + zero `STB_GNU_UNIQUE` symbols verified; clean nested smoke pass.

### Phase 3 — Cross-Cutting Primitives, Observability & Hot-Path Performance
*Depends on Phase 2 (less dead code to migrate).*
1. **Unify GL state & format primitives (`H-08`, `H-04`, `L-02`):** Replace `<GLES3/gl32.h>` in `RawGlState.hpp` with context-keyed dynamic resolver; split into narrow `BlitScope`/`ClearScope`/`TextureBindScope`/`RasterDrawScope`; consolidate `GlesState`/`SlibsBackend`/`FieldStorage` and `drm_bytes_per_pixel()`/`BudgetedFramebuffer`.
2. **Eliminate hot-path driver stalls & memory bloat (`H-10`, `H-16`, `M-02`, `M-08`, `M-07`):** Remove per-dispatch `glGetIntegeri_v`/`glCheckFramebufferStatus` in `src/compute/` and per-frame `glGetStringi` in `GlesRuntime`; refactor `LiveProfiler` lock/IO/dynamic rows & fix `GpuTimer` `Disjoint`/slot-leak + retire `GpuStopwatch`; lazily index `ContinuationBroker` + `HyprContinuationOutput` producers and unify injected clock; relocate `SmokeEvidence`/`WorkerReceiptMarker` to `src/diagnostics/` and remove release-path `std::getenv` / `stderr` prints.
3. **Eliminate double package loading & fix `BackendParameters` layering (`H-13`, `M-03`):** Move `BackendParameters` to `src/shader/`, pass `NamedValues` directly to `prepare_*_program` (deleting `MappedParametersCache` and duplicate disk loads), and convert `hyprland_config_generated` into a data-driven `.cpp` table.
4. **Consolidate shared value primitives (`M-11`, `L-01`):** Add `constexpr` operators/helpers on `Vec2`/`Vec3`/`Box` in `shared/Core.hpp`, move `WorkspaceCaptureScope.hpp` -> `CaptureScope.hpp`, and remove file-scope globals (`ShaderWallpaper`/`HyprEnvironment`, `WorkspaceAnimation`, `RuntimeProfiler`).

### Phase 4 — Deep Decomposition of the 4 Core Monoliths
*Depends on Phases 2 & 3 (clean primitives, no dead native paths).*
1. **Promote remaining style-specific capabilities (`H-06`):** Generalize `TrustedSwarm` (`natural_timing`, `mutable_parameters`), `WorkspaceScene::ItemCards`, and `StockLowerScene`; remove `PaperOpenFiberProbe` from production `WasmRuntime`; replace Cairo in `SwarmAtlas` with `libpng` (`H-17`).
2. **Decompose `CWindowAnimations` (`C-06`):** Move to a compiled non-template core in `hyprimate-core` (`IWindowPort` + `IWindowEffectBackend`), move `Record` into `CSlotPool<Record>` with phase `std::variant`, split Mapped/Close/Draw controllers, and collapse `ProductionStyles` once Swarm converges.
3. **Decompose `CWorkspaceAnimation::Impl` & `WorkspaceTurn` (`C-06`, `H-07`):** Extract the 6 workspace collaborators (`WorkspaceHookBridge`, `WorkspaceSafetyOracle`, `WorkspaceCaptureBank`, `WorkspaceSceneCapturer`, `WorkspacePreviewService`, `WorkspacePresentationPass`) and move `WorkspaceTurn` to compiled `.cpp` returning `{ticket, revision}`.
4. **Decompose `GlesRuntime` & `HyprContinuation*` (`H-01`, `H-02`, `M-04`, `M-05`):** Split `GlesRuntime::Instance` into `GpuResourceStore` + `WasmExecutionUnit` + typed facades; split `HyprContinuationOutput`/`Stock` onto shared `ContinuationLayerPool` + `ContinuationObservationRegistry` + `CHyprContinuationBase`; split `PackageValidation::validate()` onto shared zero-regex `GlslTokenizer`; replace `CloseRenderGuard` booleans with `std::variant`.

### Phase 5 — WASM Build Pipeline & Simulation Model Modernization
*Can run in parallel with late Phase 4.*
1. **Unified CMake WASM package pipeline (`H-09`, `M-11`):** Replace 12 `build.sh` scripts with `hyprimate_add_wasm_package()` using per-package depfiles, uniform C++26 flags, auto-generated `parameter_indices.hpp`, and canonical standalone GLSL sources (eliminating `shaders.py`/`stage.py` regex scrapers).
2. **Model performance, portability & footprint (`H-12`, `H-14`, `M-09`, `M-10`):** Replace Cloth `-D__SSE2__=1` with portable `Float4` SIMD + `solve_edges4()` + slim 8-slot ring / 512 KB stack; optimize `PaperInteractionHandoff` (1× hash) & `PaperTopology` generation/adjacency; parameterize `BubbleFoam` capacity (24 for wake), preflight `BubbleScreen` (eliminating 56 KB/frame stack copy), de-recurse `BubbleDebris`; unify Construction IK + split `IntactTransport` into `MotionSite`'s variant; unify `CBurnGround` dirty bounds & `Swarm` math mode across native/WASM.

---

## 7. Coverage Summary & Evaluation Limits

| Subsystem / Area | Files / Size | Coverage Level | Verification Method & Limits |
|---|---|---|---|
| **Docs, ADRs & Build Root** (`AGENTS.md`, `CONTEXT.md`, `docs/adr/*`, `docs/migration/*`, `docs/style-internals.md`, `docs/unified-runtime.md`, `CMakeLists.txt`, `flake.nix`, `hyprpm.toml`, `.clang-tidy`, all 16 `*.cmake`) | 49 docs + 20 build files | **Full** (100% of ADRs, build modules, and active migration docs; `unified-runtime.md` historical log sampled after current cutover sections) | Direct full reads + `nm`/`ar` empirical linkage verification on `build/hyprimate.so` & `build/libhyprimate-core.a`. |
| **Window Core, Shared & Plugin Imports** (`src/window/` root, `src/window/shared/`, `src/shared/`, `src/plugin/`) | 35 files (~9.7k LOC) | **100% Full** | Every header, `.cpp`, and `.tpp` read in full; cross-checked against `WindowAnimationsTests` fixtures & manifest, `SlotPoolTests`, `WindowTrackerTests`, `PluginImportTests`, `CornerRadiiTests`. |
| **Shader Package Runtime & SDK** (`src/shader/`, `sdk/`) | 23 runtime + 19 SDK files (~16.4k LOC) | **100% Full** | Every non-test `.hpp`/`.cpp`/`.h`/`.py`/`.cmake` file read in full; critical findings cross-validated directly. |
| **WASM & Compute Runtimes** (`src/wasm/`, `src/compute/`) | 14 core files (~5.6k LOC) | **100% Full** | Every line of `WasmRuntime.{hpp,cpp}`, `WindowWorker.{hpp,cpp}`, and all 10 `src/compute/` files read directly by lead architect. |
| **GL Primitives, Perf & Config Codegen** (`src/gl/`, `src/perf/`, `config/`, `tools/generate_config.py`, `tools/check_*`, `tools/embed_*`) | 35+ files (~8.3k LOC) | **100% Full** | Every file read in full plus 12 related unit/integration tests. |
| **Hyprland Compositor Backend** (`src/compositors/hyprland/` — root, `gl/`, `perf/`, `window/`, `shader/`, `workspace/`) | 116 non-test files (~29.4k LOC) | **100% Full** | All 75 root/`gl`/`perf`/`window` files + all 41 `shader`/`workspace` files read in full; all 11 `passName()` implementations audited. |
| **Core Workspace & Workspace Styles** (`src/workspace/` + `cube`, `lava`, `planet_hop`, `rotation`) | 42 non-test files (~13.5k LOC) | **100% Full** | Every non-test header, `.cpp`, and `Style.cmake` read in full. |
| **Window Simulation Models** (`src/window/{paper,cloth,liquid,smoke,shader,bubble,burn,construction,swarm}/`) | 165+ non-test files (~60k LOC) | **100% Full** (non-test C++/H/GLSL/CMake) | All non-test models, materials, shaders, and `Style.cmake`s read in full; test-only `src/window/*/tests/` sampled selectively where needed for parity/ODR verification. |
| **Effect Packages & Examples** (`effects/`, `examples/shaders/`) | 205+ files (~12k LOC) | **Structural + Manifest/Build/Bridge Full** | All 31 `effect*.json` manifests, all 12 `wasm-*/build.sh`, stage/shader Python scripts, and WASM `simulation.cpp`/`screen.cpp`/`ground.cpp` guest bridges inspected; individual bundled GLSL shader bodies (`.vert`/`.frag`) were not audited line-by-line for visual/math bugs. |
| **Test Harnesses, Dev Tooling & Prototypes** (`tests/`, `tools/dev/`, `tools/cube-preview/`, `prototype/`) | ~300 files (~85k LOC) | **Targeted / Architectural** | Unit tests governing core contracts (`test_style_independence.py`, `test_compositor_independence.py`, `RawGlStateTests`, `GlContextTests`, `GotRedirectTests`, `GpuTimerTests`, `ConfigInheritanceTests`, `PluginImportTests`, `SlotPoolTests`, `WindowAnimationsTests` fixtures) and `tools/dev/{README,dev.py,CMakeLists,policy.json,common.py,static.py}` were read. The 140 nested Python scripts (`tests/nested/`), `tools/cube-preview/`, and standalone unlinked `prototype/symbiote*` experiments were inventoried structurally rather than audited line-by-line. |

**Evaluation Constraints:**
- This was a static/structural audit; `ctest`, clang-tidy, sanitizers (ASan/UBSan/TSan), and live nested-Hyprland GPU witnesses were **not executed** during the audit. Runtime performance and concurrency findings are grounded in direct source analysis, GL driver mechanics, and empirical archive/binary inspection (`nm`, `ar`, file sizes, transitive include graph).
- Third-party dependencies (`deps/`, vendored `libpng`/`nlohmann_json`, Wasmtime 51 internals, and Hyprland upstream source outside its headers) were treated as external boundaries and not audited internally.
