# Brief D — Bubble integration gaps

**Agent:** `senior-developer` — the two integration gaps (bounded lower-scene sampling for refraction, independent clock mechanism for wakes/vestiges) require designing new runtime capabilities with resource-ownership and synchronization implications. This is not a test-run brief; it involves API design decisions.

**Subagents to spawn (via `task`):**
- `intern-developer` × 2: one for NVIDIA GLES 3.2 evidence runs (full lifecycle: Open, Move, Resize, Close, wake/vestige persistence), one for Mesa GLES 3.0 evidence runs. Each runs `tests/nested/bubble_package_evidence.py` and produces capture directories + observations JSON.
- `mid-level-developer` × 1: implements the new runtime capabilities (scene capture pass for refraction, independent clock mechanism) once the senior parent has designed the API. The parent reviews the implementation before evidence runs proceed.
- No other subagents needed. The senior parent handles API design, resource ownership review, and qualification judgment.

## Objective

Close the two named host integration gaps for Bubble: (1) mapped refraction needs a bounded sample of the lower scene at the window's z-position, and (2) CPU-emitted glass deposits and wakes survive their window pose and need independent monitor clocks with host-scoped damage and retirement. Qualify the Bubble package for full lifecycle including wallpaper wake/vestige.

## Current state (from docs)

- The Bubble package candidates exist: `examples/shaders/wasm-bubble/` and `examples/shaders/wasm-bubble-formation/`.
- **Qualified so far:**
  - The native material fixture saved 15 top-down RGBA frames per driver on NVIDIA GLES 3.2 and Mesa llvmpipe with actual GLES 3.0, covering several moving membrane aspect ratios with and without a synthetic backdrop, a four-hole/seventh-mask rupture, a formation companion, independent and combined film/microbubble draws, and four opening samples at 0.25 s intervals (seed 42).
  - Native cross-driver comparison: formation companion differed by 2/255, individual moving cases differed by up to 79/255 (this is native vs native across drivers, not package parity).
- **Open blockers (explicitly stated in `docs/unified-native-matrix.md`):**
  - Bubble's detached material lacks a qualified production output lease.
  - **Mapped refraction gap:** Needs a bounded sample of the lower scene at the window's z-position, not original or processed wallpaper. A native close from rest has no such image; an interrupted close can retain the last mapped copy. Test both and deny protected/exported pixels without treating shader UV clamps as isolation.
  - **Wake/vestige gap:** CPU-emitted glass deposits and wakes survive their window pose. They draw below the owner while it is present or after windows otherwise, on independent monitor clocks. A generic continuation needs bounded data, commit-once live publication and host-scoped damage and retirement; the existing one-texel wallpaper mailbox does not supply this behavior.
  - Requires independent lifetime and ordering of shell, window, torn film, droplets and pers... (truncated in matrix — see full source).
- Native Bubble: CPU seeded membrane/formation, rupture events, particles, moving wakes and vestiges; no portable GPU simulation. Multiple membrane/curl/film and instanced droplet/microbubble draws, plus wallpaper wake/vestige under or around windows.

## Scope

### In scope
1. **Mapped refraction:**
   - The native Bubble uses the rendered background (lower scene) as a refraction source at the window's z-position. This is different from sampling the original wallpaper or a processed version.
   - Determine what "bounded sample of the lower scene" means in terms of the package runtime:
     - Is there an existing authorized capture mechanism that can provide the lower scene at the window's z-position?
     - If not, what runtime capability is needed (e.g., a bounded scene capture pass that renders everything below the window's z-order into a texture)?
   - Implement or document the required runtime capability.
   - Qualify: refraction during Open (from rest), refraction during interrupted Close (retaining last mapped copy), and denial of protected/exported pixels.

2. **Wake/vestige independent clocks:**
   - The native Bubble emits glass deposits and wakes that survive after the window is closed. They draw on independent monitor clocks, not the window animation clock.
   - The current package runtime's wallpaper mechanism uses a one-texel mailbox, which does not support:
     - Bounded data (the wake/vestige state can be large)
     - Commit-once live publication (the wake should be published once and then drawn independently)
     - Host-scoped damage and retirement (the wake should retire when it settles, not when the window animation ends)
   - Determine what runtime changes are needed:
     - Does the wallpaper package format need to support persistent state beyond a single frame?
     - Does the runtime need a new "independent clock" mechanism for effects that outlive their triggering event?
     - How should retirement be triggered (settlement detection, timeout, explicit signal)?
   - Implement the required runtime changes and document them.

3. **Production output lease:**
   - The docs state that Bubble's detached material lacks a qualified production output lease.
   - Determine what "production output lease" means in this context: is it about the lifecycle of GPU resources (textures, buffers) that outlive the window animation?
   - Verify that all GPU resources used by the Bubble package (membrane textures, droplet instances, wake/vestige state) are properly allocated, used, and retired within the runtime's resource management.
   - Test retirement: close a window with active wakes/vestiges and verify that the resources are cleaned up without leaks or corruption of other effects.

4. **Full lifecycle qualification:**
   - Qualify the full Bubble lifecycle on both GLES backends:
     - Open (formation, inflation)
     - Move (with trails)
     - Resize (geometry change)
     - Close (rupture, debris)
     - Wake/vestige persistence after close
   - Compare against native on the same driver.

### Out of scope
- Changing the native Bubble solver or renderer.
- Adding new events beyond what native supports.
- GPU-based simulation for Bubble (native uses CPU; the package should use WASM for CPU-side work, not portable compute).

## Relevant files

### Source
- `src/window/bubble/BubbleFormation.cpp` / `.hpp` — formation/seeded membrane
- `src/window/bubble/BubbleDebris.cpp` / `.hpp` — rupture debris
- `src/window/bubble/BubbleRenderer.cpp` / `.hpp` — rendering (membrane, curl, film, droplets)
- `src/window/bubble/BubbleWake.cpp` / `.hpp` — wake emission and persistence
- `src/window/bubble/BubbleWallpaper.cpp` / `.hpp` — wallpaper wake/vestige
- `src/window/bubble/BubbleOptics.cpp` / `.hpp` — refraction/optics
- `src/window/bubble/BubblePackage.cpp` / `.hpp` — package integration (if exists)
- `src/shader/GlesRuntime.cpp` / `.hpp` — package runtime
- `src/wasm/WindowWorker.cpp` — WASM worker bridge

### Example packages
- `examples/shaders/wasm-bubble/effect.json` + assets
- `examples/shaders/wasm-bubble-formation/effect.json` + assets

### Tests and harnesses
- `tests/nested/bubble_package_evidence.py` — Bubble package evidence
- `src/window/bubble/tests/` — native Bubble tests (read for reference)
- `build/bubble-material-tests` — material fixture (for native reference)

## Acceptance criteria

For each of the following, produce evidence on **both** NVIDIA GLES 3.2 and Mesa GLES 3.0:

1. **Mapped refraction:** The package correctly samples the lower scene at the window's z-position for refraction. From-rest close has no refraction (no lower scene); interrupted close retains the last mapped copy. Protected/exported pixels are denied.
2. **Wake/vestige:** CPU-emitted glass deposits and wakes persist after window close on independent clocks. They draw below the owner while present, and after the window otherwise. Retirement occurs when they settle, not when the window animation ends.
3. **Production output lease:** All GPU resources are properly allocated and retired. No leaks after close with active wakes/vestiges.
4. **Full lifecycle:** Open, Move, Resize, Close, and wake/vestige persistence all match native visual output within tolerance on the same driver.

## Deliverables

1. Updated `docs/unified-native-matrix.md` — Bubble section: mark qualified sub-cases, document remaining gaps.
2. Updated `docs/unified-runtime.md` — Bubble section: update qualification status.
3. New capture directories with observations JSON and contact sheets.
4. If runtime changes are needed (scene capture for refraction, independent clock mechanism, resource lease), commit them with clear messages referencing this brief.
