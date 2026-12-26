#!/usr/bin/env python3
"""Witness source-local retained Close recentering on a private compositor.

Requires the dependencies of compute_evidence.py. The optional --package must
render source.frag's (b,r,g,a) mapping throughout a long Close. Screenshots
and logs are retained; failures and unavailable compositor routes are not passes.

Repeat --r5-arm to run ownership checks in fresh private sessions. These
require a diagnostics plugin and a retained-close lifecycle package for
receipt assertions; plain GLSL does not emit lifecycle receipts. Deferred
guard probes alter one value for the authority check and restore it before
painting. These probes do not establish worker-pending native visibility.
The pending-native arm instead needs a worker lifecycle package (no
retained_close_recenter requirement) and a plugin built with the private
close-worker witness hold fence. It holds the first fresh worker Close
pose host-side, proves the compositor's own slow native fadeOut is the
visible content while held, then releases and proves the real worker
pose confirms the same fadeout. The hold/marker lines never stand alone:
held screenshot, no-confirm-while-held, and post-release confirm/erasure
are read independently from the unmodified compositor screenshot and logs.
"""
import argparse
import json
import os
import re
from pathlib import Path
import time

from PIL import Image, ImageChops, ImageStat

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_open_evidence import stable_wallpaper

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PACKAGE = ROOT / 'tests/nested/fixtures/retained-close-glsl/effect.json'
MARKS = [([245, 20, 30], .24, .27), ([20, 30, 245], .73, .27),
         ([20, 230, 50], .24, .68), ([235, 210, 20], .73, .68)]
DURATION = 6000

# --- R5 evidence arms -----------------------------------------------------
# Diagnostics actually emitted by current sources (no other close line exists;
# in particular there is NO "close-diagnostics ready", "close-confirm" or
# "close-deny/native" line -- do not wait for one):
#   confirm: "[hyprimate] window-evidence close ... fadeout=<id> revision=<n>
#     ... route=lifecycle-pose-owner" (CloseRenderGuard::physical_presented,
#     pose-owner branch only, emitted only after
#     confirm_lifecycle_close_presented succeeds for that fadeout+revision;
#     the smoke raster is recorded only for non-worker draws, so a worker
#     pose emits the same keyed line with raster fields 0). Per confirmed
#     physical present, so it may repeat per revision/frame: one fadeout
#     identity does NOT mean one frame. Plain display
#     (confirm_public_close_presented, void) and bridge routes emit none;
#     asserting a confirm for them would be a false positive.
#   probe:   "[hyprimate] close-guard-probe kind=<k> fadeout=<id> denied=<0|1>"
#     WindowAnimationPass diagnostics probe. Requires HYPRIMATE_DIAGNOSTICS,
#     HYPRIMATE_WINDOW_SYNCHRONOUS_EVIDENCE, close_guard.public_close_only,
#     native and a snapshot texture (transform also needs guard.monitor);
#     otherwise the draw is silently dropped and no line is emitted. The
#     probe consumes the draw and, when denied=1, calls physical_failure.
#   copies:  "shader close source copies=<n> copy_bytes=<n>" (WindowRenderer).
#   pending: "[hyprimate] close-worker-witness pending-native fadeout=<id>"
#     (AnimationCloseRenderer, private close-worker witness fence only;
#     emitted only after an authorized physical pending native texture
#     submission, never for capture/replay). May repeat per submission;
#     one fadeout identity is the assertion, not one line. It never stands
#     alone: the arm also requires the held screenshot, no confirm for
#     that fadeout while held, and a post-release pose-owner confirm.
# Log routing (verified on the private sessions): the fprintf confirm/probe
# lines land on the instance stderr log (hyprland.log), while LOG lines
# such as the copy count land in private-hyprland.log. Parsing only the
# private log therefore reports zero confirms on a passing lifecycle
# Close; parse_arm_logs reads each kind from the file that carries it.
DIAG_ENV = {'HYPRIMATE_WINDOW_SYNCHRONOUS_EVIDENCE': '1',
            'HYPRIMATE_WINDOW_PRIVATE_DIAGNOSTICS': 'lifecycle'}
CONFIRM_RE = re.compile(r'\[hyprimate\] window-evidence close .*?fadeout=(\d+) revision=(\d+)')
ROUTE_RE = re.compile(r'\broute=(\S+)')
PROBE_RE = re.compile(r'\[hyprimate\] close-guard-probe kind=(\S+).*?fadeout=(\d+).*?denied=(\d+)(?: unchanged=(\d+))?(?: restored=(\d+))?(?: replacement=(\d+))?')
COPY_RE = r'shader close source copies=(\d+) copy_bytes=(\d+)'
CONFIRM_ROUTE = 'lifecycle-pose-owner'
PENDING_NATIVE_RE = re.compile(r'\[hyprimate\] close-worker-witness pending-native fadeout=(\d+)')
# Hyprland animation speed: nominal duration is ~1000/speed ms, so 0.5
# keeps the native fadeOut (and windowsOut popin, held at 100% geometry)
# visible for ~2s -- comfortably over the ~1s the held screenshot needs.
PENDING_NATIVE_FADE_SPEED = 0.5
HOLD_ENV = 'HYPRIMATE_CLOSE_WORKER_WITNESS_HOLD'
HOLD_FIELDS = ('source_token', 'serial', 'correlation')
R5_ARMS = ('positive-once', 'forbidden-capture', 'pending-native',
           'stale-probe-transform', 'stale-probe-texture',
           'stale-probe-fakeframe', 'stale-probe-transformed-source',
           'stale-probe-no-swapchain', 'stale-probe-capture',
           'stale-probe-producer-framebuffer')


def parse_handshake(text):
    confirms, probes, pending_native = [], [], []
    for m in CONFIRM_RE.finditer(text):
        line_end = text.find('\n', m.start())
        route = ROUTE_RE.search(text[m.start():(line_end if line_end >= 0 else len(text))])
        confirms.append({'fadeout': int(m.group(1)), 'revision': int(m.group(2)),
                         'route': route.group(1) if route else None, 'pos': m.start()})
    for m in PROBE_RE.finditer(text):
        probes.append({'kind': m.group(1), 'fadeout': int(m.group(2)),
                       'denied': int(m.group(3)),
                       'unchanged': int(m.group(4)) if m.group(4) else None,
                       'restored': int(m.group(5)) if m.group(5) else None,
                       'replacement': int(m.group(6)) if m.group(6) else None,
                       'pos': m.start()})
    for m in PENDING_NATIVE_RE.finditer(text):
        pending_native.append({'fadeout': int(m.group(1)), 'pos': m.start()})
    return dict(confirms=confirms, probes=probes, pending_native=pending_native,
                copies=[int(n) for n, _ in re.findall(COPY_RE, text)])


def parse_arm_logs(arm_out):
    """Confirm/probe lines are fprintf(stderr) -> hyprland.log; copy counts
    are LOG -> private-hyprland.log. Read each from the file carrying it
    (either may be absent on an aborted session; fall back per kind)."""
    arm_out = Path(arm_out)
    stderr_text = ''
    for name in ('hyprland.log', 'private-hyprland.log'):
        path = arm_out / name
        if path.is_file():
            stderr_text = path.read_text(errors='replace')
            break
    private_text = ''
    path = arm_out / 'private-hyprland.log'
    if path.is_file():
        private_text = path.read_text(errors='replace')
    hs = parse_handshake(stderr_text)
    if not hs['confirms'] and not hs['probes'] and not hs['pending_native'] and stderr_text != private_text:
        fallback = parse_handshake(private_text)
        hs['confirms'] = fallback['confirms']
        hs['probes'] = fallback['probes']
        hs['pending_native'] = fallback['pending_native']
    hs['copies'] = [int(n) for n, _ in re.findall(COPY_RE, private_text or stderr_text)]
    return hs


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def mean(image, box):
    return ImageStat.Stat(image.crop(box)).mean


def patch(x, y, w, h, u, v):
    left, top = x + round(w * u), y + round(h * v)
    return (left + 2, top + 2, left + 10, top + 7)


def verify(session, package, case, fault_first=False, transform=0):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=false},open={enabled=false,effect=""},'
              'close={enabled=true,effect=' + json.dumps(str(package)) +
              ',effect_duration=' + str(DURATION) + '},move={effect=""},resize={effect=""}}')
    selected = json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:window:close:effect'))
    require(selected.get('str') == str(package), ('package selection failed', selected))
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    scale = 1.25 if case in ('fractional', 'fractional-edge') else 1
    if scale != 1 or transform:
        session.hc('eval', 'hl.monitor({output=' + json.dumps(session.output) +
                   f',mode="1280x960@60",position="0x0",scale={scale},transform={transform}' + '})')
        evidence.until(lambda: (m := session.monitor()) and abs(m['scale'] - scale) < .001
                       and m['transform'] == transform, session.hypr)
        time.sleep(.35)
    monitor = session.monitor()
    require(abs(monitor['scale'] - scale) < .001 and monitor['transform'] == transform,
            ('expected requested scale and transform', monitor, scale, transform))
    background = stable_wallpaper(session)
    if fault_first:
        faulty = 'retained-recenter-fault'
        client = session.open(faulty, evidence_marks=MARKS)
        session.move(client, 32, 96)
        evidence.until(lambda: (item := session.lookup(faulty)) and
                       tuple(item['at']) == (32, 96), session.hypr)
        time.sleep(.3)
        session.hc('hyprimate:profile', 'start')
        session.close(faulty)
        time.sleep(.4)
        fault_frame = session.snap('after-guest-fault')
        fault_report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / 'fault-profile.json', fault_report)
        require(not any(row['operation'] == 'close' and row['drawn_frames']
                        for row in fault_report['styles'] if row['domain'] == 'window'),
                'faulted Close submitted an animation frame')
        require(ImageChops.difference(fault_frame, background).getbbox() is None,
                'faulted Close left pixels on screen')
    logical_width = (monitor['height'] if transform % 2 else monitor['width']) / scale
    logical_height = (monitor['width'] if transform % 2 else monitor['height']) / scale
    x, y = ((round(logical_width - 440 - 8), round(logical_height - 300 - 8))
            if case in ('edge', 'fractional-edge') else (72, 96))
    client = session.open('retained-recenter', evidence_marks=MARKS)
    session.move(client, x, y)
    evidence.until(lambda: (item := session.lookup('retained-recenter')) and
                   tuple(item['at']) == (x, y), session.hypr)
    time.sleep(.7)
    before = session.snap('before-close')
    w, h = client['size']
    require((w, h) == (440, 300), ('unexpected specimen size', client))
    ow, oh = before.size
    require((ow, oh) == (round(logical_width * scale), round(logical_height * scale)),
            ('capture does not match transformed output extent', before.size, monitor))
    tx, ty = (logical_width - w) / 2, (logical_height - h) / 2
    require(abs(tx - x) > 100 and abs(ty - y) > 50,
            ('specimen not sufficiently off-center', (x, y, tx, ty)))
    # Screenshots are device pixels; client and placement coordinates are logical.
    x, y, w, h, tx, ty = (round(value * scale) for value in (x, y, w, h, tx, ty))
    source_marks = [mean(before, patch(x, y, w, h, u, v)) for _, u, v in MARKS]
    for observed, (rgb, _, _) in zip(source_marks, MARKS):
        require(max(abs(a - b) for a, b in zip(observed, rgb)) < 30,
                ('source fiducial missing', observed, rgb))
    session.hc('hyprimate:profile', 'start')
    session.close('retained-recenter')
    time.sleep(.4)
    close = session.snap('centered-close')
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'profile.json', report)
    marks = []
    for source, (_, u, v) in zip(source_marks, MARKS):
        actual = mean(close, patch(tx, ty, w, h, u, v))
        expected = [source[2], source[0], source[1]]
        error = max(abs(a - b) for a, b in zip(actual, expected))
        marks.append(dict(expected=expected, actual=actual, max_error=error))
        require(error < 45, ('centered source fiducial missing or incorrectly sampled', marks))
    # Compare all inner source pixels, not just the four marks. This also catches
    # backdrop contamination in transparent/missing portions of the retained crop.
    margin = 12
    source = before.crop((x + margin, y + margin, x + w - margin, y + h - margin))
    r, g, b = source.split()
    expected = Image.merge('RGB', (b, r, g))
    actual = close.crop((tx + margin, ty + margin, tx + w - margin, ty + h - margin))
    inner_error = sum(ImageStat.Stat(ImageChops.difference(expected, actual)).mean) / 3
    require(inner_error < 25, ('centered source content differs', inner_error))
    # The rest of the output must remain the independently captured wallpaper.
    delta = ImageChops.difference(close, background)
    channels = delta.split()
    maximum = ImageChops.lighter(ImageChops.lighter(channels[0], channels[1]), channels[2])
    maximum.paste(0, (tx - 3, ty - 3, tx + w + 3, ty + h + 3))
    outside = sum(maximum.histogram()[1:])
    require(outside == 0, ('pixels changed outside centered presentation', outside))
    time.sleep(DURATION / 1000 + .5)
    erased = session.snap('after-close')
    erase_error = sum(ImageStat.Stat(ImageChops.difference(erased, background)).mean) / 3
    require(ImageChops.difference(erased, background).getbbox() is None,
            ('retired close pixels did not erase exactly', erase_error))
    return dict(monitor=monitor, case=case, source_box_device=[x, y, x+w, y+h],
                centered_box_device=[tx, ty, tx+w, ty+h], source_marks=source_marks,
                centered_marks=marks, inner_mean_error=inner_error,
                outside_changed_pixels=outside, erase_mean_error=erase_error,
                scope='Private compositor display; screenshots do not prove capture authorization.')


def setup_close(session, package):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=false},open={enabled=false,effect=""},'
              'close={enabled=true,effect=' + json.dumps(str(package)) +
              ',effect_duration=' + str(DURATION) + '},move={effect=""},resize={effect=""}}')
    selected = json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:window:close:effect'))
    require(selected.get('str') == str(package), ('package selection failed', selected))
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=true,speed=40,bezier="default"})')
    monitor = session.monitor()
    require((monitor['width'], monitor['height'], monitor['scale'], monitor['transform'])
            == (1280, 960, 1, 0), ('unexpected monitor', monitor))
    return stable_wallpaper(session)


def open_marked(session, name, x, y=96):
    client = session.open(name, evidence_marks=MARKS)
    session.move(client, x, y)
    evidence.until(lambda: (it := session.lookup(name)) and tuple(it['at']) == (x, y),
                   session.hypr)
    time.sleep(.5)
    require(tuple(client['size']) == (440, 300), ('unexpected specimen size', client))
    return client


def marks_matching(image, x, y, background=None, permuted=False, tol=45):
    hits = 0
    for rgb, u, v in MARKS:
        actual = mean(image, patch(x, y, 440, 300, u, v))
        expected = [rgb[2], rgb[0], rgb[1]] if permuted else list(rgb)
        if max(abs(a - b) for a, b in zip(actual, expected)) < tol:
            hits += 1
        elif background is not None:  # fading native: nearer source than wallpaper
            bg = mean(background, patch(x, y, 440, 300, u, v))
            if (sum(abs(a - b) for a, b in zip(actual, expected)) <
                    sum(abs(a - b) for a, b in zip(actual, bg))):
                hits += 1
    return hits


def close_profile(session):
    return json.loads(session.hc('hyprimate:profile', 'stop'))


def window_close_draws(report):
    return [r for r in report['styles'] if r.get('domain') == 'window'
            and r.get('operation') == 'close' and r.get('drawn_frames')]


def wait_erased(session, background, name):
    time.sleep(DURATION / 1000 + .5)
    image = session.snap(name)
    require(ImageChops.difference(image, background).getbbox() is None,
            ('retired close pixels did not erase exactly', name))
    return image


def setup_pending_native(session, package):
    """Like setup_close, but the compositor's own fade is slow and linear:
    a fresh local curve (0,0)-(1,1) drives fadeOut and windowsOut at
    speed 0.5 (~2s nominal), windowsOut held at popin 100% so the native
    box keeps the original 440x300 geometry while it fades."""
    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=false},open={enabled=false,effect=""},'
              'close={enabled=true,effect=' + json.dumps(str(package)) +
              ',effect_duration=' + str(DURATION) + '},move={effect=""},resize={effect=""}}')
    selected = json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:window:close:effect'))
    require(selected.get('str') == str(package), ('package selection failed', selected))
    speed = str(PENDING_NATIVE_FADE_SPEED)
    session.hc('eval', 'hl.curve("r5PendingLinear",{type="bezier",points={{0,0},{1,1}}}); '
               'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fadeIn",enabled=false}); '
               'hl.animation({leaf="fadeOut",enabled=true,speed=' + speed +
               ',bezier="r5PendingLinear"}); '
               'hl.animation({leaf="windowsOut",enabled=true,speed=' + speed +
               ',bezier="r5PendingLinear",style="popin 100%"})')
    monitor = session.monitor()
    require((monitor['width'], monitor['height'], monitor['scale'], monitor['transform'])
            == (1280, 960, 1, 0), ('unexpected monitor', monitor))
    return stable_wallpaper(session)


def pending_mark_counts(image, background):
    """Classify fiducials after allowing for a compositor fade over the wallpaper."""
    counts = dict(original=0, swapped_rb=0)
    for rgb, u, v in MARKS:
        actual = mean(image, patch(72, 96, 440, 300, u, v))
        bg = mean(background, patch(72, 96, 440, 300, u, v))
        sample = [a - b for a, b in zip(actual, bg)]

        def fade_match(expected):
            mark = [v - b for v, b in zip(expected, bg)]
            alpha = min(1, max(0, sum(a * b for a, b in zip(sample, mark)) /
                                   sum(v * v for v in mark)))
            if alpha < .2:
                return float('inf')
            return sum((a - alpha * b) ** 2 for a, b in zip(sample, mark))

        original = fade_match(rgb)
        swapped = fade_match((rgb[2], rgb[1], rgb[0]))
        if min(original, swapped) < 12 ** 2 and original != swapped:
            name = 'original' if original < swapped else 'swapped_rb'
            counts[name] += 1
    return counts


def read_hold_file(held_path):
    """Parse the worker hold sentinel; None while absent/incomplete.
    The publisher renames atomically, so a complete file that does not
    carry exactly the contracted fields is a hard failure, not a wait."""
    if not held_path.is_file():
        return None
    text = held_path.read_text(errors='replace')
    if not text.endswith('\n'):
        return None
    raw = dict(part.split('=', 1) for part in text.split() if '=' in part)
    require(all(k in raw for k in HOLD_FIELDS), ('hold sentinel missing fields', raw))
    fields = {}
    for key in HOLD_FIELDS:
        try:
            fields[key] = int(raw[key])
        except ValueError:
            raise RuntimeError(('hold sentinel field not an integer', raw))
        require(fields[key] >= 0, ('hold sentinel field negative', raw))
    return fields


def wait_held_and_marker(session, held_path, timeout=5):
    deadline = time.monotonic() + timeout
    fields, fadeouts = None, []
    log = session.out / 'hyprland.log'
    while time.monotonic() < deadline:
        fields = read_hold_file(held_path) or fields
        if log.is_file():
            fadeouts = sorted({int(n) for n in
                               PENDING_NATIVE_RE.findall(log.read_text(errors='replace'))})
        if fields and fadeouts:
            return fields, fadeouts
        time.sleep(.005)
    require(fields, ('worker hold sentinel never appeared', str(held_path)))
    require(fadeouts, ('pending-native marker never appeared in hyprland.log',))
    return fields, fadeouts


def arm_pending_native(session, package):
    """Genuine fresh worker Close held host-side: the first worker pose is
    held before publication (HYPRIMATE_CLOSE_WORKER_WITNESS_HOLD=<prefix>;
    worker publishes <prefix>.held, resumes on <prefix>.release). While
    held, only the compositor's slow linear native fadeOut may be visible
    at the original box -- asserted from the unmodified grim screenshot
    (unpermuted fiducials, zero red/blue-swapped) with no owner confirm
    for the marker fadeout yet. The release file is created in finally.
    After release, the real worker pose must confirm the same fadeout
    (pose-owner route, checked again in check_r5_arm) and its swapped
    fiducials must appear at the original box before erasure."""
    prefix_value = session.child_env.get(HOLD_ENV)
    require(prefix_value, ('missing close-worker hold env', HOLD_ENV))
    prefix = Path(prefix_value)
    require(prefix.is_absolute(), ('hold prefix not absolute', prefix_value))
    require(prefix.resolve() == (session.out / 'close-worker').resolve(),
            ('hold prefix does not match this arm output', prefix_value, str(session.out)))
    held_path = Path(str(prefix) + '.held')
    release_path = Path(str(prefix) + '.release')
    background = setup_pending_native(session, package)
    # Meaningful negative precondition: no sentinel or release file may
    # pre-exist before the Close (no bogus trap for the watcher to trip on).
    require(not held_path.exists() and not release_path.exists(),
            ('hold sentinel/release pre-exists before Close', str(held_path)))
    open_marked(session, 'r5-pending-native', 72)
    before = session.snap('pending-native-before')
    before_counts = pending_mark_counts(before, background)
    require(before_counts['original'] == len(MARKS),
            ('source fiducials missing before Close', before_counts))
    fields = held_counts = held_confirms = None
    fadeout = held_after_close_s = None
    session.hc('hyprimate:profile', 'start')
    try:
        close_started = time.monotonic()
        session.close('r5-pending-native')
        fields, marker_fadeouts = wait_held_and_marker(session, held_path)
        require(len(marker_fadeouts) == 1 and marker_fadeouts[0] > 0,
                ('pending-native marker fadeouts', marker_fadeouts))
        fadeout = marker_fadeouts[0]
        # Fresh-Close negative precondition from the sentinel itself: a
        # genuine first Close carries no continuation source ownership, so
        # token and correlation are legitimately 0 while serial advances.
        require(fields['serial'] > 0 and fields['source_token'] == 0
                and fields['correlation'] == 0,
                ('hold sentinel is not the fresh 0-token/0-correlation packet', fields))
        require(not release_path.exists(), 'release sentinel appeared before witness release')
        hs_held = parse_arm_logs(session.out)
        held_confirms = [c for c in hs_held['confirms'] if c['fadeout'] == fadeout]
        require(not held_confirms, ('owner confirmed while worker held', held_confirms))
        held_frame = session.snap('pending-native-held')
        held_after_close_s = time.monotonic() - close_started
        require(not release_path.exists(), 'release sentinel appeared during held screenshot')
        require(read_hold_file(held_path) == fields, 'hold sentinel changed while held')
        held_counts = pending_mark_counts(held_frame, background)
        require(held_counts['original'] == len(MARKS),
                ('held frame is not the unpermuted native fiducials', held_counts))
        require(held_counts['swapped_rb'] == 0,
                ('held frame already shows worker swapped fiducials', held_counts))
    finally:
        release_path.touch(exist_ok=True)
    # Post-release: same-fadeout confirm paired with the worker's own
    # red/blue-swapped fiducials at the original box (fixture geometry).
    deadline = time.monotonic() + DURATION / 1000 + 5
    confirm_seen, swapped_best = False, 0
    while time.monotonic() < deadline and not (confirm_seen and swapped_best >= 3):
        hs = parse_arm_logs(session.out)
        confirm_seen = confirm_seen or any(c['fadeout'] == fadeout for c in hs['confirms'])
        if confirm_seen and swapped_best < 3:
            frame = session.snap('pending-native-worker')
            swapped_best = max(swapped_best,
                                pending_mark_counts(frame, background)['swapped_rb'])
        if not (confirm_seen and swapped_best >= 3):
            time.sleep(.1)
    require(confirm_seen, ('no same-fadeout owner confirm after release', fadeout))
    require(swapped_best >= 3,
            ('worker swapped fiducials missing after release', swapped_best))
    report = close_profile(session)
    evidence.save(session.out / 'pending-native-profile.json', report)
    require(window_close_draws(report), 'released worker submitted no Close frame')
    wait_erased(session, background, 'pending-native-erased')
    trace = (session.out / 'hyprland.log').read_text(errors='replace')
    release = trace.find(f"[hyprimate] worker-witness released source_token=0 "
                         f"serial={fields['serial']} correlation=0")
    first_confirm = min(c['pos'] for c in parse_handshake(trace)['confirms']
                        if c['fadeout'] == fadeout)
    require(0 <= release < first_confirm,
            ('same-fadeout confirmation did not follow the actual worker release', fadeout, fields))
    return dict(arm='pending-native', fadeout=fadeout, hold_fields=fields,
                hold_prefix=str(prefix), before_counts=before_counts,
                held_counts=held_counts, held_confirms_while_held=held_confirms,
                held_after_close_s=held_after_close_s,
                post_release_swapped_marks=swapped_best,
                post_release_confirm_seen=confirm_seen,
                draws=window_close_draws(report),
                native_fade_speed=PENDING_NATIVE_FADE_SPEED,
                scope='Slow linear native fadeOut screenshot while the fresh worker '
                      'Close pose is held; post-release same-fadeout pose-owner '
                      'confirm and swapped fiducials at the original box; then erasure.')

def arm_positive_once(session, package):
    """Legacy baseline pixels, plus check_r5_arm: exactly one fadeout
    identity and one source copy among the confirm lines (lifecycle
    packages). Many revisions/frames for that one fadeout are expected
    and are not collapsed into a one-frame claim."""
    result = verify(session, package, 'baseline')
    result['arm'] = 'positive-once'
    return result


def arm_forbidden_capture(session, package):
    """no_screen_share owner: package must not capture/replay -- no source
    copy (main()-level log check), no owner draws, transformed fiducials
    absent at the centered box, no confirm (main()-level). Native pixels
    at the original box are the user's own display and are not asserted."""
    setup_close(session, package)
    background = stable_wallpaper(session)
    client = open_marked(session, 'r5-protected', 72)
    address = 'address:' + client['address']
    require(session.hc('getprop', address, 'no_screen_share') == 'false', 'owner already protected')
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value="1",window='
               + json.dumps(address) + '})).ok)')
    evidence.until(lambda: session.hc('getprop', address, 'no_screen_share') == 'true', session.hypr)
    session.hc('hyprimate:profile', 'start')
    session.close('r5-protected')
    time.sleep(.4)
    frame = session.snap('forbidden-close')
    report = close_profile(session)
    evidence.save(session.out / 'forbidden-profile.json', report)
    tx, ty = (1280 - 440) // 2, (960 - 300) // 2
    leaked = marks_matching(frame, tx, ty, background, permuted=True)
    require(leaked == 0, ('protected source replayed at centered box', leaked))
    require(not window_close_draws(report), 'protected owner submitted a Close frame')
    wait_erased(session, background, 'forbidden-erased')
    return dict(arm='forbidden-capture', centered_replayed_marks=leaked,
                owner_draws=window_close_draws(report),
                no_screen_share='true')


def arm_stale_probe(session, package, kind):
    """Deferred-draw stale guard probe (diagnostics only): inside the
    deferred owner draw, WindowAnimationPass temporarily alters the live
    monitor transform (kind=transform) or the queued snapshot texture id
    (kind=texture), calls the real CloseRenderGuard::valid(ctx, true),
    restores, and logs close-guard-probe kind=<k> fadeout=<id> denied=<0|1>.
    Preconditions: HYPRIMATE_DIAGNOSTICS + HYPRIMATE_SMOKE_SYNCHRONOUS_
    EVIDENCE + public_close_only + native + snapshot texture (transform
    also needs guard.monitor); otherwise no line is emitted. denied=1
    calls physical_failure (interrupting the owner); denied=0 means the
    guard accepted tampered state and fails the arm. No altered pixels
    are drawn. The producer-framebuffer kind first swaps the actual IFadeout
    producer framebuffer (native->framebuffer(MONITOR), reached via a legally
    formed protected member pointer applied to the base object) for a
    different real allocated buffer, then falls through to the normal draw,
    whose own valid() must deny. The fixture presents palette-permuted marks
    around the output center, distinct from the native original box, so this
    arm additionally requires zero recentered package marks in every captured
    frame and (in check_r5_arm) no lifecycle confirm for the probed fadeout.
    Harness-side: native-visible-or-erased polling + erasure;
    probe-token and confirm-ordering checks are in check_r5_arm."""
    background = setup_close(session, package)
    open_marked(session, 'r5-probe-' + kind, 72)
    session.hc('hyprimate:profile', 'start')
    session.close('r5-probe-' + kind)
    native_seen = 0
    recentered_seen = 0
    # setup_close pins 1280x960 scale 1 transform 0; the package presents the
    # 440x300 specimen centered, i.e. at ((1280-440)/2, (960-300)/2).
    centered = ((1280 - 440) // 2, (960 - 300) // 2)
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        frame = session.snap('probe-' + kind)
        native_seen = max(native_seen, marks_matching(frame, 72, 96, background, tol=70))
        if kind == 'producer-framebuffer':
            recentered_seen = max(recentered_seen, marks_matching(
                frame, centered[0], centered[1], background, permuted=True, tol=45))
        if ImageChops.difference(frame, background).getbbox() is None:
            break
        time.sleep(.1)
    if kind == 'producer-framebuffer':
        require(recentered_seen == 0,
                ('recentered package marks presented after producer swap', recentered_seen))
    report = close_profile(session)
    evidence.save(session.out / f'probe-{kind}-profile.json', report)
    wait_erased(session, background, f'probe-{kind}-erased')
    return dict(arm='stale-probe-' + kind, probe_kind=kind,
                native_marks_seen=native_seen,
                recentered_package_marks_seen=recentered_seen,
                draws=window_close_draws(report),
                scope=('Producer framebuffer replaced with a real allocated buffer before the '
                      'deferred draw\'s own valid() denied it; zero recentered package marks, '
                      'no lifecycle receipt for the fadeout (check_r5_arm), pixels '
                      'native-or-erased. Ordinary control: positive-once arm.'
                      if kind == 'producer-framebuffer' else
                      'Diagnostic probe only; altered values never drawn. '
                      'Pixels: native-or-erased, never old owner frame asserted.'))


def arm_stale_probe_transform(session, package):
    return arm_stale_probe(session, package, 'transform')


def arm_stale_probe_texture(session, package):
    return arm_stale_probe(session, package, 'texture')

def arm_stale_probe_context(session, package, kind):
    return arm_stale_probe(session, package, kind)


def check_r5_arm(arm, lifecycle, hs):
    """Assert the bona fide source diagnostics for one arm.

    Hard failures raise. Aspects no current source line can decide are
    returned as unverified reasons (run_r5_arms raises after saving
    observations), never inferred from unrelated tokens.
    """
    unverified = []
    fadeouts = sorted({c['fadeout'] for c in hs['confirms']})
    extra = {}
    if arm == 'positive-once':
        require(hs['copies'] == [1], ('positive-once source copies', hs['copies']))
        # One fadeout with many confirmed revisions is many frames, not one.
        if lifecycle:
            require(fadeouts, (f'{arm}: no lifecycle confirm line', hs['confirms']))
            require(len(fadeouts) == 1, (f'{arm}: confirmations span fadeouts', fadeouts))
            routes = {c.get('route') for c in hs['confirms']}
            require(routes <= {CONFIRM_ROUTE, None},
                    (f'{arm}: confirmations on unexpected route', routes))
            if None in routes:
                unverified.append(f'{arm}: confirm line predates the route tag; '
                                  'exact-route aspect unverified (rebuild diagnostics plugin)')
            revisions = [c['revision'] for c in hs['confirms']]
            require(revisions == sorted(set(revisions)) and all(revisions),
                    (f'{arm}: confirm revisions not strictly increasing', revisions))
            extra['confirm_count'] = len(hs['confirms'])
            extra['confirm_revisions'] = revisions
        else:
            unverified.append(f'{arm}: plain display package emits no lifecycle confirm '
                              'line (confirm_public_close_presented is void and '
                              'window-evidence close is lifecycle-pose-owner only); '
                              'pixels only, confirm aspect unverified')
    elif arm == 'forbidden-capture':
        require(not hs['copies'], ('protected owner captured', hs['copies']))
        require(not hs['confirms'], ('protected owner confirmed', hs['confirms']))
        if not lifecycle:
            unverified.append('forbidden-capture: plain package emits no confirm line; '
                              'capture-no-receipt unverified (copy/pixel checks only)')
    elif arm == 'pending-native':
        require(lifecycle, f'{arm}: requires a lifecycle worker package '
                           '(pose-owner confirm is the post-release receipt)')
        markers = hs.get('pending_native') or []
        require(markers, (f'{arm}: no pending-native marker line', hs.get('pending_native')))
        marker_fadeouts = sorted({m['fadeout'] for m in markers})
        require(len(marker_fadeouts) == 1 and marker_fadeouts[0] > 0,
                (f'{arm}: pending-native marker fadeouts', marker_fadeouts))
        target = marker_fadeouts[0]
        require(fadeouts == [target],
                (f'{arm}: confirmations do not match marker fadeout', fadeouts, target))
        routes = {c.get('route') for c in hs['confirms']}
        require(routes <= {CONFIRM_ROUTE, None},
                (f'{arm}: confirmations on unexpected route', routes))
        if None in routes:
            unverified.append(f'{arm}: confirm line predates the route tag; '
                              'exact-route aspect unverified (rebuild diagnostics plugin)')
        revisions = [c['revision'] for c in hs['confirms']]
        require(revisions == sorted(set(revisions)) and all(revisions),
                (f'{arm}: confirm revisions not strictly increasing', revisions))
        require(min(c['pos'] for c in hs['confirms']) >
                min(m['pos'] for m in markers),
                (f'{arm}: owner confirmed before the pending-native marker',))
        extra['pending_fadeout'] = target
        extra['pending_marker_count'] = len(markers)
        extra['confirm_count'] = len(hs['confirms'])
        extra['confirm_revisions'] = revisions
    elif arm.startswith('stale-probe-'):
        kind = arm[len('stale-probe-'):]
        denied = [pr for pr in hs['probes'] if pr['kind'] == kind and pr['denied'] == 1]
        require(denied, (f'{arm}: no denied probe line for kind={kind} (probe '
                         'preconditions unmet or diagnostics hook unavailable)', hs['probes']))
        tampered_accepted = [pr for pr in hs['probes']
                             if pr['kind'] == kind and pr['denied'] == 0]
        require(not tampered_accepted,
                (f'{arm}: guard accepted tampered state (denied=0)', tampered_accepted))
        if kind == 'producer-framebuffer':
            require(all(pr.get('replacement') == 1 and pr.get('restored') == 1 for pr in denied),
                    (f'{arm}: producer buffer not installed/restored on denied probes', denied))
        if kind in ('fakeframe', 'transformed-source', 'no-swapchain', 'capture'):
            require(all(pr.get('unchanged') == 1 and pr.get('restored') == 1 for pr in denied),
                    (f'{arm}: tampered callback mutated owner or flag not restored', denied))
            if not lifecycle:
                unverified.append(f'{arm}: plain package emits no lifecycle confirm '
                                  'line; committed-revision aspect unverified '
                                  '(denied/unchanged/restored probe fields only)')
        require(len({pr['fadeout'] for pr in denied}) == 1,
                ('probe denied across fadeouts', denied))
        target = denied[0]['fadeout']
        first_probe = min(pr['pos'] for pr in denied)
        late = [c for c in hs['confirms']
                if c['fadeout'] == target and c['pos'] > first_probe]
        require(not late, ('owner confirmed after stale probe denial', late))
        extra['probe_fadeout'] = target
    return extra, unverified


def run_r5_arms(args, out, plugin, node, package, manifest):
    handlers = {'positive-once': arm_positive_once,
                'forbidden-capture': arm_forbidden_capture,
                'pending-native': arm_pending_native,
                'stale-probe-transform': arm_stale_probe_transform,
                'stale-probe-texture': arm_stale_probe_texture,
                'stale-probe-fakeframe': lambda s, p: arm_stale_probe_context(s, p, 'fakeframe'),
                'stale-probe-transformed-source': lambda s, p: arm_stale_probe_context(s, p, 'transformed-source'),
                'stale-probe-no-swapchain': lambda s, p: arm_stale_probe_context(s, p, 'no-swapchain'),
                'stale-probe-producer-framebuffer': lambda s, p: arm_stale_probe(s, p, 'producer-framebuffer'),
                'stale-probe-capture': lambda s, p: arm_stale_probe_context(s, p, 'capture')}
    lifecycle = 'window_lifecycle' in manifest
    worker = bool((manifest.get('window_lifecycle') or {}).get('worker'))
    confirm_scope = ('worker lifecycle pose-owner route' if worker else
                     'non-worker lifecycle pose-owner route' if lifecycle else
                     'plain display route (no lifecycle confirm line)')
    runtime_root = args.runtime_root.resolve(strict=True)
    results, unverified = {}, []
    for arm in dict.fromkeys(args.r5_arm):
        arm_out = out / arm
        require(not arm_out.exists(), ('fresh output directory required', str(arm_out)))
        env = dict(DIAG_ENV)
        if arm == 'pending-native':
            env[HOLD_ENV] = str((arm_out / 'close-worker').resolve())
        if arm.startswith('stale-probe-'):
            env['HYPRIMATE_CLOSE_GUARD_PROBE'] = arm[len('stale-probe-'):]
        res = evidence.session_run(arm_out, plugin, node, 'native',
                                   lambda session: handlers[arm](session, package),
                                   es30=args.mesa_es30, runtime_root=runtime_root,
                                   child_env=env)
        hs = parse_arm_logs(arm_out)
        extra, arm_unverified = check_r5_arm(arm, lifecycle, hs)
        entry = dict(result=res, confirm_fadeouts=sorted({c['fadeout'] for c in hs['confirms']}),
                     confirms=hs['confirms'], copies=hs['copies'], probes=hs['probes'],
                     pending_native=hs.get('pending_native', []),
                     confirm_route_scope=confirm_scope, **extra)
        results[arm] = entry
        unverified.extend(arm_unverified)
    evidence.save(out / 'observations.json',
                  dict(arms=results, unverified=unverified, package=str(package),
                       package_sha256=evidence.construction.digest(package),
                       plugin_sha256=evidence.construction.digest(plugin),
                       diagnostics_env=DIAG_ENV, lifecycle_package=lifecycle,
                       lifecycle_worker_package=worker, confirm_route_scope=confirm_scope,
                       scope='Private stock nested sessions; aspects no current source '
                             'line decides are unverified, not passes.'))
    print('R5 evidence written to', out)
    if unverified:
        raise RuntimeError(('R5 arms unverified (not passes)', unverified))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--package', type=Path, default=DEFAULT_PACKAGE)
    parser.add_argument('--render-node', type=Path)
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'))
    parser.add_argument('--fault-first', action='store_true', help='expect a trap at x=32 (lifecycle fixture)')
    parser.add_argument('--case', choices=('baseline', 'fractional', 'edge', 'fractional-edge'),
                        default='baseline')
    parser.add_argument('--transform', type=int, choices=range(8), default=0,
                        help='Wayland output transform (0 normal, 1/2/3 rotations, 4-7 mirrored)')
    parser.add_argument('--mesa-es30', action='store_true', help='use the private Mesa llvmpipe path')
    parser.add_argument('--r5-arm', action='append', choices=R5_ARMS, default=[],
                        help='run R5 ownership evidence arm(s), one fresh session each; '
                             'requires a diagnostics plugin build (see module docstring)')
    args = parser.parse_args()
    package = args.package.resolve(strict=True)
    manifest = json.loads(package.read_text())
    capability = manifest.get('event_capabilities', {}).get('close', {})
    require('close' in manifest.get('events', []),
            ('package must declare Close', str(package)))
    # pending-native is the sole arm that need not require recenter: it
    # witnesses a genuine fresh worker Close instead, so it requires the
    # worker lifecycle declaration. Every other arm (and any mixed run)
    # keeps the recenter requirement unchanged.
    if set(args.r5_arm) == {'pending-native'}:
        require(bool((manifest.get('window_lifecycle') or {}).get('worker')),
                ('pending-native package must declare a worker lifecycle', str(package)))
    else:
        require('retained_close_recenter' in capability.get('required', []),
                ('package must require Close recenter', str(package)))
    software = args.mesa_es30 or os.environ.get('HYPRIMATE_EVIDENCE_BACKEND') == 'drm-vkms'
    node = args.render_node if software else evidence.resolve_render_node(args.render_node)
    out = args.output.resolve()
    plugin = args.plugin.resolve(strict=True)
    if args.r5_arm:
        run_r5_arms(args, out, plugin, node, package, manifest)
        return
    result = evidence.session_run(out, plugin, node, 'native',
                                  lambda session: verify(session, package, args.case, args.fault_first, args.transform),
                                  es30=args.mesa_es30, runtime_root=args.runtime_root.resolve(strict=True))
    result['package'] = str(package)
    result['package_sha256'] = evidence.construction.digest(package)
    result['plugin_sha256'] = evidence.construction.digest(args.plugin)
    log = (out / 'private-hyprland.log').read_text(errors='replace')
    copies = re.findall(r'shader close source copies=(\d+) copy_bytes=(\d+)', log)
    require(len(copies) == 1 + args.fault_first and all(n == '1' for n, _ in copies),
            ('expected one isolated source copy per event', copies))
    if args.fault_first:
        require('shader close instance fault:' in log and 'wasm trap' in log,
                'no guest trap diagnostic for the deliberately faulty Close')
    result['crop_copy_bytes'] = [int(size) for _, size in copies]
    evidence.save(out / 'observations.json', result)
    print('Retained Close recenter witness written to', out)


if __name__ == '__main__':
    main()
