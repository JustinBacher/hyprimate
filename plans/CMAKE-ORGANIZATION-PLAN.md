# CMake and source organization plan

## Goal and guiding principles

Make the build easier to navigate and align source and target boundaries with actual ownership. Audit the project before deciding which files to move or targets to split. Organize by ownership first and role second; treat names such as `runtime`, `geometry`, and `profiling` as candidates, not mandatory replacements. Code shared by multiple consumers is not automatically foundational, and a build target can contain sources from multiple directories.

Preserve behavior. Do not assume that every use of `core` or `shared` is wrong, that a directory determines a library boundary, or that a file's name alone proves its ownership. Separate observed facts, recommendations, and unresolved questions in the audit.

## Progress on main

| Area | Landed | Current decision |
| --- | --- | --- |
| CMake layout | Test declarations split into `cmake/tests/` (`22b80b8`); `cmake/LibraryDependencies.cmake`, `cmake/PicoSHA2.cmake`, and `cmake/MuslMath.cmake` own the corresponding setup (`8f4c115`, `0bf5396`, `7e033b2`). Opt-in native PCH (`HYPRIMATE_PCH`, default off) landed in `d05b763`. | Keep discovery ordering; no broader move selected. |
| Ownership | Swarm package asset preparation and workspace policy/request preparation moved out of the Hyprland bridge (`3eecbf0`, `52b4e42`, `43fb605`). Planet Hop's scene moved to `planet-scene` (`9c77357`). | No broader split of the core boundary. |
| Profiling and validation | Optional Tracy already has `cmake/HyprimateTracy.cmake` and the live profiler still lives in `src/perf/`; existing separation is observed. | Keep the existing separation; see the evidence below. |

The workspace follow-up reported all 16 style-independence checks passing and a nested run for Rotation, Cube, Lava, focused/floating Planet Hop and a custom manifest; the musl migration reported native/WASM math parity, Paper and Swarm checks. These are scoped results, not completion of Phase 3. The Planet Hop target decision below is scoped; it does not reopen the broader layout.

## Planet Hop audit and decision

| Finding | Detail |
| --- | --- |
| CPU scene | `src/workspace/planet_hop/PlanetScene.cpp` implements layout, journey/progress, projection, tint and floating frame in `planet_hop`; its dependencies are value types and inline/vector/direction helpers in `shared/Core.hpp`, `WorkspaceJourney.hpp`, and `WorkspaceDirection.hpp`, not compiled runtime. |
| Live | `WorkspaceStyleList.hpp` reaches `PlanetHopStyle.hpp` (ownership/travel and inventory) and `PlanetPackageScene.hpp` (journey/scene uniforms), resolving symbols through `hyprimate → hyprimate-core` before the split; `planet-package` handles manifest/depth parameters and does not call the scene. `workspace-style-coverage-tests` only compiles the registry, with no final link. |
| Tests | `planet-scene-tests` needs scene plus header-defined workspace helpers; test-only native `planet-gl` consumes and exposes scene types and provides the edge for `planet-renderer-tests` and `planet-package-tests`. `PlanetRendererHandoffTests` and Hyprland-only `planet-spring-tests` actually instantiate compiled `workspace::Transition` and must keep core in addition to scene. `planet-material-tests` uses generated GLSL, not scene; `planet-depth-io-tests` uses only depth. |
| Baseline compile | The isolated Release build rules listed C++26, PIC, project warnings, RTTI and GNU `-fno-gnu-unique` for this source in `hyprimate-core`; no per-source config snapshot or diagnostics setting applies, and there are no Tracy call sites. |

Compare the options:

- **Keep in `hyprimate-core`:** `PlanetScene.cpp` stays in the core target, the smallest diff and no extra archive, but scene/renderer clients reach it through unrelated host runtime and broad public headers; static archives already avoid pulling unused objects, so there is no size gain to claim.
- **Add a static `planet-scene` target:** declared in `src/workspace/planet_hop/Style.cmake`, it keeps the same source path, namespace, source flags and plugin import check, produces one small archive, and gives explicit consumer edges with no cycle.

The recommendation is the static scene target: the plugin and spring/scene consumers link the scene target, `planet-gl` exposes it publicly, and the renderer test needing `Transition` attaches core alongside it. The target is added outside `BUILD_TESTING`, uses private plugin compile options and public `src` headers only, and does not introduce a `core → planet-scene` backedge or an object-library injection. The selected split does not make the shipped effect standalone and does not change package/install or C++ interfaces. Plugin and test links are explicit, except package and renderer tests receive the scene through `planet-gl`. See validation below.

## Wider audit and scope

- **Core/shared vocabulary:** `hyprimate-core` builds the window orchestration, lifecycle/tracker/edge utilities, workspace turn/transition and live metrics, so core is a composition boundary rather than a universal utility home. `src/shared` is project-scope headers and registries, `src/window/shared` is window-domain geometry/sheet helpers, and a `SHARED` plugin is a linkage type, not an ownership claim.
- **Build ownership:** these and the existing role/path names stay, with no new `src/core`, `window/core`, `workspace/core` or mechanical renames. Local `Style.cmake` files and `effects/*.cmake`, `Gl.cmake`, `Compute.cmake`, `Wasm.cmake`, `Runtime.cmake`, `PackageSdk.cmake`, `tools/compositors/hyprland.cmake` and `cmake/tests` correspond to their owners: style models/oracles/package generation, GL sidecar and compute, Wasmtime and shader packages, optional SDK, compositor adapter/plugin, and cross-cutting tests respectively.
- **Layout:** keep explicit compilable source lists and root ordering (options/discovery → core and GL/compute/WASM/shader/SDK → styles/tests → host/plugin and generated aggregation); formatting glob is not source discovery. A local `target_sources()` helper without a target boundary would just hide the Planet edge; a central sources helper adds navigation, and `add_subdirectory()` now would require re-anchoring generated paths, directory-scoped flags/warnings and Python discovery. Keep the `window-animations-tests` core guard as is.

**Discovery:** backend PkgConfig probes precede selection/host link; the common EGL/GLES test check, desktop GL, and backend-specific pixman/hyprutils checks are test discovery scoped to their tests (Python discovery is also used by package tools in production), while the Hyprland detector independently probes EGL for the production plugin; WASI SDK and Wasmtime 51 system/env/cache then pinned fetch values must be established before `Wasm.cmake`; PNG/JSON fallbacks are already in `LibraryDependencies.cmake` and PicoSHA2/musl are consumer helpers. Prefer keeping root orchestration and localized discovery instead of one "dependencies" catch-all; revisit repeated production vs test discovery only with a concrete problem.

**Profiling:** `LiveProfiler.cpp` remains in core (`perf/LiveProfiler.hpp` consumed by window/workspace and Hyprland runtime, wallpaper and renderer; `perf/GpuTimer.hpp` is live integration); `cmake/HyprimateTracy.cmake` gates and builds `hyprimate-tracy` in Debug/RelWithDebInfo and `shared/Trace.hpp` instruments core/plugin/shader-gles/shader-wasm; keep distinct and no new `src/perf` helper. Broader decisions left open only for a concrete consumer/discovery problem; don't touch analysis/CI/Memcheck or shared build directories.

## Phase 1: Audit the whole project

- Inventory project-owned source directories, build targets and CMake files, especially names containing `core`, `shared`, or similar concepts. Include window, workspace, effects, compositor backends, shader, WASM, SDK, tests, and profiling. Distinguish conceptual names from unrelated uses such as shared-library linkage or ordinary variables.
- For each relevant area, identify responsibilities, consumers, dependencies, public versus internal interfaces, source ownership, build configurations, and tests. Use concrete file and target references. Note uncertain or missing evidence.
- Compare the current meanings of `core` and `shared` across project-wide and domain-specific scopes. Propose a consistent vocabulary based on the evidence; consider role-based names where they improve clarity and retain existing names where they already fit.
- Trace `PlanetScene.cpp` through the plugin, scene and renderer tests, other consumers, and static-library dependencies. Determine which code is Planet Hop-specific and whether any part truly belongs in general core. Do not assume that removing a file from core makes the entire effect standalone.
- Inventory dependency discovery, developer and test setup, generated files, source-specific flags, and CMake include ordering. Examine `src/perf/` and its consumers separately from optional Tracy integration.
- Inventory tests that inspect CMake source text before moving declarations. The current style-independence baseline passes all 16 tests: the window orchestration check reads the core declarations from the root and the `window-animations-tests` link from `cmake/tests/WindowTests.cmake`. The root includes `GeneralTests.cmake`, so Python discovery currently resolves to the correct `tests/` directory.

## Phase 2: Develop viable solutions

Produce a reviewable findings table and at least two plausible approaches, including a minimally disruptive option. For each, describe proposed ownership and target boundaries, example paths and names, CMake organization, migration steps, risks, build impact, and tradeoffs. Include a recommendation with evidence and explicitly list decisions still requiring resolution. Do not move or rename files simply to satisfy a naming scheme.

Evaluate these previously discussed directions without treating their exact implementation as settled:

- Compare extracting third-party dependency discovery and fallback setup to a helper such as `cmake/Dependencies.cmake`, grouping it differently, or keeping portions in the root. Assess the right boundary for WASM, pkg-config, and test-only discovery, while preserving configuration order and target behavior.
- Assess how to organize Tracy's optional profiling integration and the project's distinct live profiler, including their files and targets. Consider keeping the existing separation, retaining `src/perf/`, and whether a dedicated helper is worthwhile.
- Compare ways to make the root core source list easier to navigate: focused `.cmake` helpers near their code, a central helper, or a different target structure. Helpers could contribute explicit sources using `target_sources()`. Compare existing locations against physical `window/core/` or `workspace/core/` directories and role-based alternatives such as `runtime/`. A broad `src/core/` directory is not the preferred starting assumption. Consider `CMakeLists.txt` and `add_subdirectory()` if distinct module boundaries justify them.
- Prefer explicit source lists to source globs, while assessing how to keep them readable and maintainable.
- Consider a Planet Hop-owned scene target linked by its actual consumers rather than simply relocating the source-list entry while leaving the implementation in general core. Evaluate alternative target shapes and dependency cycles before choosing.

## Phase 3: Implementation and validation after a solution is selected

- Stage changes in coherent steps, updating include paths, CMake references, target links, tests, and developer tooling as needed. Preserve existing options, generated targets, compiler settings, source-specific diagnostics, and configuration include paths.
- Configure and build the normal plugin and a `BUILD_TESTING` configuration; run relevant core, workspace, and Planet Hop tests. Exercise optional profiling or other configurations affected by the selected changes.
- Check link dependencies and build outputs after any target split, and verify references after source moves. Record what was tested and any unresolved limitations.
- Keep the style-independence link assertion aligned with the file that declares the dependency. Preserve the `window-animations-tests` → `hyprimate-core` link unless the selected design explicitly replaces it; in that case, update the assertion to enforce the new boundary rather than dropping it. Leave Python discovery paths unchanged for root-level includes. If switching to `add_subdirectory(tests)`, anchor discovery at the project root and verify the registered paths.
- From the repository root, run `python3 -m unittest discover -v -s tests -p test_style_independence.py` and confirm `test_window_animation_orchestration_is_compiled_in_core` ran. In the test build, also run `ctest --test-dir <build-dir> -V -R '^style-independence-tests$'` to verify that the CMake wrapper invokes the suite.

This document is a plan for investigation and design; it does not itself authorize an assumption that a particular source move or target split has already been validated.

## Validation and remaining scope

- Isolated CMake/Ninja Release `BUILD_TESTING=OFF` and `BUILD_TESTING=ON` builds linked `hyprimate` and passed the post-link import audit; the test-enabled workspace style-coverage object also compiled.
- Verified the new archive contains `PlanetScene.cpp.o`, core does not, the plugin has no unresolved `planet_hop` symbols, generated link lines for plugin, scene, renderer, package, and spring match the documented edges, and compile rules preserve C++26, PIC, project warnings, RTTI and GNU uniqueness settings (unused `sdk/include` no longer inherited on the scene).
- 12/12 CTest cases passed (software EGL for GL cases): Planet depth, scene, material, renderer, spring, four package variants including ES3.0, workspace turn/transition, window animations; both the direct unittest command and verbose CTest wrapper ran all 16 tests, including the core guard with the unchanged discovery path.
- A separate RelWithDebInfo no-compositor configuration with Tracy and diagnostics ON built `planet-scene`; compile rules show neither flag on it and both on `WindowAnimationRuntime.cpp`.
- No full Tracy-enabled plugin or live compositor run was performed, and generated assets/install layout, optional SDK, discovery and static-analysis/Memcheck infrastructure were not changed by the CMake split. No wider moves are pending without a demonstrated need; live witness caveats are tracked in `WINDOW_PER_EVENT_STYLES.md`.

### Test-only replay and probe boundaries

- **Cloth:** `shader-cloth-gpu-replay` is the current Move test; the uncalled legacy CPU-worker Move driver is removed, with `ClothReplayFixture.inc` shared by Resize, Transition and Fault. Both Resize and Fault GLES configurations and the focused Transition Resize replay passed locally.
- **Swarm:** `swarm-native-pass-probe` remains opt-in and test-only, with no native lifecycle module; its draw-only reference bakes from the staged package's raw sprites rather than a compile-time checkout path. Swarm stats and all ten stock Hyprland/Mesa GLES 3.0 VKMS acceptance scenarios passed. Production effect routing and acceptance thresholds are unchanged.

## Progress checklist

Check off a sub-step when its work is complete; check off its parent when all applicable sub-steps are complete. Record evidence and mark inapplicable work with a reason.

| Status | Step | Area / work |
| --- | --- | --- |
| ☑ | 1 | **Project inventory and ownership** |
| ☑ | 1.1 | Inventory project-owned source areas, CMake files, targets, and configurations. |
| ☑ | 1.2 | Map responsibilities, consumers, dependencies, interfaces, and tests; document uncertain evidence. |
| ☑ | 2 | **Core and shared naming** |
| ☑ | 2.1 | Inventory relevant uses and distinguish architectural names from unrelated uses. |
| ☑ | 2.2 | Compare meanings and scope; propose evidence-based naming conventions. |
| ☑ | 3 | **Source layout and target boundaries** |
| ☑ | 3.1 | Assess ownership and responsibilities of `hyprimate-core` and its sources. |
| ☑ | 3.2 | Compare existing locations, domain-specific directories, and role-based alternatives. |
| ☑ | 4 | **Planet Hop** |
| ☑ | 4.1 | Trace `PlanetScene.cpp`, its dependencies, and all plugin and test consumers. |
| ☑ | 4.2 | Compare scene target boundaries and linking options, including cycles and standalone-package implications. |
| ☑ | 5 | **Dependencies and build configuration** |
| ☑ | 5.1 | Inventory discovery and fallback behavior, including WASM, pkg-config, and test-only dependencies. |
| ☑ | 5.2 | Compare a dependencies helper, other groupings, and retaining root setup; account for ordering and target behavior. |
| ☑ | 6 | **Profiling** |
| ☑ | 6.1 | Map Tracy and the live profiler, their consumers, targets, and configurations. |
| ☑ | 6.2 | Compare their file and build organization, including whether `src/perf/` needs a helper. |
| ☑ | 7 | **CMake helpers and source lists** |
| ☑ | 7.1 | Compare local helpers, a central helper, and other target structures; consider `add_subdirectory()` where appropriate. |
| ☑ | 7.2 | Compare explicit source lists and globs for correctness and maintainability. |
| ☑ | 8 | **Solution design** |
| ☑ | 8.1 | Produce a findings table and at least two viable approaches, including a minimally disruptive option. |
| ☑ | 8.2 | Document tradeoffs, migration steps, risks, build impact, a recommendation, and unresolved decisions. |
| ☑ | 8.3 | Select an approach before implementation. |
| ☑ | 9 | **Implementation, if selected** |
| ☑ | 9.1 | Extracted the `planet-scene` target and updated its consumers without moving source files; no broader layout change selected. |
| ☑ | 9.2 | Preserve options, generated targets, compiler settings, diagnostics, and configuration include paths. |
| ☑ | 10 | **Validation and handoff** |
| ☑ | 10.1 | Configure and build the normal plugin and a `BUILD_TESTING` configuration. |
| ☑ | 10.2 | Run relevant core, workspace, and Planet Hop tests; exercise affected optional configurations. |
| ☑ | 10.3 | Verify links, outputs, and references after target splits or source moves. |
| ☑ | 10.4 | Record checks, results, and unresolved limitations. |
| ☑ | 10.5 | Style-independence checks passed: the direct command and CTest wrapper each ran all 16 tests, including the guard `test_window_animation_orchestration_is_compiled_in_core`, in the current local layout. |
