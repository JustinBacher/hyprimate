# Per-event window styles and compositor handoffs

**Status: Implemented.** The selection API and compositor handoff are shipped; the original proposed generated `.style` overrides were superseded by runtime package selection. See [the current configuration example](../docs/shaders.md#select-and-configure-effects-from-lua).

## Delivered

- `093bf6b` introduced runtime effect selection and options. Select a shipped or third-party package with `window.effect`; override it under `window.open`, `window.close`, `window.movement`, or `window.resize`. Options resolve from event to window to package defaults. An unsupported inherited event stays native; an unsupported explicit binding is an error. `ff6b3c6` made native behavior the default when no effect is selected.
- `4555338` separated event enablement and ownership. A different effect takes over with a fresh owner; it does not inherit the outgoing effect's simulation. Disabled resize stays native even if the same frame moves the window or a movement effect is already running.
- `a413e1c` added a 120 ms presentation blend for eligible mapped and Close frames, with paired-blur support. It holds a private copy of the outgoing display image while the incoming effect prepares its first frame (up to 80 ms), with a 64 MiB limit. Capture, mirrors, workspace switches, session lock, and protected content do not reuse those pixels.
- `cb5cd2f` added live coverage for resize disabled during a combined move/resize and for Swarm resize beside Smoke movement. `87ce9d7` documented the Lua API and the blend.

## Qualification and remaining work

The implementation run reported 22/22 live mixed-effect checks and a passing live configuration script; a separate earlier run passed with blur enabled. These apply to the implementation run, not every later revision. The repeatable entry points are `tests/nested/mixed_effect_evidence.py` (add `--blur` for paired blur) and `tests/nested/effect_config_evidence.py`, with a matching plugin and installed or staged shader packages.

**Planet evidence tooling (fixed):** The three older Planet Hop evidence tools (`planet_memory_diagnostic.py`, `planet_popup_blur_evidence.py`, and `private_vkms_hypr_evidence.py`) were failing against the CMake-installed `shaders/planet_hop` tree. The correction was applied across the memory, popup, and VKMS host and guest scripts. The shipped `config.json` is included in the strict frozen set. `effects/planet-hop` source paths and `bundled:planet-hop/...` aliases are unchanged. 37 targeted Python tests passed. Direct checks accepted real installed files through the memory and popup preflights and VKMS staging/frozen validation (fixture plugin). This does not imply live VM/GPU coverage: the optimized plugin did not contain the NUL-terminated root literal required by the older VKMS provenance guard, which remains unchanged.

- The implementation run reported an intermittent first Paper Open after a configuration change. The live cases were not run in this follow-up: Hyprland IPC was unavailable for render-node discovery. Retry with an explicitly selected compatible render node and current staged packages before changing handoff logic.
- The implementation run does not independently qualify every exclusion in the original acceptance matrix. In a future handoff change, specifically verify output changes, lock/protected windows, and capture fallback; a normal or blurred live pass is not evidence for those cases.
