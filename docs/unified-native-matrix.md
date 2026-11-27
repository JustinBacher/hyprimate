# Native capability and migration matrix — Phase A

This is an inventory of the **existing native implementations**, not a report of migration or verified parity. Native styles remain the reference implementations. A proposed approach is a hypothesis to qualify against those references, not a commitment to use compute or a claim that a package can express the effect today. The production lists are [`HyprWindowAnimations.hpp`](../src/window/hyprland/HyprWindowAnimations.hpp) and [`WorkspaceStyleList.hpp`](../src/workspace/WorkspaceStyleList.hpp); the generated configuration is [`config/settings.json`](../config/settings.json). Some older README overview text does not list every current style. GPU rasterization, shader animation, and GPU simulation are different things: existing effects do **not** opt into portable compute automatically ([compute guide](compute.md)).

## Public events and ownership

The shader package event vocabulary is exactly `open`, `close`, `move`, `resize`, `workspace`, `wallpaper` ([`Package.hpp`](../src/shader/Package.hpp), [`Package.cpp`](../src/shader/Package.cpp)). There is no separate public minimize, restore, focus, or wallpaper-change animation event in that ABI; do not infer support from underlying Hyprland callbacks. Window movement is gated by `window.movement.enabled`, which covers both move and resize; open and close have independent gates. A built-in selected by `window.style` and an independently selected external effect for each of the four window events are different routes. An empty effect or zero effect duration uses the native path. Workspace effects require `workspace.enabled`; `workspace.effect` selects the generic shader route over the selected built-in style, whose curve and capture/HUD policy still matter. Wallpaper has a generic `wallpaper.effect` route, **no separately selectable built-in wallpaper style**; Bubble and Burn do, however, draw native wallpaper-adjacent effects as part of their window styles. See [shader selection and environment](shaders.md#select-effects-independently).

| Public event | Native availability and reference | Lifecycle/qualification requirement |
|---|---|---|
| `open` | All eight built-in window styles below have an opening path; subject to eligibility, settings and usable capture. | Map/open owns the current raster; a real independent move/resize can interrupt an exclusive shader opening. Preserve native fade, geometry, capture/blur policy and exact handoff. |
| `close` | All eight have a close path, but may decline ownership and leave Hyprland's fadeout in charge. | Closing can interrupt opening or motion; acquire the correct retained fadeout, not a stale/reused identity. Fullscreen, protected/locked, unusable geometry or unsupported blur/capture can require native fallback. |
| `move` | All eight have some movement behavior; see per-style row. | Translation samples and release/settle matter, not just normalized progress. Workspace movement has separate policy. |
| `resize` | Paper, Smoke, Burn and Construction explicitly react to resize; Liquid, Cloth, Swarm and Bubble trigger their movement on **translation**, not resize alone. Resize may still change their input geometry. Construction's `native` variant explicitly opts out. | A held resize takes precedence over move for independently selected shader events; kind changes interrupt the previous instance. Test anchored edges and simultaneous translation/resize, not just a synthetic scale. |
| `workspace` | Four built-ins: Rotation, Planet Hop, Cube and Lava, including their variants below. Navigation and gestures use compositor capture/turn machinery. | Preserve both endpoints, direction, queued third destination, reverse/cancel and interactive gestures; include multi-output and special-workspace policy. |
| `wallpaper` | Generic package only, independently initialized per output; native background remains visible below it. Native Burn ground and Bubble wake/vestige are window-driven additions, not `wallpaper` packages. | Continuous duration 0 keeps evaluating; positive duration settles and stops scheduling. Respect source authorization, output recreation, lock, layer order, replay without advancing, and optional reactive environment. |
The internal `window.style = "shader"` entry is the **generic package adapter**, not a ninth native reference effect or a built-in visual style ([`ShaderStyle.hpp`](../src/window/shader/ShaderStyle.hpp), [`ShaderLiveStyle.cpp`](../src/window/shader/ShaderLiveStyle.cpp)). It adapts package instances to `open`, `close`, `move`, and `resize`, pins program generations to active animations, and has mapped-source/protected-close eligibility checks. It is part of the native runtime, but must not be counted as an already migrated native style; the package ABI additionally exposes workspace and wallpaper in their own routes.

Routing and eligibility are implemented in [`WindowAnimationsMapped.tpp`](../src/window/WindowAnimationsMapped.tpp), [`WindowAnimationsClose.tpp`](../src/window/WindowAnimationsClose.tpp), [`WindowTracker.cpp`](../src/window/WindowTracker.cpp), and [`WorkspaceAnimation.cpp`](../src/workspace/WorkspaceAnimation.cpp). Tests are evidence of intended cases, not an assertion that the current build or a future port passed: [`WindowAnimationsTests.cpp`](../tests/WindowAnimationsTests.cpp), [`WorkspaceTurnTests.cpp`](../src/workspace/tests/WorkspaceTurnTests.cpp), and [`PackageTests.cpp`](../src/shader/tests/PackageTests.cpp).

## Native window styles

Each row describes the normal built-in path, not a universal guarantee for every configuration. `CPU` includes host-side control and geometry; `GPU simulation` identifies persistent simulation rather than ordinary vertex/fragment shading. Unless otherwise indicated, a current per-style comparative migration benchmark is **unmeasured**. References name entry points as well as representative mechanics/renderers; tests live beside the corresponding style and in `tests/`.

| Style and events | CPU/state and GPU simulation | Render passes, geometry, dependencies | Migration gaps / proposed qualification |
|---|---|---|---|
| **Liquid** — open edge pop, close edge drain/splash, translated move; resize-only not a motion trigger. | CPU `LiquidMesh` tracks translation, spring/viscosity/inertia and settling; `EdgeTransition` chooses screen/work-area and origin/nearest edges. No portable GPU simulation is used. | Deformable window mesh and edge liquid/splash, with screen geometry and neighbouring-window placement; [`LiquidLiveStyle.cpp`](../src/window/liquid/LiquidLiveStyle.cpp), [`LiquidMesh.cpp`](../src/window/liquid/LiquidMesh.cpp), [`EdgeTransition.cpp`](../src/window/liquid/EdgeTransition.cpp), [`LiquidPose.cpp`](../src/window/liquid/LiquidPose.cpp). | Reproduce deformation, first/last window edge selection and splash outside capture, plus interrupted open→motion→close and zero-strength native fallback. A field-backed solver is a candidate only if transfer and visual results justify it. |
| **Cloth** — gathered opening, curtain exit, translated movement; resize-only not a movement trigger. | CPU cloth physics, fixed-step playback and worker publication; drag, gravity, flutter, collision and settling carry state. No portable GPU simulation. | Textured deformable sheet, folds/shading and screen-edge exit; [`ClothSimulation.cpp`](../src/window/cloth/ClothSimulation.cpp), [`ClothWorkers.cpp`](../src/window/cloth/ClothWorkers.cpp), [`ClothPlayback.cpp`](../src/window/cloth/ClothPlayback.cpp), [`SheetRenderer.cpp`](../src/window/shared/SheetRenderer.cpp). | A parallel field/constraint solver would need fixed-step, contacts, publication, edge and interruption equivalence, not merely a displaced quad. [`ClothReplay.md`](../src/window/cloth/tests/ClothReplay.md) describes displayed-state replay limits. |
| **Paper** — physical open/crumple close, live move **and** resize (`flutter`/`glide` and resize controls). | CPU worker solves stateful sheet folds, contacts and plastic bends; publishes completed poses, retaining state through reversal. No portable GPU simulation. | Depth-tested printed sheet with self-occlusion and directional shadow/light map; distinct live/scratch renderers; [`PaperLiveStyle.cpp`](../src/window/paper/PaperLiveStyle.cpp), [`PaperRenderMesh.cpp`](../src/window/paper/PaperRenderMesh.cpp), [`PaperMaterial.cpp`](../src/window/paper/PaperMaterial.cpp), [`PaperWorkers.hpp`](../src/window/paper/PaperWorkers.hpp). | Dense contact, topology, hidden preparation, worker cancellation, original UV orientation, shadowing and exact flat handoff exceed a simple fragment port; qualify fixed seeds, transitions and overload. Historical measurements and a detected long hold are in [Paper investigation](paper-crumpling-investigation.md), not proof of present parity. |
| **Swarm** — agents assemble/disperse on open/close and loosen/reform during translation; resize-only not a movement trigger. | CPU seeded flock, spatial interaction and tile homes; fixed 1/120 s steering, up to 400 agents; held drag can wander until release. No portable GPU simulation. | Capture tiled among agents plus instanced creature sprite artwork; embedded sprite assets and optional surface presentation; [`Swarm.hpp`](../src/window/swarm/Swarm.hpp), [`Swarm.cpp`](../src/window/swarm/Swarm.cpp), [`SwarmRenderer.cpp`](../src/window/swarm/SwarmRenderer.cpp), [`SwarmSpriteLoader.cpp`](../src/window/swarm/SwarmSpriteLoader.cpp). | Portable independent agent updates are plausible, but neighbourhood interactions, deterministic seeds, crowd avoidance, sprite assets, edges and same-frame client pixels need an explicit design and measured comparison. |
| **Bubble** — formation/inflation open, rupture close, translated motion with trails; resize-only not a motion trigger. | CPU seeded membrane/formation, rupture events, particles, moving wakes and vestiges; no portable GPU simulation. | Multiple membrane/curl/film and instanced droplet/microbubble draws, plus wallpaper wake/vestige under or around windows; [`BubbleFormation.cpp`](../src/window/bubble/BubbleFormation.cpp), [`BubbleDebris.cpp`](../src/window/bubble/BubbleDebris.cpp), [`BubbleRenderer.cpp`](../src/window/bubble/BubbleRenderer.cpp), [`BubbleWake.cpp`](../src/window/bubble/BubbleWake.cpp), [`BubbleWallpaper.cpp`](../src/window/bubble/BubbleWallpaper.cpp). | Requires independent lifetime and ordering of shell, window, torn film, droplets and persistent wake; preserve interruptions and bounds. Candidate fields/particles do not by themselves provide the screen-layer or event coupling. |
| **Smoke** — open condensation, close dispersal, move and resize with reforming/wisps. | CPU `Smoke` controls seeded transit, mass, velocity and lifetime; **GPU raster fluid simulation** uses persistent intermediate textures/passes, distinct from portable compute. | Fluid/material and source compositing over a bounded larger-than-window domain; [`Smoke.hpp`](../src/window/smoke/Smoke.hpp), [`SmokeLiveStyle.cpp`](../src/window/smoke/SmokeLiveStyle.cpp), [`SmokeMaterial.cpp`](../src/window/smoke/SmokeMaterial.cpp), [`SmokeRenderer.cpp`](../src/window/smoke/SmokeRenderer.cpp), [`shaders/`](../src/window/smoke/shaders/). | Map existing texture feedback and resolution, injection, advection/decay, source masks and trailing lifetime before considering field kernels. Preserve the captured source on close interruption and compare on both compute backends, not just the terminal image. |
| **Burn** — opening ignition, close `curl`/`consume`, moving/resizing wallpaper damage. | CPU front and detached debris plus independent per-output/workspace 96×64 damage/heat areas (maximum eight); healing and debris have their own clocks. No portable GPU simulation. | Depth-tested curling textured sheet, fragments, smoke/embers and under-window wallpaper ground passes; relies on rendered background and compatible retained fadeout, not per-flake snapshots. [`BurnDynamics.cpp`](../src/window/burn/BurnDynamics.cpp), [`BurnGround.hpp`](../src/window/burn/BurnGround.hpp), [`BurnGroundDraw.cpp`](../src/window/burn/BurnGroundDraw.cpp), [`BurnRenderer.cpp`](../src/window/burn/BurnRenderer.cpp); [Burn behavior](burn.md). | Needs screen-scoped state, background sampling and damage across workspace/output, occlusion/order, bounded residency and distinct burn/heal lifetimes. A generic per-window shader alone is insufficient. Test workspace switch, resize, long drag gaps, blur/protection and unload. |
| **Construction** — crew-built open; `native`, `crew_carry`, `crane`, `piece_by_piece` move variants; resize is native for `native`, intact crew stretch otherwise; regional implosion close. | CPU seeded jobs, worker/station choreography, region placement and close-site state; no portable GPU simulation. | Live client cuts or intact image, connected close mesh, crane/crew atlas and separate warped native blur matte; original embedded SVG/PNG art. [`ConstructionLiveStyle.cpp`](../src/window/construction/ConstructionLiveStyle.cpp), [`ConstructionRenderer.cpp`](../src/window/construction/ConstructionRenderer.cpp), [`ConstructionCloseSite.cpp`](../src/window/construction/ConstructionCloseSite.cpp), [Construction study](construction.md). | Preserve per-region live imagery, station scheduling, crop/blur, screen-edge routing and privacy; unsafe close during a posed opening/crane or unavailable source remains native. Its documented integration is experimental, not qualified by this inventory. |

The [ordinary Liquid candidate](unified-runtime.md#pre-paint-window-lifecycle-and-liquid)
now uses the shared CPU solver through WASM and passed numeric placement
and geometry comparisons plus private compositor open and movement draws.
An offscreen asymmetric-source raster comparison covered 80 opening and
49 translated-movement frames on NVIDIA GLES and Mesa GLES 3.0. On common
covered pixels the maximum RGB difference was 1/255 and alpha matched;
Mesa had one coverage-edge difference in each sequence. Retimed Open and
interrupted Open followed by Close matched within the same channel
envelope using a synthetic retained source. These comparisons do not
cover native blur or compositor capture. Recentered close cannot yet be
authorized on the pinned compositor, and the native implementation
remains selected by name.

The [Cloth worker candidate](../examples/shaders/wasm-cloth/) covers
integral, scale-1 translated Move with fixed capture dimensions. Its
seeded replay compared 63 published poses against the native stepper on
NVIDIA GLES and Mesa GLES 3.0, with exact position, quantized shade,
bounds and alpha values. An asymmetric-source raster comparison at the
same poses, with shading enabled and disabled, differed by at most 2/255
per common-pixel channel and at most two coverage-edge pixels per frame.
Completion reached the package one worker publication after the native
reference. A private NVIDIA compositor run
exercised held translation, reversal, release and flat handoff; those
live screenshots are not phase-matched pixel parity. The separate
[normalized Resize worker](../examples/shaders/wasm-cloth-resize/) covers
translated Resize with changing fractional extents at scale 1. It reprojects
and relights the delayed pose against the currently authorized capture. Its
changing-aspect oracle passed on both GLES contexts with shading off/on and
nonzero shine, and the private top-left reversal witness reached the outer
transformer with a different receipt/source extent, visible current client
pixels, exact flat handoff, and fail-closed source denial. Size-only Resize
does not start native Cloth or either worker. Open/Close remain native;
Move worker v1 retains its fixed-extent receipt contract.

The [Paper worker candidate](../examples/shaders/wasm-paper-worker/)
verified fixed-size Flutter and Glide movement, exact native positions and
normals, and upright print during live movement and reversal.
Phase-matched RGBA frames were checked on NVIDIA GLES 3.2 and actual
Mesa GLES 3.0: Flutter, default Glide and tuned Glide, with independent
desktop shadow and self-shadow witnesses. This Move worker still does not
handle Open, Close or changing capture size.
A separate [Paper Resize package](../examples/shaders/wasm-paper-resize/)
uses the synchronous lifecycle with matched native rendering on both GLES
contexts and exact live handoff after anchored growth and reversal.
Move and Resize do not transfer state to each other. Their v3 producers do
publish the last successfully drawn PIH1 v2 grid for the separate
[Paper crumple Open/Close package](../examples/shaders/wasm-paper-crumple/).
That package also continues visible Open from the exact acknowledged solver
checkpoint and starts fresh Close flat; an interrupted bent effect never falls
back to a flat Close. Its scoped Low/Medium Open raster parity and native-default
limits are recorded in [the runtime report](unified-runtime.md). Fresh-flat and
interaction-seeded Close passed the original raster limits on both GLES backends,
with exact erasure and malformed/wrong-serial handoff rejection. The private
60 Hz lossless-video witness passed fresh, visible-Open, active-Move and
active-Resize Close with fade on/off, no interrupted flat frame, exact wallpaper
erase and no native fallback. High quality,
native blur, fractional/scaled capture and every seed remain unqualified.
The [Swarm candidate](../examples/shaders/wasm-swarm/)
verified integral fixed capture and the exact settled endpoint. Seeded
standalone replay additionally matched 95 published Open poses and, for a
40-tick held translation followed by release, 139 Move poses with natural
regrouping on the same tick, on NVIDIA GLES and actual Mesa GLES 3.0.
Eight phase-matched raster samples used the original spider atlas and a
premultiplied asymmetric client. The worst channel deltas were 5/255 on
NVIDIA and 1/255 on Mesa. Private Open and held-pointer Move runs exercised
visible assembly/deformation and exact settled endpoints with no fallback.
Fresh and retained Open/Move-to-Close additionally matched native meshes and
sampled frames on both drivers. The private Close witness reached exact
erase and refused protected source acquisition. Resize, fractional/scaled
placement and workspace motion remain outside this qualification.

## Native workspace styles

All rows below are the `workspace` event, not wallpaper events.
[`WorkspaceTurn.hpp`](../src/workspace/WorkspaceTurn.hpp) and
[`WorkspaceTransition.hpp`](../src/workspace/WorkspaceTransition.hpp)
own turn identity, presented position/velocity, retargeting and capture
lifetime. Capture is constrained by monitor, layer ordering, privacy and
output lifetime. Package-qualification details are in the
[runtime report](unified-runtime.md#focused-planet-hop-package);
the table describes the native workloads.

| Style / variants | CPU/state and GPU simulation | Rendering / dependencies | Migration gaps and qualification |
|---|---|---|---|
| **Rotation** — `still`, `morph`, `background`, `wallpaper` gap fills; optional static overlays. | CPU direction, journey progress and curve; no persistent GPU simulation. | Circular rigid workspace geometry, wallpaper bridge or background/color/blur fill, optional native HUD; [`RotationRenderer.cpp`](../src/workspace/rotation/RotationRenderer.cpp), [`RotationGeometry.cpp`](../src/workspace/rotation/RotationGeometry.cpp), [`GapFill.hpp`](../src/workspace/rotation/GapFill.hpp). | A pair of flat shader snapshots does not reproduce layered wallpaper matching, bridge/blur or static shell; preserve geometry and live capture policy, forward/reverse, gaps and overlays. Per-style migration timing unmeasured. |
| **Cube `solid`** | CPU path, tilt and zoom from variant-specific settings; no GPU simulation. | Source and destination composite textures on outside faces of a solid cube using mesh/material and perspective; [`CubeMesh.cpp`](../src/workspace/cube/CubeMesh.cpp), [`CubeMaterial.cpp`](../src/workspace/cube/CubeMaterial.cpp), [`CubeRenderer.cpp`](../src/workspace/cube/CubeRenderer.cpp). | Preserve outer face orientation, seams, winding, direction, mid-turn zoom/tilt and endpoint handoff; measure capture and GPU draw separately. |
| **Cube `inside_out`** | Same turn owner, but its own tilt/zoom settings; no GPU simulation. | Inner room walls, not merely an alias for the outer solid cube; same Cube mesh/material files. | Validate room-facing geometry, texture orientation, clipping, perspective, reversal and endpoint continuity separately from `solid`; comparative performance unmeasured. |
| **Planet Hop** — layouts `focused`, `monitor`, `all`, `solar_system`; window `surface`/`floating`/`fade`, overlay `world`/`hud`/`fade`. | CPU workspace inventory, scene/camera and curved journey, thumbnail scheduling and endpoint refresh; no portable GPU simulation. | Layered wallpaper, shells, surface mesh, separately captured floating windows, optional stars, atmosphere, lighting, clouds and depth; optional libpng depth map. Inactive previews are GPU thumbnails, at most one capture per output frame and two million texels per journey. [`PlanetScene.cpp`](../src/workspace/planet_hop/PlanetScene.cpp), [`PlanetGlPasses.cpp`](../src/workspace/planet_hop/PlanetGlPasses.cpp), [`WorkspacePreviews.cpp`](../src/workspace/WorkspacePreviews.cpp), [Planet Hop](planet-hop.md). | Requires multi-world inventory and multi-pass/layer capture beyond two static endpoint samplers. Preserve live boundaries, native HUD/blur, capture protection, output ownership, spring response and third-destination queue; test all layouts and quality/feature combinations. Offscreen profile command exists below, no migration comparison. |
| **Lava** — `cooling_flow`, `basalt_flow`, `pahoehoe`, `crust_plates`; `melt_with_workspace` or `burn_up`. | CPU inherits `workspacesIn` timing/direction and packs material parameters; shader-generated flow is not a persistent fluid simulation. | Full-scene endpoint textures and procedural fragment material; `burn_up` additionally uses before/after-window and overlying-coverage capture planes. [`LavaStyle.hpp`](../src/workspace/lava/LavaStyle.hpp), [`LavaCapture.cpp`](../src/workspace/lava/LavaCapture.cpp), [`LavaRenderer.cpp`](../src/workspace/lava/LavaRenderer.cpp), [`LavaShaders.hpp`](../src/workspace/lava/LavaShaders.hpp), [Lava](lava.md). | A single pair of generic snapshots cannot reproduce `burn_up` window contribution and shielding. Preserve all four materials, both directions and behaviors, native spring/Bezier timing and special-workspace restrictions; profile is synthetic, not migration evidence. |

The `scene_stack` profile now gives Planet Hop wallpaper-only images,
per-stage coverage and bounded refresh history for each endpoint.
`window_coverage` cannot substitute for it: the `before_windows` image
already contains the bottom shell, which Planet Hop lights and positions
independently from the wallpaper. Named private depth supports the native
opaque/body and read-only foreground ordering. The live-layer variant matches
stationary HUD for focused surface and fading windows. Wider layouts,
individually anchored floating windows and inactive preview inventory still
need separate capture capabilities; the focused scene stack cannot supply them.

## Timing, state, safety and candidate design

* Native open/close and workspace durations are milliseconds, with zero skipping the plugin transition; Liquid and Swarm can retain natural timing. Defaults and overrides are documented in [`README.md`](../README.md) and `config/settings.json`. Burn's debris/ground and Bubble/Smoke tails can outlive the window timeline; stop scheduling only when the independent visual state settles. Window `step_clock` rejects invalid/long elapsed intervals and repeated stalls rather than blindly catching up ([`WindowAnimationClock.cpp`](../src/window/WindowAnimationClock.cpp)).
* One mapped presentation owns a raster/timeline at a time. Movement or resize can end an opening; closing can retain existing style state or interrupt and reacquire another style. Resize precedence, reload generation pinning, held versus settled motion, same-frame handoff and read-only capture/replay are observable behavior, not cosmetic details. [`0003-window-animation-state-ownership.md`](adr/0003-window-animation-state-ownership.md) documents deferred release while draws borrow state.
* Workspace reversal is based on the **last presented** position and velocity, not an unpresented speculative frame; source/destination bindings remain stable. Third-workspace requests queue legs. Planet Hop uses an 800 ms default total journey independent of skipped workspace count; Lava inherits native animation timing. Capture failures, session lock, `no_screen_share`, output changes, stale queued passes, protected fadeouts and blur incompatibility must preserve compositor ownership or the documented safe fallback, never expose retained protected pixels. See [Planet Hop capture and safety](planet-hop.md#capture-and-safety) and [Lava window behavior](lava.md#window-behavior).
* Generic v1 packages provide typed private persistent/transient fields, ping-pong and initialize/update kernels; rendering samples fields. Native GLES compute and the GLES 3.0 SLIBS raster route share the portable kernel ABI, with no host readback required for presentation. Kernels lack scatter writes, atomics, shared memory and barriers; resource budgets and context ownership apply ([compute guide](compute.md)). These constraints are material for neighbourhood contact, variable topology, choreography, cross-window/screen state and compositor-owned captures. A built-in can remain CPU/stateful or use existing raster feedback where that is the better fit; benchmark instead of assuming GPU wins.
* Proposed qualification: inventory and retain the reference, specify per-event inputs/outputs and authorized resources, prototype only representable passes, then compare seeded intermediate frames, geometry, alpha/blur, layer ordering, endpoint and native handoff under normal and interrupted timelines. Exercise reverse/cancel/third destination, multiple outputs/scales, protection/lock, resize, reload, stalls and unload. Measure cold setup separately from warm CPU submission, GPU completion, capture, memory and presentation cadence; record resolution, GPU/driver, workload, sample counts, percentiles, uncertainty and failed controls. No current qualification result is implied.

### Geometry migration constraints

| Native workload | Actual index behavior | Package requirement |
|---|---|---|
| Cloth | Grid connectivity is fixed, but `project_sheet` reorders 6,272 triangles by depth. The indexed path streams 37,632 index bytes every draw. | Preserve the order. Expanded vertices work but increase the window payload from 89,616 to 301,056 bytes before the shade pass. Measure the compact path with validated mutable indices rather than assuming expansion is equivalent. |
| Construction close | Floor culling and crop clipping rebuild and compact the emitted triangles. Up to 66,912 bytes of 16-bit indices are submitted per mesh. | Preserve compact ordered uploads and the active index prefix. Open/move already fit instanced quads. |
| Paper | Open/close can split or collapse simulation faces; the material expands four draw triangles per published face and submits no indices. | CPU connectivity belongs in guest simulation state. Rendering can use the same expanded mesh and draw prefix, or immutable repeated local indices. |
| Burn | Flat/curl topology is fixed; debris changes the active draw/instance counts, not index values. | Use fixed geometry and dynamic draw counts. Environment and independent debris lifetime remain separate gaps. |

### Window lifecycle is a separate migration gate

* **Liquid** can render with the existing indexed mesh and a 0-or-576-vertex
  meniscus prefix. It cannot yet reproduce native visual ownership: the
  240 Hz solver drives the real opening window before layout/damage, carries
  the current pose into close, relocates the presentation over an authorized
  fadeout and settles on physical state rather than a mandatory fixed timer.
  Host-side placement must remain separately authorized from sampling.
* **Swarm** also needs continuous agents and RNG state across an interrupted
  open-to-close transition, and exact docking after translation. Its
  source-over tiles, additive material and destination-alpha sprite passes
  need a rendering contract as well as bounded instancing.
  Native projection now shares the Hyprland-free
  [`SwarmGeometry.hpp`](../src/window/swarm/SwarmGeometry.hpp)
  implementation without copying vertex streams. The native path
  [rendered Open, translated Move, and interrupted Close](/var/tmp/hyprimate-swarm-geometry.kOZ9c4/native/)
  after extraction. This is a native renderer check, not package parity.
  The Open port still needs to publish exact texture, mesh, and blend
  stages, including the native `2 × rounded width + 2` layer and its
  standing-half field; the edge-set ABI supplies its seeded spawn sides.
* **Bubble** can reuse its native 512×32 thin-film table as an ordinary
  [RGBA16F asset](unified-runtime.md#half-float-material-tables). Its window
  material needs bulk Project-owned uniform blocks and exact
  destination-over for companions behind the membrane. Existing mesh
  inputs can carry the original droplet, curl, and microbubble geometry.
  These are separate from two host integration gaps:
  * Mapped refraction needs a bounded sample of the lower scene at the
    window's z-position, not original or processed wallpaper. A native
    close from rest has no such image; an interrupted close can retain
    the last mapped copy. Test both and deny protected/exported pixels
    without treating shader UV clamps as isolation.
  * CPU-emitted glass deposits and wakes survive their window pose.
    They draw below the owner while it is present or after windows
    otherwise, on independent monitor clocks. A generic continuation
    needs bounded data, commit-once live publication and host-scoped
    damage and retirement; the existing one-texel wallpaper mailbox
    does not supply this behavior.
    See the [shared continuation contract](window-continuations.md) for
    the proposed ingress, placement, replay, and trust boundaries.
* **Smoke** has an ordinary candidate using ordered raster MRT and
  ping-pong passes, 3D noise, and a fixed first-owner allocation through
  resize. [Independent same-driver replay tests](unified-runtime.md#smoke-package-candidate)
  retain all 27 solver draws and compare Move, Resize, replay, and Bottom
  Close on both GLES contexts. Private references also include Open.
  Workspace capture behavior, scaled and concurrent workloads, and
  end-to-end cost still gate retirement.

## Evidence and reproducible entry points

These are existing commands/artifacts, **not commands run for this inventory**. They require matching built artifacts, drivers and the dependencies described in their source documentation; use fresh private output directories and inspect their provenance and failed cases. Do not infer current parity from an older or synthetic result.

```sh
# Private window visual exploration; Alt+drag and Alt+right-drag drive move/resize.
tests/nested/run.sh --no-build --style burn
# Burn private captures and optional recording.
/usr/bin/python tests/nested/burn_evidence.py build/burn-review --record
# Construction blur: opening, carry, resize, close.
python3 tests/nested/construction_blur_evidence.py /tmp/construction-blur-proof --plugin /absolute/path/hyprimate.so
# Workspace keyboard, forward/reverse/cancel/interruption/continuous; native/disabled/rotation only.
python3 tests/nested/workspace_swipe_evidence.py --plugin build/hyprimate.so --probe build/workspace-swipe-probe.so --out /tmp/hyprimate-swipe-evidence
# Synthetic workspace renderer captures/profiles, excluding compositor capture and display.
EGL_PLATFORM=surfaceless build/lava-renderer-tests --capture /tmp/hyprimate-lava
EGL_PLATFORM=surfaceless build/lava-renderer-tests --profile
EGL_PLATFORM=surfaceless build/planet-renderer-tests --profile 2560 1440 120
# Private generic package/window and wallpaper integration, not native-effect parity.
python3 tests/nested/shader_evidence.py build/shader-window-evidence --plugin build/hyprimate.so
python3 tests/nested/wallpaper_evidence.py build/shader-wallpaper-evidence --plugin build/hyprimate.so
python3 tests/nested/environment_evidence.py build/shader-environment-evidence --plugin build/hyprimate.so
# A/B indexed versus expanded native window mesh, with a private parent and selected device.
tests/nested/indexed_mesh_bench.sh --style cloth --rounds 3 --seconds 20 --windows 1 --private-kwin /dev/dri/renderD128 --out /tmp/hyprimate-indexed-bench
```

* [Paper investigation](paper-crumpling-investigation.md) records historical native and prototype timings, memory, nested clips and limitations. For example an intermediate 1280×720 physically crumpled pose measured 0.142 ms CPU submission / 0.195 ms GPU query per draw for one window on RTX 2070 SUPER, excluding simulation, capture, final host composite and vsync; it is not a current end-to-end frame time. The investigation also records a 433 ms displayed hold missed by endpoint checks.
* [Construction study](construction.md) identifies paired native recordings, scale, hashes, blur and privacy limitations; [Burn](burn.md) describes private PNG/video and `measurements.json` outputs. Root demo videos are visual examples, not controlled parity baselines.
* [Portable compute benchmarks](compute-benchmarks.md) report a bounded offscreen stencil/particle microbenchmark with validated rows, not timings for native styles. Its nested one/four-instance comparison and matched unused-feature baseline failed noise/drift gates; no accepted native regression or physical-display latency result follows. [Shader benchmarks](shaders.md#architecture-and-performance) concern generic packages, not built-in migration. Other per-style comparative performance and parity remain unmeasured unless a specific cited report says otherwise.

### Current Smoke material reference

The native CPU solver test passed. The same deterministic material fixture
passed on NVIDIA GLES and Mesa forced to GLES 3.0, saving 841 frames per
backend. [Selected edge, interior, and resize frames](/var/tmp/hyprimate-native-smoke.wmSMRH/oracle/native-paired-material.png)
and [pixel deltas](/var/tmp/hyprimate-native-smoke.wmSMRH/oracle/material-pixel-deltas.json)
compare native against native. The 99th-percentile maximum RGB-channel
delta across each of the four selected frames was 1–17 out of 255 over
the union of non-backdrop pixels. This shows native floating-point
differences across drivers, not tolerance for reducing solver or trail
quality.

The fixture's synchronized 1920×1080 material step plus composite averaged
0.31 ms/frame on NVIDIA and 38.05 ms/frame on software Mesa over five
samples. These are offscreen reference measurements, not compositor
timings or a qualification threshold. Reproduce with
`EGL_PLATFORM=surfaceless build/smoke-material-tests --capture-dir <existing-directory>`;
use disk-backed storage for the full capture.

### Current Bubble material reference

The deterministic native material fixture saved 15 top-down RGBA frames
per driver on NVIDIA GLES 3.2 and Mesa llvmpipe with actual GLES 3.0.
It covers several moving membrane aspect ratios with and without a
synthetic backdrop, a four-hole/seventh-mask rupture, a formation
companion, independent and combined film/microbubble draws, and four
opening samples at 0.25 s intervals (seed 42). The fixture preserves
alpha for comparison rather than adding a solid background.

[Visual pairs](/var/tmp/hyprimate-native-bubble.OnX2fu/native-cross-driver.png)
and [numeric comparison](/var/tmp/hyprimate-native-bubble.OnX2fu/native-cross-driver.json)
are native versus native, not package parity. At the 99th percentile of
the per-pixel maximum RGBA channel delta over nonzero-alpha pixels, the
formation companion differed by 2/255, but individual moving cases
differed by up to 79/255. Compare a future package with the native
reference on the **same** driver. A raw fixture does not certify lower
scene authorization, z-order, output lifetime, or private compositor
frame time.

```sh
cmake --build build --target bubble-material-tests
mkdir /tmp/bubble-ref
EGL_PLATFORM=surfaceless build/bubble-material-tests --capture-dir /tmp/bubble-ref
```

For the Mesa lane, also set `MESA_GLES_VERSION_OVERRIDE=3.0`,
`LIBGL_ALWAYS_SOFTWARE=true`, and `__EGL_VENDOR_LIBRARY_FILENAMES` to the
local Mesa EGL vendor JSON, then pass `--require-es30`.
