#!/usr/bin/env python3
"""Live witness: independent checkpointed-v3 worker Open/Move/Resize -> Close.

Stages from tests/nested/fixtures/worker-handoff-witness/build.sh:
  WASI_SDK_PATH=/home/justin/tools/wasm-deps/wasi-sdk-22.0 \
    tests/nested/fixtures/worker-handoff-witness/build.sh /var/tmp/handoff-pkg

Run (private nested compositor; the current desktop is untouched):
  python3 tests/nested/worker_handoff_witness.py OUTPUT \
    --plugin build/hyprimate.so \
    --package-dir /var/tmp/handoff-pkg --render-node /dev/dri/renderD130


The production plugin suffices for these pixel assertions. The guest
renders serialized progress as brightness (0.25 + 0.70 * progress) over the
R/B-permuted source, so the witness estimates a brightness scale alpha from
the asymmetric fiducials. Per case it asserts:
  * an accepted package predecessor frame is drawn at the predecessor box
    (floating cases: initial ORIGIN set by a pre-map window rule, verified
    via client lookup; open-close: the ACTUAL tiled capture rectangle
    from lookup, floating Open being excluded by runtime - the inherited
    construction float=true rule is overridden for that title only), with
    alpha >= 0.50 so a fresh/restarted Close (alpha
    near the 0.25 base) is distinguishable from the restored state;
  * after Close dispatch, at least two sampled frames stay consistent with
    the restored predecessor alpha (+/-0.08) and no sampled frame drops
    below it (-0.12) before progression -- a restarted Close would drop.
    NOTE: samples are screenshots, not presentation receipts. The first
    *sampled* consistent frame is reported as such; it can lag the actual
    first Close frame, and an unchanged predecessor frame may still be on
    screen for the earliest samples. That residual ambiguity is recorded,
    not papered over: continuity is claimed as "no sampled departure from
    the restored state before progression", not "actual first frame == X";
  * the first sampled consistent frame's inner pixels match the predecessor
    frame (mean error < 25, asserted);
  * progression is visible: a later sampled Close frame reaches
    alpha >= predecessor alpha + 0.10 (profile drawn_frames is sanity only);
  * no "no authorized window lifecycle pose" / "invalid retired window
    bridge presentation" rejection appears in the compositor log;
  * retired pixels erase exactly against the stable wallpaper.
Setup mirrors retained_close_recenter_witness: blur disabled, native
windowsMove and fade animations disabled for deterministic pixel continuity
(the package drives all motion); that scope restriction is recorded.

Not claimed: exact stock presentation receipts (never fabricated here) and
capture-replay non-advancement -- this live harness cannot trigger an
explicit read-only replay, so that aspect is recorded as unverified, not
inferred. Replay proof belongs to a runtime GPU-layer test.
"""
import argparse
import json
import statistics
import time
import re
from pathlib import Path

from PIL import ImageChops, ImageStat

import compute_evidence as evidence
from cube_package_evidence import configure
from retained_close_recenter_witness import (MARKS, close_profile, mean,
                                             patch, require,
                                             window_close_draws)
from swarm_open_evidence import stable_wallpaper

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PACKAGE_DIR = (ROOT / 'tests/nested/fixtures/worker-handoff-witness'
                        / 'staged')
DURATION_MS = 3000
W, H = 440, 300
ORIGIN = (72, 96)  # pre-map window rule below; verified, never assumed
ALPHA_MIN_PREDECESSOR = 0.50   # progress >= ~0.36; fresh Close starts ~0.25
CONSISTENT_TOL = 0.08
DROP_TOL = 0.12
PROGRESSION_DELTA = 0.10
INNER_ERROR_MAX = 25
CASES = ('open-close', 'move-close', 'resize-close')
FAIL_STRINGS = ('no authorized window lifecycle pose',
                'invalid retired window bridge presentation')
# Actual staged Close owner-raster receipt (runtime DEBUG): a real Close
# worker pose rasterized by its owner - excludes bridge paints and replay.
# Labelled 'owner raster' only; NOT an exact compositor presentation
# receipt, and none is claimed.
CLOSE_RECEIPT_RE = re.compile(
    r'shader worker close pose serial=(\d+) tick=\d+ capture=\d+x\d+')


def estimate_alpha(image, box):
    """Least-squares brightness scale of the R/B-permuted fiducials.

    Returns (alpha, hits): alpha is the median per-mark scale
    dot(actual, expected)/dot(expected, expected); hits counts marks whose
    residual after scaling is within tolerance. (None, hits) if <3 marks fit.
    """
    x, y, w, h = box
    alphas = []
    hits = 0
    for rgb, u, v in MARKS:
        actual = mean(image, patch(x, y, w, h, u, v))
        expected = [rgb[2], rgb[1], rgb[0]]
        denom = sum(float(e) * e for e in expected)
        alpha = sum(a * e for a, e in zip(actual, expected)) / denom
        residual = max(abs(a - alpha * e) for a, e in zip(actual, expected))
        if residual < 30:
            hits += 1
            alphas.append(alpha)
    if hits < 3:
        return None, hits
    return statistics.median(alphas), hits


def inner_mean_error(a, b, box):
    x, y, w, h = box
    margin = 12
    left = a.crop((x + margin, y + margin, x + w - margin, y + h - margin))
    right = b.crop((x + margin, y + margin, x + w - margin, y + h - margin))
    return sum(ImageStat.Stat(ImageChops.difference(left, right)).mean) / 3


def poll_predecessor(session, case, boxes, timeout=8.0):
    """Last accepted package predecessor: target box, alpha >= threshold.

    Diagnostics on failure (no assertion change): the first sampled frame
    and the best-scoring frame (most fiducial hits, then alpha) are saved
    under distinct names (<case>-pred-first.png / -pred-best.png) instead
    of only the overwritten last frame, and the failure detail reports
    best hits/alpha/box plus the sample count - so a rerun discriminates
    zero package draws from wrong position/UV/rendering.
    """
    deadline = time.monotonic() + timeout
    last = None
    best = None  # (hits, alpha, box)
    samples = 0
    while time.monotonic() < deadline:
        frame = session.snap(case + '-pred')
        samples += 1
        if samples == 1:
            frame.save(session.out / (case + '-pred-first.png'))
        for box in boxes:
            alpha, hits = estimate_alpha(frame, box)
            if best is None or hits > best[0] or (
                    hits == best[0] and (alpha or 0) > (best[1] or 0)):
                best = (hits, alpha, box)
                frame.save(session.out / (case + '-pred-best.png'))
            if alpha is not None and alpha >= ALPHA_MIN_PREDECESSOR:
                if box == boxes[-1]:
                    return frame, box, alpha, hits
                last = (frame, box, alpha)
        time.sleep(.05)
    require(last is not None and last[2] >= ALPHA_MIN_PREDECESSOR,
            (case + ': no accepted predecessor at threshold alpha', boxes,
             'last_alpha=' + str(last[2] if last else None),
             'best_hits_alpha_box=' + str(best),
             'samples=' + str(samples),
             'saved=pred-first/pred-best; profile dumped by caller'))
    return (*last, 0)


def run_case(session, background, manifests, case):
    configure_case(session, manifests, case)
    # Scope the owner-raster receipt scan to this case's log tail.
    log_offset = session.instance_log.stat().st_size
    # Profile BEFORE the Open so a predecessor failure can dump Open draw
    # counts (zero draws vs drawn-but-wrong) instead of guessing.
    session.hc('hyprimate:profile', 'start')
    name = 'handoff-' + case
    client = session.open(name, evidence_marks=MARKS)
    placed = session.lookup(name)
    if case == 'open-close':
        # Tiled Open: eligibility asserted explicitly, and the predecessor
        # box is the ACTUAL tiled capture rectangle from lookup - the
        # floating 440x300-at-ORIGIN assumption does not apply tiled.
        require(placed is not None and not placed.get('floating', True),
                (case + ': Open specimen must be tiled; floating Open is '
                 'excluded by runtime', placed))
        time.sleep(.3)
        placed = session.lookup(name)
        boxes = [(placed['at'][0], placed['at'][1],
                  placed['size'][0], placed['size'][1])]
    else:
        require(placed is not None and placed.get('floating') and
                tuple(placed['at']) == ORIGIN,
                (case + ': pre-map origin rule did not place floating '
                 'client', placed))
        evidence.until(lambda: (it := session.lookup(name)) and
                       tuple(it['size']) == (W, H), session.hypr)
        boxes = [(ORIGIN[0], ORIGIN[1], W, H)]
        if case == 'move-close':
            session.move(client, 300, 200)
            evidence.until(lambda: (it := session.lookup(name)) and
                           tuple(it['at']) == (300, 200), session.hypr)
            boxes.append((300, 200, W, H))
        elif case == 'resize-close':
            # Verified API: compute_evidence.Session (.open fixed 440x300
            # at compute_evidence.py:545) inherits
            # construction_evidence.Session.resize_item(item, w, h) (:340).
            session.resize_item(client, 560, 380)
            # Actual geometry, not assumed: dispatcher resize is
            # center-anchored (+120x80 shifts origin -60,-40), so assert
            # only the requested SIZE, then poll at the ACTUAL lookup
            # at/size. No post-resize move to fake the assumed origin.
            evidence.until(lambda: (it := session.lookup(name)) and
                           tuple(it['size']) == (560, 380), session.hypr)
            actual = session.lookup(name)
            boxes.append((actual['at'][0], actual['at'][1],
                          actual['size'][0], actual['size'][1]))
    try:
        predecessor, pred_box, alpha_pre, _ = poll_predecessor(session, case, boxes)
    except RuntimeError:
        evidence.save(session.out / (case + '-pred-profile.json'),
                      close_profile(session))
        evidence.save(session.out / (case + '-pred-lookup.json'),
                      session.lookup(name))
        raise

    session.hc('hyprimate:profile', 'start')
    close_started = time.monotonic()
    session.close(name)  # waits only for client unmap; Close draws continue

    # Sample post-dispatch frames. Early samples may still show the
    # predecessor (screenshot lag), so claim only sampled consistency:
    # >=2 samples at the restored alpha, no drop, then visible progression.
    consistent = []   # (alpha, frame)
    progression = None
    dropped = False
    deadline = close_started + DURATION_MS / 1000 + 2.0
    while time.monotonic() < deadline and progression is None:
        frame = session.snap(case + '-close')
        alpha, _ = estimate_alpha(frame, pred_box)
        if alpha is None:
            time.sleep(.05)
            continue
        if alpha >= alpha_pre + PROGRESSION_DELTA:
            progression = alpha
            break
        if alpha < alpha_pre - DROP_TOL:
            dropped = True
            break
        if abs(alpha - alpha_pre) <= CONSISTENT_TOL:
            consistent.append((alpha, frame))
        time.sleep(.05)
    require(not dropped,
            (case + ': sampled Close dropped below restored predecessor '
                    'alpha (restarted/fresh Close?)', alpha_pre))
    require(len(consistent) >= 2,
            (case + ': fewer than two sampled frames consistent with the '
                    'restored predecessor', [a for a, _ in consistent]))
    require(progression is not None,
            (case + ': no visible Close progression in sampled frames',
             alpha_pre))
    first_alpha, first_sampled = consistent[0]
    continuity_error = inner_mean_error(predecessor, first_sampled, pred_box)
    require(continuity_error < INNER_ERROR_MAX,
            (case + ': first sampled Close frame departs from predecessor '
                    'pixels', continuity_error))

    report = close_profile(session)
    evidence.save(session.out / f'{case}-profile.json', report)
    draws = window_close_draws(report)
    require(draws, (case + ': Close submitted zero frames', draws))
    drawn_frames = sum(int(row.get('drawn_frames') or 0) for row in draws)

    remaining = close_started + DURATION_MS / 1000 + .5 - time.monotonic()
    if remaining > 0:
        time.sleep(remaining)
    erased = session.snap(case + '-erased')
    require(ImageChops.difference(erased, background).getbbox() is None,
            (case + ': retired pixels did not erase exactly',))

    # Read the LIVE instance log, not out/private-hyprland.log: that copy
    # is made only during session cleanup, so scanning it here misses
    # faults logged during the run (pkg6 false-pass risk: profile counted
    # bridge Close draws while the actual Close faulted). Aggregate draw
    # counts alone are therefore not trusted; this log check is the
    # discriminator and runs before the case is recorded clean.
    log_text = session.instance_log.read_text(errors='replace')
    hits = [text for text in FAIL_STRINGS if text in log_text]
    require(not hits, (case + ': admission rejection in log', hits))
    tail = session.instance_log.read_bytes()[log_offset:].decode(
        errors='replace')
    close_serials = sorted({int(m.group(1)) for m in
                            CLOSE_RECEIPT_RE.finditer(tail)})
    require(len(close_serials) >= 2,
            (case + ': fewer than two actual Close serial revisions '
             '(owner raster receipts)', close_serials))

    return dict(case=case, predecessor_box=list(pred_box),
                predecessor_alpha=alpha_pre,
                sampled_consistent_alphas=[a for a, _ in consistent],
                sampled_first_close_alpha=first_alpha,
                sampled_progression_alpha=progression,
                continuity_mean_error=continuity_error,
                close_draw_rows=draws, close_drawn_frames=drawn_frames,
                exact_erasure=True, admission_rejections=[],
                actual_close_serials=close_serials,
                claim_scope='Screenshot samples + owner-raster receipts '
                            '(>=2 actual Close serials), not presentation '
                            'receipts: first sampled consistent frame may '
                            'lag the actual first Close frame.')


def configure_case(session, manifests, case):
    # Host validation admits one v3 store per package: {open,close} with
    # continuation, or a single motion/close event (PackageValidation.cpp:
    # 729-758). Each case selects that store's manifests; unused events off.
    chosen = {
        'open-close': dict(open='open-close', close='open-close'),
        'move-close': dict(close='close', move='move'),
        'resize-close': dict(close='close', resize='resize'),
    }[case]
    def lifecycle_event(key):
        # open/close carry an enabled key; disabled = enabled=false,effect=""
        # (retained-close setup pattern).
        path = manifests[chosen[key]] if key in chosen else ''
        enabled = 'true' if path else 'false'
        return ('{enabled=' + enabled + ',effect=' + json.dumps(str(path)) +
                ',effect_duration=' + str(DURATION_MS) + '}')

    def motion_event(key):
        # move/resize have NO enabled key in the plugin schema (valid
        # witnesses: concurrent_window_evidence, claw_package_evidence);
        # unused motion is effect="" only. Emitting enabled=false here is
        # what made hl.config reject the whole table (hyprctl exit 7).
        if key not in chosen:
            return '{effect=""}'
        return ('{effect=' + json.dumps(str(manifests[chosen[key]])) +
                ',effect_duration=' + str(DURATION_MS) + '}')

    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=true},open=' + lifecycle_event('open') +
              ',close=' + lifecycle_event('close') + ',move=' + motion_event('move') +
              ',resize=' + motion_event('resize') + '}')
    selected = json.loads(session.hc('getoption', '-j',
                                     'plugin:hyprimate:window:close:effect'))
    require(selected.get('str') == str(manifests[chosen['close']]),
            ('package selection failed', case, selected))


def setup(session):
    # Recenter-witness controls: no blur, no native windowsMove/fade -- the
    # package drives all motion, and pixels stay deterministic.
    session.hc('eval', 'hl.config({decoration={blur={enabled=false}}}); '
                       'hl.animation({leaf="windowsMove",enabled=false}); '
                       'hl.animation({leaf="fadeIn",enabled=false}); '
                       'hl.animation({leaf="fadeOut",enabled=false})')
    # Initial placement BEFORE map (moving after map would test Move, not
    # Open). Pattern from swarm_open_evidence.fixture_geometry.
    titles = '|'.join('handoff-' + case for case in CASES)
    session.hc('eval', 'hl.window_rule({name="worker-handoff-origin",match={title=' +
               json.dumps('^PaperEvidence-(' + titles + ')$') +
               f'}},move="{ORIGIN[0]} {ORIGIN[1]}"}})')
    # The inherited construction boot rule floats EVERY PaperEvidence
    # title (construction_evidence.py:226), and the runtime intentionally
    # excludes floating windows from Open (WindowAnimationsMapped.cpp) -
    # that produced styles=[] in the profile, not a guest failure. The
    # open-close specimen therefore gets a later targeted float=false
    # rule (cloth_transition_evidence tiled_open pattern); Move/Resize
    # specimens stay floating at ORIGIN, where motion events fire.
    session.hc('eval', 'hl.window_rule({name="worker-handoff-tiled-open",'
               'match={title="^PaperEvidence-handoff-open-close$"},float=false})')
    monitor = session.monitor()
    require((monitor['width'], monitor['height'], monitor['scale'],
             monitor['transform']) == (1280, 960, 1, 0),
            ('unexpected monitor', monitor))
    return stable_wallpaper(session)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--package-dir', type=Path, default=DEFAULT_PACKAGE_DIR)
    parser.add_argument('--render-node', type=Path)
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'))
    parser.add_argument('--case', action='append', choices=CASES, default=[],
                        help='case(s) to run; default: all')
    parser.add_argument('--mesa-es30', action='store_true',
                        help='use the private Mesa llvmpipe path')
    args = parser.parse_args()
    package_dir = args.package_dir.resolve(strict=True)
    require(package_dir.is_dir(), ('package dir missing', str(package_dir)))
    manifests = {}
    expected = {
        'effect.open-close.json': ({'open', 'close'}, True),
        'effect.move.json': ({'move'}, False),
        'effect.resize.json': ({'resize'}, False),
        'effect.close.json': ({'close'}, False),
    }
    for filename, (events, continuation) in expected.items():
        path = package_dir / filename
        require(path.is_file(), ('missing staged manifest', str(path)))
        manifest = json.loads(path.read_text())
        lifecycle = manifest.get('window_lifecycle') or {}
        worker = lifecycle.get('worker') or {}
        require(worker.get('version') == 3 and
                bool(worker.get('continue_open_to_close')) == continuation and
                set(manifest.get('events', [])) == events,
                ('manifest does not match its v3 store shape', filename))
        require(int(lifecycle.get('handoff_bytes') or 0) >= 48,
                ('manifest must declare handoff_bytes >= 48', filename))
        manifests[filename.removeprefix('effect.').removesuffix('.json')] = path
    require((package_dir / 'simulation.wasm').is_file(),
            ('staged simulation.wasm missing', str(package_dir)))
    out = args.output.resolve()
    plugin = args.plugin.resolve(strict=True)
    cases = list(dict.fromkeys(args.case)) or list(CASES)

    def run(session):
        background = setup(session)
        # Persist each completed case immediately: a later case failure
        # must not erase earlier passing evidence. (session_run appends
        # device/evidence_backend keys to the returned dict; cases stay
        # nested under 'cases' regardless.)
        result = {}
        for case in cases:
            result[case] = run_case(session, background, manifests, case)
            evidence.save(out / (case + '-result.json'), result[case])
        return result

    result = evidence.session_run(out, plugin, args.render_node, 'native', run,
                                  es30=args.mesa_es30,
                                  runtime_root=args.runtime_root.resolve(strict=True))
    # Postcleanup full-log scan: the live instance log copy now exists in
    # out/; faults logged after the last in-run scan (e.g. during Close
    # retirement/teardown) must still fail the witness.
    final_log_path = out / 'private-hyprland.log'
    final_log = (final_log_path.read_text(errors='replace')
                 if final_log_path.is_file() else '')
    final_hits = [text for text in FAIL_STRINGS if text in final_log]
    require(not final_hits,
            ('postcleanup instance fault in final log', final_hits))
    evidence.save(out / 'observations.json', dict(
        cases=result,
        package_dir=str(package_dir),
        manifest_sha256={key: evidence.construction.digest(path)
                         for key, path in sorted(manifests.items())},
        wasm_sha256=evidence.construction.digest(package_dir / 'simulation.wasm'),
        plugin_sha256=evidence.construction.digest(plugin),
        scope=f'Private {result["evidence_backend"]} compositor (scale 1, normal '
              'transform); blur, native windowsMove and fade disabled for '
              'deterministic pixel continuity. Screenshot samples, owner-raster '
              'receipts and profile: no exact stock presentation receipt is '
              'claimed, and sampled-first is not asserted to be the actual '
              'first Close frame.',
        unverified=[
            'replay-no-advance: live harness cannot trigger an explicit '
            'read-only replay; runtime GPU-layer test required',
            'exact stock presentation receipt: stock best-effort receipt is '
            'distinct and is not asserted here',
            'actual-first-close-frame identity: screenshot sampling can lag '
            'presentation; only sampled consistency before progression is '
            'claimed']))
    print('Worker handoff witness written to', out)


if __name__ == '__main__':
    main()
