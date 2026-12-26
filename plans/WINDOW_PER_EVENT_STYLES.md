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

### Paper Open: reproduced

On source `9c77357`, the stock opaque `mixed_effect_evidence.py` passed 22/22 without the fault. It counts Open setup as a start and aggregates mapped draws across Open and Move, so a pass does not prove Paper rendered during Open. The private session used Hyprland 0.57.2 under KWin on a verified RTX 2070 SUPER (`/dev/dri/renderD130`), with packages staged from the same source.

The focused trial design transitioned configuration to `paper/swarm/bubble` and `paper/cloth/paper`, each compared with a second Open without reconfiguration, with profiling before the first Move and full compositor logs retained. Raw logs reported the exact `shader open instance fault: worker window made no progress or failed` by window title.

| Configuration | First Open after change | Second Open, unchanged |
| --- | ---: | ---: |
| Opaque | 4/12 | 1/12 |
| Blur | 4/8 | 1/8 |

No Paper trial drew a mapped frame in the pre-Move sample (0/40), while all 20 preceding Swarm/Liquid controls did; the scope is the sampled interval, not a claim that Paper never draws.

The fault does not require reconfiguration. Logs, per-trial profiles, and summary are retained under `build-paper-open/` in the `paper-open-repro` checkout.

### Open-only isolation

On the same verified nested hardware and staged assets, Move, Resize and Close were disabled. Each window stayed mapped for 1.8 s before profiling stopped and teardown began.

- Stock opaque: all 12 Paper windows hit the warning and recorded no mapped draw (six after switching from Liquid, six unchanged); all 6 Liquid controls drew.
- Temporary diagnostics-only plugin (one production-equivalent shader-runtime object rebuilt with added trace statements, plugin import audit passed): all 12 opaque and all 8 blur Paper Opens hit the no-progress branch at 250–266 ms since the last observed progress; none hit the lease-failed or revoked branch; all 10 Liquid controls drew. The first selected Paper packets reported progress zero; none reached usable pose staging or recorded a mapped draw during the window, so no first usable pose time was measured.

The host deadline is confirmed. Local logs and profiles are in `build-paper-open/open-only-*`, the counts are in `build-paper-open/provenance/open-only-summary.json`, and the temporary probe source is in `build-paper-open/open-diagnostic/`. No runtime changes were committed.

### Why Paper Open stalled

1. `effects/paper-crumple/simulation.cpp` consumes 56 packing ADVANCE jobs (one step each) plus one finalize ADVANCE before the Open readiness bit goes from 0 to 1. `src/shader/GlesWindowLifecycle.cpp` publishes at the tail of each batch of up to 24 jobs, but waits for the previous tail's `committed_serial`. Stock gets to serial 25 (BEGIN + 24); the host sees progress zero and returns `Awaiting` without staging, so the next batch is never offered and the no-progress deadline trips.

2. In the first scratch variant, let `seen_serial` release the preparation gate. The host then observes tails 25 and 49 unready and 73 ready but with an empty index buffer. The host correctly skips drawing the empty packet, but the next advancing batches then run without publishing: ready-Open's publication gate still waits on the skipped packet's commit or pin. All eight Paper trials in this variant later report `worker result has no authorized frame` while continuing to select the stale packet. The bounded 64-entry receipt ring can also be overwritten by later nonpublishing jobs.

A second scratch variant released the outstanding publication gate for the skipped empty packet, without committing the packet or changing the timeout. That restored usable staging (serial 85 in these trials) and mapped drawing in 12/12 opaque and 8/8 blurred Paper windows, with no Open faults; all Liquid controls drew. Timing to first draw varied (roughly 169–1288 ms from the open request), so this diagnoses the stall, not latency targets. Evidence is in `build-paper-open/trace-*` and `build-paper-open/provenance/paper-open-gate-summary.json`.

### Paper Open fix

- Production releases the pending publication gate when the observed v3 Open packet is unready or ready-but-empty before the first draw; neither case acknowledges a frame as committed or drawn, and the 250 ms watchdog and handoff policy are unchanged.
- Lifecycle regression runs a real indexed v3 worker through multiple prep batches and ready-empty into a drawn frame; GLES and GLES 3.0 both passed, and the same test fails against stock and the prep-only variant.
- The rebuilt plugin passed its import audit; nested live Open-only checks with the staged Paper package rendered 12/12 opaque and 8/8 blur Opens with zero Open faults, plus 10/10 Liquid controls. Local evidence: `build-paper-open/provenance/paper-open-fix-summary.json`.

### Remaining handoff qualification

- The implementation run does not independently qualify every exclusion in the original acceptance matrix. In a future handoff change, specifically verify output changes, lock/protected windows, and capture fallback; a normal or blurred live pass is not evidence for those cases.
