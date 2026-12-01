# Brief F — Liquid/Burn/Construction closeouts

**Agent:** `senior-developer` for the Burn and Liquid portions (screen-scoped state design, recentered close authorization are safety-relevant runtime changes). If splitting into separate sessions: Construction portion can be handled by `mid-level-developer`.

**Subagents to spawn (via `task`):**
- For the senior parent (Burn/Liquid):
  - `intern-developer` × 2: one for NVIDIA GLES 3.2 evidence runs (Liquid + Burn full lifecycle), one for Mesa GLES 3.0 evidence runs. Each runs `tests/nested/liquid_package_evidence.py`, `tests/nested/burn_evidence.py` and produces capture directories + observations JSON.
  - `mid-level-developer` × 1: implements the new runtime capabilities (screen-scoped state for Burn, recentered close authorization for Liquid) once the senior parent has designed the API. The parent reviews before evidence runs proceed.
- For a separate mid-level session (Construction portion):
  - `intern-developer` × 2: one for NVIDIA GLES 3.2 evidence runs (Construction full lifecycle with blur), one for Mesa GLES 3.0 evidence runs. Each runs `tests/nested/construction_evidence.py`, `tests/nested/construction_blur_evidence.py` and produces capture directories + observations JSON.
  - No senior subagents needed for Construction.

## Objective

Close the remaining named gaps for Liquid, Burn, and Construction. These three styles are largely qualified but have specific outstanding items that need to be resolved or documented as out-of-scope limitations.

## Current state (from docs)

### Liquid
- The ordinary Liquid candidate (`examples/shaders/wasm-liquid/`) uses the shared CPU solver through WASM and passed:
  - Numeric placement and geometry comparisons
  - Private compositor open and movement draws
  - Offscreen asymmetric-source raster comparison: 80 opening and 49 translated-movement frames on NVIDIA GLES and Mesa GLES 3.0. On common covered pixels, max RGB difference was 1/255 and alpha matched; Mesa had one coverage-edge difference in each sequence.
  - Retimed Open and interrupted Open followed by Close matched within the same channel envelope using a synthetic retained source.
- **Open blockers:**
  - Recentered close cannot yet be authorized on the pinned compositor.
  - The native implementation remains selected by name.
  - Does not cover native blur or compositor capture.

### Burn
- The Burn diagnostic ground replay (`examples/shaders/wasm-burn/`) matched:
  - Native RGBA8 field, ordered opening records and debris on both GLES drivers.
  - Two independent Stores replayed an approved diagonal Move/Resize sweep over both output origins using separate seeded streams; the replay also covered interruption and terminal healing.
  - The current window-local package matched 140 Open and 928 Close frames on each driver.
- **Open blockers:**
  - Needs screen-scoped state, background sampling gaps.
  - The diagnostic does not sample wallpaper or authorize detached paint.

### Construction
- The revised Construction unified replay passed on both GLES drivers for the scenarios it admits, including regional Close and event handoffs.
- Seven targeted native Construction regressions passed after capture, timing, and artwork fixes.
- **Open blockers:**
  - Neither result is a private compositor blur or output-ownership receipt.
  - Preserve per-region live rendering (from matrix).

## Scope

### Liquid
1. **Recentered close authorization:**
   - The docs say "recentered close cannot yet be authorized on the pinned compositor." Determine why: is it a runtime limitation, a compositor version issue, or a missing package capability?
   - If it's a runtime limitation, implement the needed authorization path.
   - If it's a compositor version issue, document which versions support it and which don't.
   - Qualify: recentered close on the pinned compositor (or the newest supported version).

2. **Native blur and compositor capture:**
   - The current qualification does not cover native blur or compositor capture.
   - Determine whether Liquid needs to work with blur enabled (the native Liquid likely interacts with the window's blur state).
   - If yes, qualify: Liquid with blur on and off, with compositor capture enabled and disabled.
   - If the package cannot express blur interaction, document that as a limitation.

3. **Final qualification pass:**
   - Run the full Liquid lifecycle (Open, Move, Resize, Close) on both GLES backends with all combinations of blur/capture.
   - Compare against native on the same driver.
   - If all gates pass, mark Liquid as qualified for retirement.

### Burn
1. **Screen-scoped state:**
   - The native Burn has per-output/workspace damage/heat areas (96×64, maximum eight). These are screen-scoped, not window-scoped.
   - Determine whether the package format can express screen-scoped persistent state (damage/heat that persists across window opens/closes on the same output).
   - If not, implement the needed runtime capability (e.g., a wallpaper-level persistent state for Burn damage).
   - Qualify: Burn damage persisting across multiple window opens/closes on the same output.

2. **Background sampling:**
   - The native Burn relies on the rendered background and compatible retained fadeout, not per-flake snapshots.
   - Determine what "background sampling" means for the package: does it need to sample the wallpaper or the lower scene?
   - Implement or document the needed capability.

3. **Detached paint:**
   - The diagnostic "does not sample wallpaper or authorize detached paint."
   - Determine whether Burn's debris/embers can outlive the window (like Bubble's wakes). If yes, implement the independent clock mechanism (similar to Brief D for Bubble).
   - If no, document that decision.

4. **Final qualification pass:**
   - Run the full Burn lifecycle (Open, Move, Resize, Close) on both GLES backends.
   - Compare against native on the same driver.
   - If all gates pass, mark Burn as qualified for retirement.

### Construction
1. **Private compositor blur receipt:**
   - The docs say "neither result is a private compositor blur or output-ownership receipt."
   - Run the Construction package in a private Hyprland session with blur enabled.
   - Verify: opening, worker carry, intact resize, regional close, and tiled opening all work correctly with blur on.
   - Compare against native (which has a captured baseline at `/tmp/hyprimate-unified-vimZxv/construction-native-baseline/`).

2. **Output-ownership receipt:**
   - Verify that the Construction package correctly handles output ownership: when an output is removed or recreated, the effect should retire cleanly.
   - Test: open a window with Construction on one output, remove the output, verify no crash or resource leak.

3. **Per-region live rendering:**
   - The matrix says "Preserve per-region live..." (truncated). Read the full source to understand what this means.
   - Qualify: Construction close with per-region implosion (different regions closing at different times).

4. **Final qualification pass:**
   - Run the full Construction lifecycle on both GLES backends with blur enabled.
   - Compare against native on the same driver.
   - If all gates pass, mark Construction as qualified for retirement.

## Relevant files

### Liquid
- `src/window/liquid/LiquidLiveStyle.cpp` / `.hpp` — native style
- `src/window/liquid/LiquidMesh.cpp` / `.hpp` — mesh tracking
- `src/window/liquid/EdgeTransition.cpp` / `.hpp` — edge selection
- `src/window/liquid/LiquidPose.cpp` / `.hpp` — pose computation
- `examples/shaders/wasm-liquid/effect.json` + assets

### Burn
- `src/window/burn/BurnDynamics.cpp` / `.hpp` — dynamics (front, debris)
- `src/window/burn/BurnGround.hpp` / `.cpp` — ground (damage/heat areas)
- `src/window/burn/BurnGroundDraw.cpp` — ground drawing
- `src/window/burn/BurnRenderer.cpp` / `.hpp` — rendering
- `examples/shaders/wasm-burn/effect.json` + assets
- `docs/burn.md` — Burn behavior documentation

### Construction
- `src/window/construction/ConstructionLiveStyle.cpp` / `.hpp` — native style
- `src/window/construction/ConstructionRenderer.cpp` / `.hpp` — rendering
- `src/window/construction/ConstructionCloseSite.cpp` / `.hpp` — close site (regional implosion)
- `examples/shaders/wasm-construction/effect.json` + assets
- `docs/construction.md` — Construction study

### Shared
- `src/shader/GlesRuntime.cpp` / `.hpp` — package runtime
- `src/wasm/WindowWorker.cpp` — WASM worker bridge

## Acceptance criteria

For each style, on **both** NVIDIA GLES 3.2 and Mesa GLES 3.0:

1. **Liquid:** Recentered close authorized; blur/capture combinations qualified; full lifecycle matches native.
2. **Burn:** Screen-scoped state working; background sampling correct; full lifecycle matches native. Detached paint either implemented or documented as out of scope.
3. **Construction:** Private compositor blur receipt obtained; output-ownership receipt obtained; per-region live rendering qualified; full lifecycle matches native.

## Deliverables

1. Updated `docs/unified-native-matrix.md` — Liquid, Burn, Construction sections: mark qualified sub-cases, document remaining gaps.
2. Updated `docs/unified-runtime.md` — corresponding sections: update qualification status.
3. New capture directories with observations JSON and contact sheets.
4. If runtime changes are needed, commit them with clear messages referencing this brief.
