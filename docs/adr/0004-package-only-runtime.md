# Production animations run through a single package-only runtime

Any conforming shader or WebAssembly package—bundled or third-party—uses the same Hyprimate capabilities. Hyprimate owns capture, scheduling, authorization, and compositing; packages own the animation. Production does not carry built-in native effect renderers or substitute a second animation renderer when a package is missing, declined, or faulted. Native simulation and material models that remain in the tree exist strictly as `BUILD_TESTING` / benchmark oracles.

## Declared capabilities and equal privilege

A package declares, per event (`open`, `close`, `move`, `resize`, `workspace`, `wallpaper`), the inputs and operations it requires and which ones are optional—such as retained window pixels, output placement, blur coverage, workspace views, or detached continuation output. Hyprimate checks declarations at preparation time, verifies the current scene can supply them before admitting an event, and revalidates permissions whenever ownership, privacy, or output state changes.

Installation path, package name, and bundled status grant no additional privileges. Incompatible manifest semantics require a versioned capability rather than silent reinterpretation. An optional capability may alter what the same package draws only when the package explicitly handles its absence; a missing required capability declines the event cleanly.

## Separate source, placement, and ownership

Retained-source paths keep three concerns separate in the shared runtime rather than in effect-specific adapters:

- **Source:** the isolated pixels a package may sample, addressed in source-local coordinates (never an unproven monitor framebuffer or guessed exterior pixels).
- **Placement:** where Hyprimate composites the rendered result, including offset, bounds, scale, transform, and clipping.
- **Ownership:** which window, event instance, output, and frame may borrow the source and present the result.

## Single admission and presentation model

Hyprimate does not suppress ordinary compositor presentation before accepting a usable package frame, and a failed frame never overwrites an already-submitted target. Replaying a committed frame never ticks WASM, advances simulation state, or publishes new continuations. Screen capture runs under its own authorization; a display draw does not authorize export.

On a missing package, runtime fault, or revoked grant, Hyprimate retires only the affected instance and releases its resources while sibling instances keep running. "No fallback" means no second animation renderer: the host compositor retains ordinary display, fadeout, and redaction whenever an effect cannot run.
