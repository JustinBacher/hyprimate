# Unified effect runtime

All twelve built-in window and workspace effects run exclusively through Hyprimate's shader/WASM package runtime ([ADR 0004](adr/0004-package-only-runtime.md)):

- **Window effects (`effects/`):** `liquid`, `paper`, `cloth`, `swarm`, `bubble`, `smoke`, `burn`, `construction`.
- **Workspace effects (`effects/`):** `rotation`, `planet-hop`, `cube`, `lava`.

Production builds ship no native fallback renderers or per-effect backend switches; missing, declined, or faulted packages leave ordinary compositor presentation. Historical December 2026 native-to-package cutover logs and qualification narratives remain preserved in git history.

```mermaid
flowchart LR
    A[effect.json and assets] --> B[Package validation and program preparation]
    B --> C[Independent instance]
    C --> D[Live tick: initialize once, then update]
    D --> E[Ordered WASM, compute and raster passes]
    E --> F[Render from committed simulation state]
    C -->|Read-only capture| F
    E -->|Fault| G[Retire instance; adapter applies safe fallback]
```

## Contract and ownership

* **One schedule.** The version 2 CPU stage extends the existing phase order. It publishes typed parameters, complete buffers and compute fields, or a validated index-stream prefix. Rendering uses the existing GLES meshes and raster stages. Portable dispatch, hazards, backend selection and field sampling stay in the compute library; WASM sees no GL object names and cannot request readback. Version 1 and GLSL-only content do not instantiate WASM.
* **One owner per instance.** The prepared GLES program generation holds the immutable compiled module. Each instance owns its store, parameters, declared mutable GPU resources and current phase state. Synchronous CPU output bytes are borrowed through the host call. The opt-in [worker profile](wasm-effects.md#window-worker-profile-v1) instead seals a bounded packet and leaves upload and commit to the compositor. Ping-pong swaps occur after a producing invocation succeeds. There is no guest-memory snapshot.
* **Live versus replay.** Initialization and update consume only a live authorization. Duplicate or older ticks are ignored; replay skips the entire simulation schedule and uses committed frame uniforms, parameters and resources. A fault after a write is **not** rolled back by copying buffers or guest memory; the whole effect instance becomes unusable. A new successful allocation may replace it. Existing compositor adapters remain responsible for source authorization, protected content, fallback and keeping an already-submitted host target from being drawn over on failure.
* **Explicit source samplers.** For window-source raster shaders, `hypr_sample_source(vec2 uv)` remains the high-precision one-argument helper. The distinct two-argument overload `hypr_sample_source(lowp sampler2D src, vec2 uv)` samples an explicitly bound low-precision source; package authors declare that binding as `uniform lowp sampler2D u_window;` and map it to the named `source` input. Both forms retain the runtime's source authorization, privacy, crop, snapshot, alias, lock and export guards.
* **Resize and retirement.** Keeping the same resolved resource extents preserves the instance. Ordinary storage-changing resize or context replacement uses a fresh instance; release destroys the store without a guest callback. Synchronous window lifecycles can resize transient raster textures on an owning draw without replacing their WASM store or dynamic buffers. The extent comes from the projected capture and scale, not rounded frame uniforms; replay keeps committed storage. Persistent histories, worker profiles and compute-dependent storage do not gain a generic state-preserving resize path. Workspace and wallpaper still use the existing target-specific authorization and capture policies. No package can opt into more resources based on its installation path.
* **GL lifetime.** GPU objects remain owned and retired on the active GLES context as before. Typed uploads reuse portable field storage; generated vertex/instance buffers use a restored generic GLES buffer binding. Guest callbacks cannot issue arbitrary GL commands. No normal-path readback, filesystem read, or shader/module compilation occurs during a tick.

See [WASM authoring](wasm-effects.md) for the manifest, ABI and dynamic topology, and [depth-tested geometry](shaders.md#depth-tested-geometry) for package-owned private depth.

### Isolated window capture projection

Synchronous window lifecycle v1 packages may opt in to `window_lifecycle.capture_projection`. Its `project` names an exported `() -> i32` CPU function; `model_parameters` names existing typed parameters written by Observe, and `history_parameters` names existing typed parameters private to capture. Names are unique, and history is disjoint from the model and normal Project outputs. Observe must write every declared model value; the host publishes the complete validated model and observation atomically after Observe succeeds, before any owner Project or promotion. Capture can therefore use the latest successful observation even when an owner frame is still staged. Parameter reads use absolute manifest indices. Writes use invocation-local output slots: Observe uses its declared output order, and capture Project uses normal Project outputs first, followed by history in declaration order. Existing type, range and finite-value checks apply.

This capability is limited to synchronous lifecycles with GPU-owned mutable graphs; worker or normalized lifecycles, continuation producers, and mutable CPU-generated mesh or buffer outputs are not admitted. A lazy private WASM store and GPU lane share immutable prepared assets with the owner, but not the owner's mutable guest or GPU state. History starts at manifest defaults. Capture Project reads the actual authorized capture observation and the published model; it stages its outputs, pose and private history. They commit only after a successful private raster and state restoration. A projection or draw failure discards the entire private lane, including its store and history; a later permitted capture starts fresh. Program, context or resource invalidation resets the lane, and owner retirement destroys it.

Capture is a distinct internal draw role, not an owner draw or a replay promotion. It creates no owner proof, receipt, continuation or notice, and adds no guest imports. Existing owner and Replay behavior, source and target authorization, alias and query checks, export and lock restrictions, protected content handling and fallback remain in force.

An opted-in module must declare a linear-memory maximum of at most 16 MiB; both stores are charged at their bounded maxima and together fit the existing 32 MiB linear-memory ceiling. Owner and capture also share the existing 128 MiB instance-accounting ceiling, including all existing CPU and GPU charges, simultaneous old and new allocations, ancillary, depth and retired storage. Shared immutable assets are counted once; actual duplicates are charged separately. Existing table, fuel and host-call limits remain. These are admission/accounting limits, not a measurement of physical VRAM.

## Stock compositor-owned blur and Bubble backdrop

The [stock compositor-owned blur adapter](shaders.md#native-blur) covers synchronous, worker and normalized-worker mapped color/shape pairs, plus authorized fixed posed Close. Only raster replay is duplicated; simulation, uploads, worker promotion and handoff remain single-owner. Hyprland owns the backdrop, blur and final composition. This does not add stock recentered source proof, normalized Close, blurred worker-predecessor handoff, capture re-render qualification or an exact scene receipt.

### Stock Bubble backdrop

On stock Hyprland, mapped Bubble Open and Move may refract an authorized live lower scene; protecting a lower contributor denies lower-scene input and strips its sentinel from screencopy. Interrupted Close uses compositor-owned blur when a fixed Close can be paired with native blur, or fades the film without a backdrop (never reusing mapped refraction pixels). Detached Bubble wakes require capture-safe contributor tracking through retirement and exclusion from captures, which stock Hyprland does not supply, so detached wakes remain denied on stock hosts (see [window-continuations.md](window-continuations.md)).

## Known runtime and qualification limits

- **Physical presentation and timing:** Real-display presentation was qualified on a single SDR 1920×1080 100 Hz output (NVIDIA RTX 2070 SUPER). Other refresh rates, VRR, HDR10 (Cube), multi-output transitions and window events starting during a workspace slide remain unqualified.
- **Real GPU reset:** Recovery from a real graphics reset or compositor context loss is untested beyond offscreen EGL context-recreation tests.
- **Stock Hyprland continuation:** Stock presentation events cannot be tied to a submission, so detached continuations that require presentation association fail closed on stock Hyprland 0.57.2 (`stock continuation denied: previous frame unresolved`).
- **Style independence:** `style-independence-tests` enforce that the plugin runtime and workspace orchestration reach styles only through their style lists.
