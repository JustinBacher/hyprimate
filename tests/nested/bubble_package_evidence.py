#!/usr/bin/env python3
"""Capture private Bubble lifecycle evidence on the installed-default route.

The stock-default arm (--stock-default) selects Bubble by style="bubble"
alone: no explicit effect path and no legacy Bubble backend key is
configured, so the bundled package selected by the built-in defaults must
draw Open, translated Move and Close, and the built-in Bubble renderer must
draw nothing. The explicit-manifest arm is retained only as a comparison
control on a pre-cutover binary. Captures are not phase locked and do not
establish visual parity, refraction provenance, protected-pixel isolation,
or resource retirement.
"""
import argparse
import json
from pathlib import Path
import re
import socket
from subprocess import CalledProcessError
import time

from PIL import ImageChops

import compute_evidence as evidence
from construction_motion_evidence import HeldPointer, peer
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

IDENT = 'bubble-package-lifecycle'
DURATION = 1400
ROOT = Path(__file__).resolve().parents[2]
BUNDLED_MANIFEST = ROOT / 'examples/shaders/wasm-bubble/effect.json'
MIRROR_DESTINATION = 'bubble-wake-mirror'


class BubbleReadback:
    def hc(self, *args):
        command = args[1:] if args[0] == '-j' else args
        readback = command[0] in ('clients', 'monitors', 'getoption', 'getprop') or (
            command in (('hyprimate:profile', 'report'), ('plugin', 'list')))
        deadline = time.monotonic() + 2
        while True:
            try:
                return super().hc(*args)
            except CalledProcessError as error:
                # A missed non-mutating reply can be polled again; never
                # replay a dispatch, configuration change, or profile reset.
                if not readback or error.returncode != 6 or time.monotonic() >= deadline:
                    raise
                time.sleep(.05)


class BubbleSession(BubbleReadback, evidence.Session):
    def unload_plugin(self):
        if not self.plugin_loaded:
            return
        def listed():
            return 'hyprimate' in self.hc('-j', 'plugin', 'list').lower()

        require(listed(), 'isolated plugin missing before unload')
        self.hc('plugin', 'unload', str(self.plugin))
        evidence.until(lambda: not listed(), self.hypr)
        self.plugin_loaded = False
        evidence.save(self.out / 'plugin-retirement.json', {'plugin_listed_after_unload': False})


def configure(session, settings):
    session.hc('eval', 'hl.config({plugin={hyprimate={' + settings + '}}})')
    # Verify the applied Bubble options directly. The global configerrors IPC
    # can return no reply in a private nested session even after eval succeeds.
    window = re.search(r'\bwindow=\{enabled=(true|false)(?:,style="([^"]+)")?', settings)
    if window:
        prefix = 'plugin:hyprimate:window:'
        actual = json.loads(session.hc('-j', 'getoption', prefix + 'enabled'))
        require(actual.get('bool', actual.get('int')) == (window[1] == 'true'), actual)
        if window[2]:
            actual = json.loads(session.hc('-j', 'getoption', prefix + 'style'))
            require(actual.get('str') == window[2], actual)
    session.hc('dismissnotify', '-1')


def effect_fragment(manifest, stock_default, duration=DURATION):
    """Selection fragment for one event: omitted for the installed default."""
    if stock_default:
        return f'effect_duration={duration}'
    effect = json.dumps(str(manifest)) if manifest else '""'
    return f'effect={effect},effect_duration={duration}'

def duration_options(stock_default, duration=DURATION):
    # Post-cutover Bubble Open/Close duration comes from the per-case
    # options.bubble.duration key, which overrides effect_duration.
    return f',options={{bubble={{duration={duration}}}}}' if stock_default else ''


def require_unset_effects(session):
    for event in ('open', 'close', 'move'):
        value = json.loads(session.hc('-j', 'getoption',
                                      f'plugin:hyprimate:window:{event}:effect'))
        require(value.get('str', '') == '', ('stock-default effect path is set', event, value))


def configure_lifecycle(session, manifest, stock_default, *, opening=True, closing=True,
                        movement=True, duration=DURATION):
    fragment = effect_fragment(manifest, stock_default, duration)
    configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
              f'open={{enabled={str(opening).lower()},{fragment}{duration_options(stock_default, duration)}}},'
              f'close={{enabled={str(closing).lower()},{fragment}{duration_options(stock_default, duration)}}},'
              f'movement={{enabled={str(movement).lower()}}},move={{{fragment}}}}}')
    session.hc('eval', 'hl.config({decoration={blur={enabled=false}}})')
    if stock_default:
        require_unset_effects(session)


def configure_move_only(session, manifest, stock_default, duration=6000):
    fragment = effect_fragment(manifest, stock_default, duration)
    configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
              'open={enabled=false},close={enabled=false},movement={enabled=true},'
              f'move={{{fragment}}}}}')
    if stock_default:
        require_unset_effects(session)


def continuation_counts(session, start):
    import re
    try:
        with (session.out / 'hyprland.log').open('rb') as stream:
            stream.seek(start)
            text = stream.read().decode(errors='replace')
    except OSError:
        text = ''
    return {
        'post_windows': len(re.findall(r'continuation draw placement=post_windows', text)),
        'under_owner': len(re.findall(r'continuation draw placement=under_owner', text)),
        'damage': len(re.findall(r'\[hyprimate\] stock damage monitor=', text)),
    }


def overlapping_lifecycle(session, manifest, background, stock_default=False):
    """Record a resize during motion and the post-close scene on both routes."""
    configure(session, 'workspace={enabled=false},window={enabled=false}')
    lower_id = IDENT + '-lower'
    lower = session.open(lower_id, image=True)
    session.move(lower, 160, 140)
    time.sleep(.7)
    underlay = session.snap('overlap-lower-only')
    require(ImageChops.difference(underlay, background).getbbox(), 'overlapping lower client absent')
    observations = {}
    modes = ('stock-default',) if stock_default else ('native', 'package')
    for mode in modes:
        fragment = effect_fragment(None if stock_default or mode == 'native' else manifest,
                                     stock_default)
        configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
                  f'open={{enabled=true,{fragment}{duration_options(stock_default)}}},'
                  f'close={{enabled=true,{fragment}{duration_options(stock_default)}}},'
                  f'movement={{enabled=true}},move={{{fragment}}}}}')
        before = session.snap(f'{mode}-overlap-before')
        client = session.open(IDENT, image=True)
        session.move(client, 210, 180)
        # Let the compositor finish its ordinary floating-window opening;
        # otherwise it can consume all the programmed translation as pop-in.
        time.sleep(.7)
        session.hc('hyprimate:profile', 'start')
        session.snap(f'{mode}-overlap-open')
        selector = json.dumps('address:' + client['address'])
        for step in range(1, 9):
            session.move(client, 210 + 12 * step, 180 + 3 * step)
            if step == 4:
                session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.resize({'
                           f'x=520,y=356,relative=false,window={selector}' + '})).ok)')
                evidence.until(lambda: (current := session.lookup(IDENT)) and
                               current['address'] == client['address'] and
                               tuple(current['size']) == (520, 356), session.hypr)
            time.sleep(.025)
        session.snap(f'{mode}-overlap-resized-moving')
        session.close(IDENT)
        session.snap(f'{mode}-overlap-close')
        time.sleep(2)
        after = session.snap(f'{mode}-overlap-post-close-2s')
        time.sleep(3)
        later = session.snap(f'{mode}-overlap-post-close-5s')
        report = profile(session, 'stop')
        evidence.save(session.out / f'{mode}-overlap-profile.json', report)
        route, other = ('bubble', 'shader') if mode == 'native' else ('shader', 'bubble')
        draws = {operation: count_frames(report, operation, route) for operation in ('shared', 'close')}
        substitutions = {operation: count_frames(report, operation, other) for operation in ('shared', 'close')}
        # The native route is a legacy-binary control. Its Close may be refused by the host's
        # one-second stale-bind gate on the software-GL guest, so only package routes
        # (explicit or stock-default) must draw Close.
        require(draws['shared'] > 1 and (mode == 'native' or draws['close'] > 1) and
                not any(substitutions.values()), (mode, 'overlap lifecycle route mismatch', draws, substitutions))
        observations[mode] = {
            'drawn_frames': draws,
            'resize_acknowledged': [520, 356],
            'before_matches_lower_only': not bool(ImageChops.difference(before, underlay).getbbox()),
            'post_close_2s_matches_before': not bool(ImageChops.difference(after, before).getbbox()),
            'post_close_5s_matches_before': not bool(ImageChops.difference(later, before).getbbox()),
            'post_close_frames_match': not bool(ImageChops.difference(after, later).getbbox()),
        }
    session.close(lower_id)
    return observations



def stock_wake(session, manifest, stock_default=False):
    """Witness the wake: categorical zero on stock, positive only on explicit.

    The explicit-package (legacy/fenced) arm retains the positive proof:
    the wake persists, survives its owner and retires. On the
    installed-default stock route the continuation must be categorically
    denied: zero acceptance receipts and zero draw/damage counts for the
    whole segment, under-owner and after the owner closes, with ordinary
    presentation throughout. An inner screencopy is taken live.
    """
    import re
    configure_move_only(session, manifest, stock_default)
    ident = IDENT + '-wake'
    plain = session.snap('stock-wake-background')
    # Plugin diagnostics go to the compositor's stderr, not the Hyprland debug log.
    stderr_log = session.out / 'hyprland.log'
    start = stderr_log.stat().st_size

    last = ['']

    def log():
        try:
            with stderr_log.open('rb') as stream:
                stream.seek(start)
                last[0] = stream.read().decode(errors='replace')
        except OSError:
            pass
        return last[0]

    def count(pattern):
        return len(re.findall(pattern, log()))

    owner = session.open(ident, image=True)
    time.sleep(.7)
    x, y = owner['at']
    for step in range(1, 9):
        session.move(owner, x + 14 * step, y + 4 * step)
        time.sleep(.025)
    post = r'[hyprimate] continuation draw placement=post_windows'
    under = r'[hyprimate] continuation draw placement=under_owner'
    damage = r'[hyprimate] stock damage monitor=d+ area=(d+) output=(d+)'
    # Bounded wait: on a denied stock route no acceptance receipt ever arrives.
    time.sleep(1.2)
    under_before_close = count(under)
    before_close = count(post)
    drawn = under_before_close + before_close
    inner_live = session.snap('stock-wake-inner-live')
    inner_live_differs = bool(ImageChops.difference(inner_live, plain).getbbox())
    damage_before_close = count(damage)
    session.close(ident)
    evidence.until(lambda: not session.lookup(ident), session.scene)
    with session.instance_log.open(errors='replace') as stream:
        require('using native fallback' not in stream.read(), 'stock wake caused a native fallback')
    if stock_default:
        time.sleep(1.0)
        require(count(r'\[hyprimate\] continuation accepted owner=') == 0,
                'stock wake accepted a continuation')
        require(count(under) == 0 and count(post) == 0,
                'stock wake drew continuation frames')
        require(count(damage) == 0, 'stock wake requested damage frames')
        require(count(r'\[hyprimate\] continuation terminal ') == 0,
                'stock wake reached a terminal state without acceptance')
        evidence.until(lambda: not ImageChops.difference(
            session.snap('stock-wake-denied-erased'), plain).getbbox(), session.hypr)
        return dict(kind='stock-wake', outcome='denied-categorical-zero',
                    selector='installed-default',
                    accepted=0, under_owner_draws=0, post_windows_draws=0,
                    damage_frames=0, terminal=0,
                    denied_receipts=count(r'\[hyprimate\] stock continuation denied'),
                    inner_screencopy_live=True, inner_live_differs_from_background=inner_live_differs,
                    exact_background_erase=True,
                    scope='categorical stock denial; ordinary-render evidence, not exclusion proof')
    require(drawn > 0, 'explicit wake drew nothing')
    require(under_before_close >= 4, 'no under-owner draws while the owner was live')
    # Once the owner is gone the host detaches it and the wake lies over the windows.
    evidence.until(lambda: count(post) >= before_close + 6, session.hypr)
    after_close = count(post)
    evidence.until(lambda: count(r'[hyprimate] continuation terminal ') >= 1, session.hypr)
    settled = count(post)
    frames_settled = count(damage)
    time.sleep(1.0)
    require(count(post) == settled, 'wake kept drawing after it retired')
    require(count(damage) <= frames_settled + 1, 'wake kept requesting frames after it retired')
    text = log()
    areas = [(int(a), int(o)) for a, o in re.findall(damage, text)]
    require(areas, 'no wake damage was recorded')
    partial = [a / o for a, o in areas if a < o]
    require(partial, 'every wake frame damaged the whole output')
    require(len(partial) >= len(areas) - 2, 'wake damaged the whole output more than once')
    require(sum(partial) / len(partial) < .5, 'wake damage is not footprint-limited')
    damage_stats = dict(frames=len(areas), whole_output_frames=len(areas) - len(partial),
                        mean_partial_fraction=round(sum(partial) / len(partial), 4),
                        max_partial_fraction=round(max(partial), 4))
    evidence.until(lambda: not ImageChops.difference(
        session.snap('stock-wake-positive-erased'), plain).getbbox(), session.hypr)
    return dict(kind='stock-wake', outcome='positive',
                selector='installed-default' if stock_default else 'explicit-package',
                accepted=count(r'[hyprimate] continuation accepted owner='),
                under_owner_draws_before_close=under_before_close, damage=damage_stats,
                post_windows_draws_before_close=before_close, post_windows_draws_after_close=after_close,
                post_windows_draws_total=settled,
                terminal=count(r'[hyprimate] continuation terminal '),
                inner_screencopy_live=True, inner_live_differs_from_background=inner_live_differs,
                exact_background_erase=True,
                scope='ordinary-render evidence (issued/executed/presented), not exclusion proof')


def protected_wake_denied(session, manifest, stock_default=False):
    """A protected (no_screen_share) owner must never seed a wake, on either route."""
    configure_move_only(session, manifest, stock_default)
    ident = IDENT + '-protected-wake'
    background = session.snap('protected-wake-background')
    log = session.out / 'hyprland.log'
    start = log.stat().st_size
    owner = session.open(ident, image=True)
    time.sleep(.7)
    selector = 'address:' + owner['address']
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value="1",window=' +
               json.dumps(selector) + '})).ok)')
    evidence.until(lambda: session.hc('getprop', selector, 'no_screen_share').strip() == 'true', session.hypr)
    before = continuation_counts(session, start)
    for step in range(1, 7):
        session.move(owner, owner['at'][0] + 12 * step, owner['at'][1] + 4 * step)
        time.sleep(.04)
    time.sleep(1.0)
    live = session.snap('protected-wake-inner-live')
    during = continuation_counts(session, start)
    require(during['post_windows'] == before['post_windows'] and
            during['under_owner'] == before['under_owner'],
            ('protected owner seeded continuation draws', before, during))
    session.close(ident)
    evidence.until(lambda: not session.lookup(ident), session.scene)
    time.sleep(.5)
    after = continuation_counts(session, start)
    require(after['post_windows'] == before['post_windows'] and
            after['under_owner'] == before['under_owner'],
            ('protected wake drew after close', before, after))
    evidence.until(lambda: not ImageChops.difference(
        session.snap('protected-wake-erased'), background).getbbox(), session.hypr)
    return dict(outcome='denied', before=before, during=during, after=after,
                inner_screencopy_live=True,
                inner_live_differs_from_background=bool(ImageChops.difference(live, background).getbbox()),
                exact_background_erase=True)


def drag_bottom_right(session, client, dx, dy):
    monitor = session.monitor()
    bounds = (monitor['width'], monitor['height'])
    x, y = client['at']
    w, h = client['size']
    start = (x + w - 12, y + h - 12)
    session.hc('eval', 'hl.unbind("mouse:272"); hl.bind("mouse:272",hl.dsp.window.resize(),{mouse=true})')
    try:
        with socket.socket(socket.AF_UNIX) as sock:
            peer(sock, session.runtime / session.env['WAYLAND_DISPLAY'], session.hypr_pid)
            pointer = HeldPointer(sock, bounds, [])
            pointer.connect()
            try:
                pointer.move(start)
                time.sleep(.08)
                pointer.button(True)
                pointer.segment((start[0] + dx, start[1] + dy), .4)
                pointer.button(False)
            finally:
                pointer.close()
    finally:
        session.hc('eval', 'hl.unbind("mouse:272")')


def size_only_resize(session, manifest, background, stock_default):
    """An independent size-only Resize starts no package or native Bubble effect."""
    configure(session, 'workspace={enabled=false},window={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    client = session.open(IDENT, image=True)
    time.sleep(.7)
    configure_move_only(session, manifest, stock_default)
    session.hc('hyprimate:profile', 'start')
    drag_bottom_right(session, client, 80, 56)
    evidence.until(lambda: (current := session.lookup(IDENT)) and
                   current['address'] == client['address'] and
                   tuple(current['size']) == (520, 356) and current['at'] == client['at'], session.hypr)
    time.sleep(.8)
    frame = session.snap('size-only-resize')
    report = profile(session, 'stop')
    evidence.save(session.out / 'size-only-resize-profile.json', report)
    draws = {route: sum(count_frames(report, operation, route)
                        for operation in ('open', 'shared', 'close', 'resize'))
             for route in ('shader', 'bubble')}
    require(not any(draws.values()), ('size-only Resize drew an effect', draws))
    item = session.lookup(IDENT)
    x, y = item['at']
    w, h = item['size']
    box = (x + 20, y + 20, x + w - 20, y + h - 20)
    require(ImageChops.difference(frame.crop(box), background.crop(box)).getbbox(),
            'resized window not visible in ordinary presentation')
    session.close(IDENT)
    evidence.until(lambda: not ImageChops.difference(
        session.snap('size-only-erased'), background).getbbox(), session.hypr)
    return dict(draws=draws, size=[520, 356], ordinary_visible=True, exact_background_erase=True)


def _output_route_case(session, manifest, stock_default, label, background):
    """Open/Move/Close on a non-trivial output route, fail-closed either way."""
    configure_lifecycle(session, manifest, stock_default)
    session.hc('hyprimate:profile', 'start')
    log = session.out / 'hyprland.log'
    start = log.stat().st_size
    client = session.open(IDENT, image=True)
    time.sleep(.7)
    frame = session.snap(label + '-open')
    wake_before = continuation_counts(session, start)
    for step in range(1, 5):
        session.move(client, client['at'][0] + 10 * step, client['at'][1] + 3 * step)
        time.sleep(.04)
    time.sleep(.8)
    wake_during = continuation_counts(session, start)
    report = profile(session, 'stop')
    evidence.save(session.out / (label + '-profile.json'), report)
    shader = count_frames(report, 'shared', 'shader')
    native = count_frames(report, 'shared', 'bubble')
    require(native == 0, (label, 'built-in Bubble substitution on special output route', native))
    visible = bool(ImageChops.difference(frame, background).getbbox())
    require(visible, (label, 'window not visible on special output route'))
    # Wakes are denied on mirrored/rotated routes; window-local draws may fail closed to ordinary.
    require(wake_during['post_windows'] == wake_before['post_windows'],
            (label, 'orphan wake drew on special output route', wake_before, wake_during))
    outcome = 'package-draws' if shader > 1 else 'fail-closed-ordinary'
    session.close(IDENT)
    evidence.until(lambda: not session.lookup(IDENT), session.scene)
    evidence.until(lambda: not ImageChops.difference(
        session.snap(label + '-erased'), background).getbbox(), session.hypr)
    wake_after = continuation_counts(session, start)
    if stock_default:
        require(not any(wake_after.values()), (label, 'stock output drew a wake', wake_after))
    return dict(outcome=outcome, shader_shared=shader, bubble_shared=native,
                wake_before=wake_before, wake_during=wake_during, wake_after=wake_after,
                ordinary_visible=visible, exact_background_erase=True)


def output_routes(session, manifest, stock_default=False):
    """Exercise rotated and mirrored routes where the private harness can."""
    results = {}
    source = session.output
    # Rotated route: transform the only output, then restore it.
    session.hc('eval', f'hl.monitor({{output={json.dumps(source)},mode="1280x960@60",'
               'position="0x0",scale=1,transform=1})')
    evidence.until(lambda: any(row['name'] == source and row.get('transform') == 1
                               for row in json.loads(session.hc('-j', 'monitors', 'all'))), session.hypr)
    try:
        rotated_background = stable_wallpaper(session)
        results['rotated'] = _output_route_case(session, manifest, stock_default,
                                                'rotated', rotated_background)
    finally:
        session.hc('eval', f'hl.monitor({{output={json.dumps(source)},mode="1280x960@60",'
                   'position="0x0",scale=1,transform=0})')
        evidence.until(lambda: any(row['name'] == source and row.get('transform') == 0
                                   for row in json.loads(session.hc('-j', 'monitors', 'all'))), session.hypr)
    # Mirrored route: a real mirror destination of the source output.
    require(session.hc('output', 'create', 'wayland', MIRROR_DESTINATION) == 'ok',
            'could not create private mirror destination')
    try:
        evidence.until(lambda: any(row['name'] == MIRROR_DESTINATION
                                   for row in json.loads(session.hc('-j', 'monitors', 'all'))), session.hypr)
        session.hc('eval', f'hl.monitor({{output={json.dumps(source)},mode="1280x960@60",position="0x0",scale=1}}); '
                   f'hl.monitor({{output={json.dumps(MIRROR_DESTINATION)},mode="1280x960@60",'
                   f'position="1280x0",scale=1,mirror={json.dumps(source)}}})')

        def mirrored():
            rows = {row['name']: row for row in json.loads(session.hc('-j', 'monitors', 'all'))}
            return rows if (MIRROR_DESTINATION in rows and source in rows and
                            str(rows[MIRROR_DESTINATION].get('mirrorOf')) == str(rows[source]['id'])) else None

        evidence.until(mirrored, session.hypr)
        previous = None

        def settled_mirror():
            nonlocal previous
            frame = session.snap('mirrored-background')
            stable = previous is not None and ImageChops.difference(frame, previous).getbbox() is None
            previous = frame
            return frame if stable and any(high > low for low, high in frame.getextrema()) else None

        plain_background = evidence.until(settled_mirror, session.hypr)
        results['mirrored'] = _output_route_case(session, manifest, stock_default,
                                                 'mirrored', plain_background)
        results['mirrored']['monitors'] = mirrored()
    finally:
        session.hc('eval', f'hl.monitor({{output={json.dumps(MIRROR_DESTINATION)},mode="1280x960@60",'
                   'position="1280x0",scale=1,mirror=""})')
        evidence.until(lambda: any(row['name'] == MIRROR_DESTINATION and
                                   row.get('mirrorOf') in ('none', None, '')
                                   for row in json.loads(session.hc('-j', 'monitors', 'all'))), session.hypr)
        require(session.hc('output', 'remove', MIRROR_DESTINATION) == 'ok',
                'could not remove private mirror destination')
        evidence.until(lambda: all(row['name'] != MIRROR_DESTINATION
                                   for row in json.loads(session.hc('-j', 'monitors', 'all'))), session.hypr)
    return results


def verify(session, manifest, stock_default=False):
    def settings(enabled, moving=False):
        fragment = effect_fragment(manifest if enabled else None, stock_default)
        active = 'true' if enabled else 'false'
        configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
                  f'open={{enabled={active},{fragment}{duration_options(stock_default)}}},'
                  f'close={{enabled={active},{fragment}{duration_options(stock_default)}}},'
                  f'movement={{enabled={str(moving).lower()}}},move={{{fragment}}}}}')
        session.hc('eval', 'hl.config({decoration={blur={enabled=false}}})')
        if stock_default and enabled:
            require_unset_effects(session)

    def same(name, expected):
        def match():
            image = session.snap(name)
            return image if not ImageChops.difference(image, expected).getbbox() else None
        return evidence.until(match, session.hypr)

    def count(report, route, operation):
        return count_frames(report, operation, route)

    def specimen(floating):
        rule = 'float=true,move="96 96"' if floating else 'float=false'
        session.hc('eval', f'hl.window_rule({{name="bubble-lifecycle-specimen",'
                   f'match={{title="^PaperEvidence-{IDENT}$"}},{rule}}})')

    specimen(False)
    settings(False)
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    background = stable_wallpaper(session)
    source = session.open(IDENT, image=True)
    time.sleep(.7)
    flat = session.snap('flat-reference')
    require(ImageChops.difference(flat, background).getbbox(), 'flat client absent')
    session.close(IDENT)
    same('flat-erased', background)
    settings(True)
    log_start = session.instance_log.stat().st_size
    results = {}

    session.hc('hyprimate:profile', 'start')
    require(not session.open(IDENT, image=True)['floating'], 'Bubble Open fixture must be tiled')
    evidence.until(lambda: count(profile(session, 'report'), 'shader', 'shared') > 2, session.hypr)
    same('opening-exact-handoff', flat)
    report = profile(session, 'stop')
    require(count(report, 'shader', 'shared') > 2, 'package Open did not draw')
    require(count(report, 'bubble', 'shared') == 0, 'native Open fallback')
    evidence.save(session.out / 'open-profile.json', report)
    results['open'] = {'exact_flat_handoff': True, 'shader_shared': count(report, 'shader', 'shared')}
    settings(False)
    session.close(IDENT)
    same('opening-control-erased', background)
    specimen(True)
    source = session.open(IDENT, image=True)
    require(source['floating'], 'Bubble Move fixture must be floating')
    time.sleep(.7)
    settings(True, moving=True)

    session.hc('hyprimate:profile', 'start')
    origin = source['at']
    selector = 'window="address:' + source['address'] + '"'
    for i in range(1, 9):
        x, y = origin[0] + 14 * i, origin[1] + 4 * i
        session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},relative=false,{selector}}})).ok)')
        time.sleep(.025)
    evidence.until(lambda: count(profile(session, 'report'), 'shader', 'shared') > 1, session.hypr)
    session.snap('move-before-close')
    session.close(IDENT)
    same('move-close-erased', background)
    report = profile(session, 'stop')
    require(count(report, 'shader', 'shared') > 1 and count(report, 'shader', 'close') > 1,
            'Move to Close did not stay package-owned')
    require(count(report, 'bubble', 'shared') == 0 and count(report, 'bubble', 'close') == 0,
            'native Move/Close fallback')
    evidence.save(session.out / 'move-close-profile.json', report)
    results['move_close'] = {'exact_erase': True, 'shader_shared': count(report, 'shader', 'shared'),
                             'shader_close': count(report, 'shader', 'close')}
    specimen(False)
    settings(True)

    session.hc('hyprimate:profile', 'start')
    require(not session.open(IDENT, image=True)['floating'], 'interrupted Bubble Open fixture must be tiled')
    evidence.until(lambda: count(profile(session, 'report'), 'shader', 'shared') > 2, session.hypr)
    session.close(IDENT)
    same('open-close-erased', background)
    report = profile(session, 'stop')
    require(count(report, 'shader', 'shared') > 2 and count(report, 'shader', 'close') > 1,
            'interrupted Open to Close did not stay package-owned')
    require(count(report, 'bubble', 'shared') == 0 and count(report, 'bubble', 'close') == 0,
            'native interrupted Open/Close fallback')
    evidence.save(session.out / 'open-close-profile.json', report)
    with session.instance_log.open() as stream:
        stream.seek(log_start)
        failures = [line.strip() for line in stream if 'using native fallback' in line or
                    'window lifecycle' in line.lower() and 'fail' in line.lower()]
    require(not failures, ('package errors or fallback', failures))
    results['open_close'] = {'exact_erase': True, 'shader_close': count(report, 'shader', 'close')}
    specimen(True)
    results['overlapping_resize'] = overlapping_lifecycle(session, manifest, background, stock_default)
    results['stock_wake'] = stock_wake(session, manifest, stock_default)
    results['protected_wake'] = protected_wake_denied(session, manifest, stock_default)
    results['size_only_resize'] = size_only_resize(session, manifest, background, stock_default)
    results['output_routes'] = output_routes(session, manifest, stock_default)
    results['overlapping_resize_scope'] = (
        'Diagnostic unsynchronized captures, not parity or proof of refraction, '
        'wake attribution, protection, erasure, or resource retirement')
    results['scope'] = 'window-local assertions plus diagnostic overlapping-scene captures'
    results['compositor'] = json.loads(session.hc('-j', 'version'))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    parser.add_argument('--package', type=Path,
                        help='explicit Bubble manifest (legacy comparison arm only; omit with --stock-default)')
    parser.add_argument('--stock-default', '--builtin', action='store_true', dest='stock_default',
                        help='installed bundled Bubble selected by style="bubble" defaults alone')
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'),
                        help='short directory for disposable compositor sockets and runtime state')
    args = parser.parse_args()
    if args.stock_default and args.package:
        parser.error('--stock-default conflicts with an explicit --package manifest')
    if not args.stock_default and not args.package:
        parser.error('either --stock-default or an explicit --package manifest is required')
    plugin = args.plugin.resolve(strict=True)
    manifest = args.package.resolve(strict=True) if args.package else None
    node = args.render_node
    out = args.output.resolve()
    evidence.Session = BubbleSession

    def witness(session):
        result = verify(session, manifest, args.stock_default)
        evidence.save(out / 'live-observations.json', result)
        return result

    result = evidence.session_run(out, plugin, node, 'native', witness,
                                  runtime_root=args.runtime_root.resolve(strict=True))
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    if manifest is not None:
        result['package_artifacts'] = {p.name: evidence.construction.digest(p)
                                       for p in manifest.parent.iterdir() if p.is_file()}
        result['selector'] = 'explicit-package'
    else:
        result['selector'] = 'bundled:wasm-bubble (installed default)'
        if BUNDLED_MANIFEST.is_file():
            result['bundled_manifest_reference'] = evidence.construction.digest(BUNDLED_MANIFEST)
    evidence.save(out / 'observations.json', result)
    print(f'Bubble private window-local witness written to {out}')


if __name__ == '__main__':
    main()
