# CMake and source organization plan

## Goal and guiding principles

Make the build easier to navigate and align source and target boundaries with actual ownership. Audit the project before deciding which files to move or targets to split. Organize by ownership first and role second; treat names such as `runtime`, `geometry`, and `profiling` as candidates, not mandatory replacements. Code shared by multiple consumers is not automatically foundational, and a build target can contain sources from multiple directories.

Preserve behavior. Do not assume that every use of `core` or `shared` is wrong, that a directory determines a library boundary, or that a file's name alone proves its ownership. Separate observed facts, recommendations, and unresolved questions in the audit.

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

## Progress checklist

Check off a sub-step when its work is complete; check off its parent when all applicable sub-steps are complete. Record evidence and mark inapplicable work with a reason.

| Status | Step | Area / work |
| --- | --- | --- |
| ☐ | 1 | **Project inventory and ownership** |
| ☐ | 1.1 | Inventory project-owned source areas, CMake files, targets, and configurations. |
| ☐ | 1.2 | Map responsibilities, consumers, dependencies, interfaces, and tests; document uncertain evidence. |
| ☐ | 2 | **Core and shared naming** |
| ☐ | 2.1 | Inventory relevant uses and distinguish architectural names from unrelated uses. |
| ☐ | 2.2 | Compare meanings and scope; propose evidence-based naming conventions. |
| ☐ | 3 | **Source layout and target boundaries** |
| ☐ | 3.1 | Assess ownership and responsibilities of `hyprimate-core` and its sources. |
| ☐ | 3.2 | Compare existing locations, domain-specific directories, and role-based alternatives. |
| ☐ | 4 | **Planet Hop** |
| ☐ | 4.1 | Trace `PlanetScene.cpp`, its dependencies, and all plugin and test consumers. |
| ☐ | 4.2 | Compare scene target boundaries and linking options, including cycles and standalone-package implications. |
| ☐ | 5 | **Dependencies and build configuration** |
| ☐ | 5.1 | Inventory discovery and fallback behavior, including WASM, pkg-config, and test-only dependencies. |
| ☐ | 5.2 | Compare a dependencies helper, other groupings, and retaining root setup; account for ordering and target behavior. |
| ☐ | 6 | **Profiling** |
| ☐ | 6.1 | Map Tracy and the live profiler, their consumers, targets, and configurations. |
| ☐ | 6.2 | Compare their file and build organization, including whether `src/perf/` needs a helper. |
| ☐ | 7 | **CMake helpers and source lists** |
| ☐ | 7.1 | Compare local helpers, a central helper, and other target structures; consider `add_subdirectory()` where appropriate. |
| ☐ | 7.2 | Compare explicit source lists and globs for correctness and maintainability. |
| ☐ | 8 | **Solution design** |
| ☐ | 8.1 | Produce a findings table and at least two viable approaches, including a minimally disruptive option. |
| ☐ | 8.2 | Document tradeoffs, migration steps, risks, build impact, a recommendation, and unresolved decisions. |
| ☐ | 8.3 | Select an approach before implementation. |
| ☐ | 9 | **Implementation, if selected** |
| ☐ | 9.1 | Apply changes in coherent steps and update paths, links, tests, and tooling as needed. |
| ☐ | 9.2 | Preserve options, generated targets, compiler settings, diagnostics, and configuration include paths. |
| ☐ | 10 | **Validation and handoff** |
| ☐ | 10.1 | Configure and build the normal plugin and a `BUILD_TESTING` configuration. |
| ☐ | 10.2 | Run relevant core, workspace, and Planet Hop tests; exercise affected optional configurations. |
| ☐ | 10.3 | Verify links, outputs, and references after target splits or source moves. |
| ☐ | 10.4 | Record checks, results, and unresolved limitations. |
| ☐ | 10.5 | Verify the style-independence link assertion and Python discovery after CMake moves; confirm the named guard runs. |
