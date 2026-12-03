# Design: detached window-effect presentation

This is a design for Bubble and Burn, not a supported manifest feature. Their native renderers remain the references. It does not authorize an effect to sample any part of the compositor at the point where it draws.
The bounded broker and synchronous producer ingress are implementation groundwork,
not production display authorization. Stock Hyprland 0.57.0 and the locked
0.57.2 lack the exclusion fence through final copy and submission. Production
builds leave the adapter uninstalled. The private `BUILD_TESTING=ON`,
`HYPRIMATE_CONTINUATION_WITNESS=ON` build additionally requires an opt-in
Hyprland fence ABI 2 at runtime. That build probes only ordinary source-free
accepted-owner PostWindows placement; it does not authorize BODY, sampled
wallpaper, lower-scene refraction or the Burn observation route. Diagnostic-only
declarations never acquire native authority. No native renderer or default
selection has changed.

The [fixture and pinned patch](../tests/nested/fixtures/continuation_witness/)
document the private build and the separate stock-refusal and first-export
checks. Both hardware GLES and actual Mesa GLES 3.0 pass the synthetic
fixture's isolated consumer test.

The [private patched Hyprland 0.57.2 run](/var/tmp/hyprimate-first-export-oriented.VkA8mI/patched/patched/observations.json)
accepted the synthetic window's draw at submission 56. Submission 57
committed all 512 magenta pixels in the independently placed output
patch. The first ext-image-copy request came after that commit and used
the matching clean backing of submission 60, after the exclusion epoch
advanced from 6 to 8. The exported patch exactly matched the opaque
background. This proves first copy on this synthetic single-output
Wayland scene, not mirror, lock, protected-window changes, asynchronous
backend commits, multi-output cleanup or display presentation.

**Asynchronous submission remains blocked.** The pinned Aquamarine
interface advertises queued commits and can report a canceled result,
but provides no operation to recall a specific queued commit before a
late protection or export change becomes effective. A canceled status is
not a cancellation barrier. While a continuation observer or native
erase debt exists, the patched coordinator therefore uses synchronous
commits. Do not qualify asynchronous presentation from a receipt-only
test or from a synchronous VKMS page flip.

The optional [private first-mirror run](/var/tmp/hyprimate-continuation-first-mirror.UisdjK/evidence/patched/observations.json)
kept the first-copy client parked and then enabled a real native mirror.
Its first destination commit consumed the exact retained texture from
the first export, after a new clean source commit. The destination patch
matched the same exact background digest. This does not show a marker in
the retained mirror texture, or admission during a dirty submission.

The separate [protected-window run](/var/tmp/hyprimate-continuation-protected.ZSQTqB/evidence/patched/observations.json)
issued no capture request. A real `no_screen_share` change revoked the
continuation after the last marker-bearing submission (61). The same
cleanup serial transferred to and completed with a synchronous full
repair commit (62) while protection was still active. The witness
recorded metadata only while protected; after release, the first ordinary
commit (67) had the exact background patch in the new epoch. This tests
between-submission policy changes, not a change inside a draw or lock.

In the [private session-lock run](/var/tmp/hyprimate-continuation-lock.rkI16Q/evidence/patched/observations.json),
an actual `ext_session_lock_v1` client locked after the marker-bearing
submission (87). The owner's `no_screen_share` rule stayed off. Revocation
and the synchronous full repair (88) both recorded native session-lock
state; the witness used metadata only until unlock. The first ordinary
commit (95) then had the exact clean background patch in the new epoch.
There were no capture requests. This covers a single output and a
between-submission lock transition, not lock during an in-flight draw.

In the [two-output reconfiguration run](/var/tmp/hyprimate-repair-live.mwYQas/reconfigure/patched/observations.json),
changing one output from scale 1 to 2 and rotating it 180° invalidated
the committed marker (86). Both invalidation notices carried the same
old submission and cleanup serial. The matching synchronous repair
(87) acquired a newer output incarnation, executed full scene and final
damage, and committed with no magenta pixels and the exact expected
background at the old and transformed footprints. The second output
advanced its clean exclusion epoch after the layout notification but
kept the same output, workspace, and exact full-frame digest across
independently matched commits (57 and 62); it never inherited paint or
erase debt. No capture client was launched. This does not cover a native
state-only commit before the composed repair or every old swapchain buffer.

The locked stock 0.57.2
[private refusal control](/var/tmp/hyprimate-first-export-stock-pinned-short-20261127/stock/observations.json)
and the [distribution stock control with the same fixture](/var/tmp/hyprimate-first-export-notices.fftqGY/stock-control/stock/observations.json)
reported the missing fence and recorded no detached candidate, commit or
capture request. The experimental patch changes native C++ object layouts
and therefore has a distinct plugin API version and hash. Never substitute
stock layouts or a header-only overlay for the complete patched SDK.

## One ordinary package, separate ownership

A package may need an independent screen simulation after a window finishes its animation. The screen runtime should own a separate instance of the same prepared package generation, keyed by output incarnation and declared continuation. Do not move the window WASM store, borrowed source, private texture state, or fadeout identity into the screen runtime. Packages implement the simulation, materials, and within-layer ordering. The compositor owns scope, timing, clipping, damage, and retirement.

The drawable Bubble screen's film, microbubble and bead passes use their
generated geometry and the film lookup texture; they do not require a
post-wallpaper lease or sample window pixels. This is distinct from the
window membrane and curl materials, which can use the lower-scene input.
Thus the absence of a wallpaper lease does not by itself prevent the
screen wake from being drawn.

One shared output instance is necessary where several windows contribute to a single effect. Burn combines visible heat/damage fields by maximum before drawing; separately alpha-composited per-window fields do not produce the same image. Keep regular workspace, special workspace, and output-wide contributions distinguishable. Hidden Burn fields must age without displaying; pinned contributions are output-wide. Bubble deposits stay at the logical coordinates of the output that received them.

## Ingress and two publication points

A declared bounded record layout specifies finite typed values, maximum count and byte size, and ingress point. Copy the accepted payload once. The host, not the guest, stamps the output incarnation, generation, scope, producer identity, and revision. No texture names, compositor IDs, borrowed linear-memory addresses, or native pointers cross this boundary. Record notices carry physical progress, completion, interruption, and revocation as values, not as retained window references.

* **Accepted owner draw.** Bubble submits impacts, wakes, and film on the first accepted live revision. Stage them during Project. Publish only after the mapped transformer result or retained close composite is accepted and revalidated. A successful private GLES render alone is not enough. A repeated owner receipt, matte, or replay never enqueues a record. Accept records after the collecting traversal so drawing later in the same traversal cannot see a mixture of old and new screen state.
* **Approved pre-paint observation.** Burn can publish source-free stamps while its real window retains native presentation. Validate after the final post-apply checks, including retained close geometry and ownership where relevant. An explicitly permitted native-presentation result is not the same as fallback after denial. A declined or protected observation must not publish. The compositor, not the guest, can route an authorized footprint that intersects another ready output.

The implemented [v2 producer receipt](wasm-effects.md#continuation-declarations-not-production-admitted)
correlates a staged batch with its eventual broker outcome. Acceptance is
enqueue after the applicable approval, not screen presentation. Rejection,
expiry or revocation can terminate pending work; later revocation of accepted
work invalidates continuation state without rewriting its acceptance receipt.
This bookkeeping does not itself authorize output.

For worker producers, the host can reserve bounded source capacity before
offering the original observation to the worker. It retains that
observation's frame, owner, progress and event seed and supplies a
revocable source token, distinct from the batch's publication correlation
ID. Approval must match the original live frame and host-owned identity;
the selected result is claimed once and each reserved declaration can be
adopted once. Reservations expire after two seconds and are canceled when
unused or invalidated. A result arriving in a later frame cannot be
reinterpreted as that frame's observation, and the first Close fadeout is
not eligible for this reservation. Missing reservation or approval denies
publication rather than granting it from the worker's readiness. The
[worker import contract](wasm-effects.md#continuation-declarations-not-production-admitted)
describes the token and receipt. This is bounded ingress groundwork, not
authorization to display a continuation or sample a compositor source.

Use separate screen revisions. An authoritative output tick consumes its bounded records once, advances the screen simulator, stages a damage footprint, and attempts presentation. Promote only after accepted presentation. If a mutating update fails without rollback, retire rather than present partially updated state. Any permitted replay renders an authorized committed revision only, without intake, clock advance, guest invocation, or resource swap. Deny capture by default when the scene identity or permitted destination is unknown. The `DestinationLive` workspace capture route is a capture, not authoritative output rendering.

## Placement does not grant sampling

| Placement | Actual native need |
| --- | --- |
| After wallpaper, before Bottom shell | Burn ground and its ordered debris. The compositor stage is `RENDER_POST_WALLPAPER`, not the later `RENDER_PRE_WINDOWS`. |
| Under a matching owner; otherwise after windows | Bubble wake. Native queues into the outer pass at `RENDER_PRE_WINDOW`. The callback runs before body/pop-up selection and before transformer redirection on the pinned Hyprland; it is not a nested-source or body-only receipt. Any stronger owner-local placement needs an explicit body-group check on the actual output. Ignore popup-only events. |
| After windows, before Top and Overlay | Bubble landed deposits precede the fallback wakes. Preserve the placement relative to retained tails and ordinary, special, and pinned window bodies. |

Use the existing `PluginRuntime` and `WindowAnimations` stage hooks with a physical output/context/target identity, checked again at deferred display. Direct scanout can bypass pre-render hooks; when a screen revision or final erase is pending, the existing precheck route must inhibit scanout. A changed output size, scale, transform, context, or generation invalidates pending and committed references.

An admission decision needs positive target identity, not just a logical
`MonitorId`: confirm the backing output incarnation, physical extent and
transform, current GLES context and pass target at deferred execution.
The native `preWindowRender` transformer hook is a precedent for checking
the nested body group, not for granting an effect desktop pixels or
moving the existing outer wake into a package-readable window source.

For the first normal post-windows route, the proof starts at the pinned
Hyprland's `RENDER_BEGIN` for an acquired normal output buffer. Collect at
`RENDER_POST_WINDOWS` into its primary pass and revalidate the same
submission, monitor/output/workspace incarnations, GLES context, scene
framebuffer and draw binding when the queued element executes. The
intermediate scene framebuffer is `mainFB`, not the distinct swapchain
`outFB`. A workspace `DestinationLive` capture is not a normal output
even when it borrows those scene resources. A missing or culled element
does not commit a revision. `RENDER_POST` precedes output commit and does
not prove presentation. The isolated first-copy and post-export mirror
results do not qualify pending submissions under new protection or
production use.

The [private Hyprland 0.57.0 probe](/var/tmp/hyprimate-post-windows-target.0sTE4s/host-ordering-static-host/observations.json)
used the installed build at `0aa6745f705f`, not the repository's locked
0.57.2 build. It verified the normal scene path on an RTX 5070 Ti at
scale 1 with a normal output transform. Three pixels in the same
submission showed the synthetic rectangle above the ordinary client,
below an overlapping Top-layer
strip, and visible beyond the client. A deliberately wrong GL draw
binding declined the rectangle and preserved all three scene pixels.
The first requested export after the accepted one-shot draw contained
zero marker pixels. That export may have used a new full-damage render;
it does not qualify a retained continuation, a pending/same-submission
export, mirror reuse, or display presentation. The broker stays disabled.
The three-pixel synchronous check runs only in the test plugin.

The opt-in [retained-footprint witness](/var/tmp/hyprimate-retained-output.rAVNgz/evidence/retained-footprint/retained-receipt.json)
proved preservation in the **acquired swapchain output**, not just
`mainFB`, on the private NVIDIA Wayland backend with installed Hyprland
0.57.0. Before paint, submission 17 reacquired the buffer from committed
seed submission 8. All 25 pixels in the 5×5 marker patch matched outside
the 8×8 current and final damage. The probe read the acquired output
without writing to it and confirmed the subsequent buffer-matched
commit. This is not a display presentation receipt.

The `--retained-erase` comparison then simulates a late disable after
that positive observation. The [private control and repair receipts](/var/tmp/hyprimate-retained-erase.qnkUEb/evidence/observations.json)
follow the observed buffer through scene-to-output copy and its matching
commit. Without repair, all 12,200 marker pixels survived the disjoint
8×8 damage. With pass-planned full damage, no marker remained and all
16,200 pixels in the original footprint matched the pre-seed baseline
within 2/255 per RGB channel. Scene-pass and final damage both covered
the footprint on the repaired submission. This is a synthetic disable,
not a protected-content revocation or an export/mirror receipt.

The [first native mirror comparison](/var/tmp/hyprimate-first-mirror.D6E3MQ/evidence/)
also passed on installed Hyprland 0.57.0 with two private NVIDIA Wayland
outputs. An authorized ext-image-copy-capture client captured the real
client glyph, destroyed each frame, and kept its session parked. A later
ordinary client repaint cleaned the source output while the identical
native mirror backing still contained the old glyph. After the next
source damage snapshot, the probe enabled the real destination mirror.
Sequential native frame calls correlated the source copy and the first
destination draw with their buffer-matched synchronous backend commits.
The control consumed the stale glyph; the repair consumed the clean
glyph. Both consumed all 64 changed pixels of a separate in-damage
sentinel, excluding an untouched or newly blank mirror source.

This proves a first **mirror** consumption after a prior authorized
capture, not first-ever export, protected-content revocation, an actual
continuation broker, asynchronous commits, or display presentation.
The broker stays disabled. Normal first screencopy and initial mirror
setup can force full damage, so a later screenshot alone is not this proof.

```sh
cmake --build build --target post-windows-target-probe
python tests/nested/post_windows_target_evidence.py /tmp/post-windows-proof \
  --plugin build/hyprimate.so --probe build/post-windows-target-probe.so \
  --render-node /dev/dri/renderD128 --retained-footprint --retained-erase
```

The first-mirror test uses a separate opt-in capture client:

```sh
cmake -S . -B build -DBUILD_TESTING=ON -DHYPRIMATE_CAPTURE_HOLD_CLIENT=ON
cmake --build build --target post-windows-target-probe capture-hold-client
python tests/nested/first_mirror_evidence.py /tmp/first-mirror-proof \
  --plugin build/hyprimate.so --probe build/post-windows-target-probe.so \
  --client build/capture-hold-client --render-node /dev/dri/renderD128
```

Both control and repair use fresh private sessions and ordinary client
updates. The probe never writes the sampled backing or bypasses capture
permissions. It rejects missing native-copy, buffer identity, damage,
generation and first-destination receipts. The parked client fails on
denial or unsupported formats; the harness rejects placeholder pixels.

First qualify **source-free** material output. The GLES instance can render
an eligible ordinary package to a private alpha-bearing texture without a
borrowed `$source` or any compositor image. Packages declaring borrowed
inputs, wallpaper environment, blur, workspace capture, or window lifecycle
are excluded from this entry point. Replay uses committed timing and never
consumes a pending update. A failed live draw that might have mutated
simulation invalidates the instance instead of publishing it. This is a
standalone render capability, not an enabled output broker or a new scene
capture path.

The [Bubble formation package](../examples/shaders/wasm-bubble-formation/)
uses this entry point in a private GLES target. It does not replace native
Bubble Open, publish detached records, or change capture admission.
On the pinned Hyprland 0.57.2 path, `RENDER_LAST_MOMENT` precedes render-pass
execution. [Final composition](https://github.com/hyprwm/Hyprland/blob/v0.57.2/src/render/OpenGL.cpp#L828-L838)
then re-queries whether it needs a mirror copy; a draw-time export check is
not an exclusion guarantee through that copy. The earlier first-mirror
probe changes admission before the window draw, not inside this interval.
Live package handoff still requires an upstream admission barrier or a
verified pre-copy repaint of the old footprint on that submission.
A test-only pass would run inside pass iteration. Admitting a real mirror
there via `CMonitor::setMirror()` is not a safe substitute for the missing
hook: it can move workspaces, change focus and emit monitor/layout events
reentrantly. The probe leaves the earlier, supported injection point
unchanged rather than editing native mirror state directly.

Burn ground flakes require a separate, positively authorized lease of the
post-wallpaper image at that stage; original or processed wallpaper is not
proof of equivalence to all native background roots and fadeouts. Bubble
refraction needs a different lower-scene lease cropped at the owner's
z-position, with validated UV/provenance and protection. It is not an input
to the detached simulation. Neither lease follows from a screenshot of the
live monitor or a GLSL UV clamp.

The two inputs can share a bounded crop primitive, not an admission rule.
Burn needs an executed checkpoint after Background roots and fadeouts,
before Bottom-layer composition. Bubble needs a checkpoint before the
matching owner's dim, decorations, blur and body, then a borrow scoped to
its later color transform (never its matte). `RENDER_POST_WALLPAPER` and
`RENDER_PRE_WINDOW` currently construct passes, and ABI 2 `BODY` executes
too late for material sampling. Full damage alone is insufficient: pass
occlusion can still omit pixels behind an opaque owner. A positive lease
must prove that every filter tap was freshly populated in the actual
working color encoding and that the sampled layer cannot survive the
acquired submission.

The window GLES color route accepts a synchronous `Source::lower_scene` 2D
texture and `Source::lower_scene_uv` rectangle mapping window coordinates into
that texture. A zero texture makes `hypr_lower_scene_available` false;
`hypr_lower_scene` and `hypr_lower_scene_uv` are available to window lifecycle
output raster passes. The runtime rejects input/output aliasing, does not retain
the texture, and removes it from matte replay. This interface alone does not
authorize an image: stock Hyprland supplies none.

The private host must supply a physically isolated, fully populated crop at an
executed pre-owner checkpoint, together with the physical crop rectangle and
the exact owner, monitor, output, framebuffer, frame and submission identities,
and the working color description. The host must prove all filter taps are
fresh despite occlusion, reject unsupported transforms, scale and color
encodings, and recheck protection, lock and export/mirror exclusion from copy
through owner submission. A mismatch or revocation discards the lease. A fresh
close has no mapped crop; an interrupted close may retain only a separately
authorized last mapped copy, with the same revocation and output checks.
The private ABI 3 fixture exposes a pre-owner checkpoint and synchronous
revalidation for the existing synthetic BODY scene only. Its adapter copies a
bounded crop and lends it to the matching mapped color transformer; it does
not authorize normal windows or retained Close sampling. This fixture is not
evidence of Bubble refraction qualification.

## Stock Hyprland host

Stock Hyprland 0.57.2 has no exclusion fence, so the fence host cannot run
there. `CHyprStockContinuationOutput` is the production host on stock; the
patched fence host remains a parity control. The safety bar is **native
parity**: native Bubble draws its wakes as ordinary pass elements, and the
stock host draws package continuations the same way, source-free and sampling no
window pixels.

Evidence is recorded as `ContinuationEvidence::Stock` and is deliberately weaker
than the fence's:

| Class | Meaning |
| --- | --- |
| issued | a PostWindows pass element was added for this frame |
| executed | its draw ran in a live, real, non-capture, non-snapshot, non-read-only target on the intended monitor with the session unlocked |
| presented | the monitor's output present event arrived for that frame |

`composed` derives from `executed` and `queued`/`result` from `presented`. A
frame whose element did not run, or whose present did not arrive before the next
acquisition, fails closed and retires the output's scopes; nothing is rolled
back. Stock receipts are never cleanup or exclusion evidence, and a Stock
witness cannot satisfy a Fence-only path or the reverse.

Owner proof is the owner's own live, real animation draw in the same frame
(`CHyprWindowPort::continuation_owner_drew`); a sample whose owner did not draw
is discarded, never retimed. Consumer begin runs at `RENDER_POST_WINDOWS`
because samples are staged during the owner's draw, which executes after the
render stages. The host acquires one submission per output per frame whenever an
owner binding, pending sample or scope exists, and keeps the output damaged and
scheduled while any retained work exists.

Placement: the wake lies under its owner while the owner draws and over the windows
after the owner is gone, as native's `CBubbleVestige::queue_under` does. At
`RENDER_PRE_WINDOW` the host queues one pass element ahead of each owner window that
has a live binding. When that element runs, only that owner's under-owner draws paint;
any under-owner draw whose owner did not render this frame is skipped at the end of the
frame, never retimed. Detach is published once per producer for owners not rendered in a
frame, so the package moves its wake post-windows. Stock evidence is still only
issued/executed/presented, never cleanup or exclusion evidence.

Damage: the host damages the union of the clips painted this frame plus the previous
footprint (and a 96 px margin) per monitor, not the whole output, and schedules a frame
only while work is retained. The first frame of a wake damages the whole output once.
Growth beyond the margin is clipped for one frame. In the private VKMS witness the
compositor-side measurement (`[hyprimate] stock damage` lines, 1280x960) was a mean of
7.0% of the output over 125 painting frames (p50 5.9%, 2 whole-output frames), where the
previous behavior damaged the whole output on each of them; there are no damage frames
after retirement.

Lower-rate simulation was measured and dropped. Replaying the committed layer between
~30 Hz ticks matched full rate imperceptibly in the parity harness (worst max 57/255,
mean <= 0.034, p99.9 <= 8, <= 0.1% over 8/255, 45 of 123 frames replayed, Mesa
large_output p50 0.724 -> 0.353 ms), but in the stock witness a scope in a replaying
run intermittently stopped ticking after its owner closed and never delivered its
terminal notice (about 1 attempt in 3 passed). With replay off, 7 of 8 attempts passed.
The stock host therefore simulates every frame.

v1 limits: rotated outputs, capture and mirror contexts draw nothing. A stalled tick
advances the simulation by at most 0.25 s instead of catching up. A host that cannot
take a sample drops that tick's wake samples and the body keeps rendering.

Sampling and notices: each record carries its own progress, so the stock host
sends no per-sample Progress notice. The broker holds back the next packet while
a Progress or terminal notice is pending (they order against later data), but not
for OwnerDetached; sending a Progress notice every frame would have halved the
wake sampling rate. A consumer update may upload only the used whole-vertex prefix
of a mesh vertex buffer, and its draws must lie inside that prefix; uploading
the full capacity every tick cost most of the guest's per-frame time. Layers are
cleared only inside the draw's clip rectangle, because a host reads nothing
outside it.

### Native parity and draw time

`bubble-wake-parity-tests` renders the same deterministic wake scenarios through
the shipped native Bubble material (a footprint-sized layer) and through the
package screen (broker, `ContinuationConsumer`, real GL layers), then compares
premultiplied RGBA8 and times both with `glFinish`:

```
bubble-wake-parity-tests build/wasm-bubble/effect.json [--require-nvidia|--require-es30] \
    [--capture-dir DIR] [--skip-timing] [--report-only]
```

The visual gate is mean <= 0.25/255, p99.9 <= 4, at most 0.05% of pixels over
8/255 and an isolated maximum <= 32/255. The timing gate is p50 and p95 <= native + 0.10 ms (the package simulates in WASM
where native simulates in C++). The p95 gate was originally strict (p95 <= native);
it was relaxed at the user's decision because native's own p95 swings from 0.2 ms to
5 ms between runs, so a strict tail gate compares against noise. The visual gate is
unchanged. Visual parity is registered in ctest on NVIDIA and Mesa; the timing gate
is host-load sensitive and is run by hand.

Footprint layers: a draw's private layer is an image of its clip rounded up to whole
64-pixel tiles (so a wake that grows a few pixels a frame reuses its pooled image),
not an output-sized image. The guest still draws in output pixels: the runtime
points the layer's viewport at the footprint (the existing mapped-viewport path)
and the host composites the whole image at the clip origin, everything outside the
clip being transparent. A geometry's `destination` is that image rectangle in
output pixels and its `clip` the footprint inside it. The update pass, which draws
nothing, gets a 64x64 scratch. For the parity scenarios the peak draw layer fell
from the output size (1.23 MB at 640x480, 2.76 MB at scale 1.5, 14.7 MB at
2560x1440) to 0.07-0.39 MB (native's footprint layer: 0.03-0.28 MB).

Last measured (six scenarios: straight at scale 1.0 and 1.5, long trail,
edge clip, 2560x1440 output, curved with microbubbles): NVIDIA GeForce RTX 5060
Ti GLES 3.2 and Mesa llvmpipe GLES 3.0 all passed both gates. Package vs native
p50 was 0.62-2.4x on NVIDIA (at most +0.09 ms) with the package p95 below native
in every scenario, and 0.77-1.16x on llvmpipe. Worst pixel difference 23/255,
mean at most 0.0015/255, at most 0.014% of pixels over 8/255.

## Safety and evidence gates

Apply protection, session lock, output export/mirror, scope, and output retirement checks at both admission and deferred paint. Even source-free records can contain sensitive derived geometry; a shared guest store is appropriate only for mutually public records. If revoked data has already been mixed inseparably, invalidate the shared continuation instead of claiming selective erasure. Keep the current capture restrictions until explicit alternate transfers are proven safe.

Limit records and bytes at packet and output-tick granularity. Bound pending, committed, and in-flight state, including preparation/generation retention. Charge the store, geometry, staging, textures, and private targets to existing budgets and adapter-owned queues to a bounded runtime reservation. Reject admission instead of silently evicting active paint. Damage the union of old and new clipped footprints, including expiry, layer change, and denial. Schedule the final erase without another drag. Lock, disable, output replacement, reload, or unload must clear stale work without migrating it to a new generation.

1. Qualify manifest and source-free GLES behavior, render bounds, record validation, duplicate receipts, failures, and replay using both compute-capable GLES and actual GLES 3.0.
2. Qualify the broker against the fake-Port [`WindowAnimations` test harness](../tests/WindowAnimationsTests.cpp): post-apply approval, output and workspace scope, popup deduplication, owner cancellation, generation invalidation, bounded admission, and final erase.
3. Compare a deterministic Bubble drag followed by owner removal using the native wake solver/material. A stationary sibling crosses the trail and a Top-layer strip anchors the order. Verify source-free under-owner and orphan placement, fallback order, independent lifetime, and final erase using accepted revision receipts and real frames. This does not qualify refraction or Burn's sampled wallpaper.
