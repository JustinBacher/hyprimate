#!/usr/bin/env python3
"""Witness native and ordinary Liquid package events in a private compositor.

This records visible draws, endpoint images, geometry, and renderer receipts;
frame counts are not timing or phase-locked parity claims. Stock Hyprland
cannot certify exterior pixels for ordinary off-centre recentered closes.

Close expectations by mode:

- Default (explicit manifest, recentered, Liquid base style): the explicit path
  keeps Close without substitution. Neither shader nor built-in Liquid Close
  frames draw, and the finalized log carries exactly one
  "recentered Liquid Close is unsupported" warning.
- ``--expect-fixed-close``: a fixed-placement manifest; the package Close draws.
- ``--backend-default``: the package arm sets no backend, effect or Liquid
  duration and relies on the built-in defaults (bundled manifest staged in a
  private install). A fixed manifest draws package Open/translated Move/Close;
  a recentered manifest draws package Open/Move with built-in Liquid Close
  under the same single-warning denial. The native arm explicitly selects
  ``backend="native"`` for open, close and movement. An independent resize
  must not gain shader ownership.

Scoped package-only arms (--arm) run one short case per invocation on the
unset-backend bundled route. See verify_arm. Historical native references
require --native-reference with --old-binary.
"""
import argparse
import hashlib
import json
import re
from pathlib import Path
import sys
import time

from PIL import Image, ImageChops

_NESTED_DIR = str(Path(__file__).resolve().parents[3] / 'tests' / 'nested')
if _NESTED_DIR not in sys.path:
    sys.path.insert(0, _NESTED_DIR)

import compute_evidence as evidence
from nested_session import configure, configure_blur, difference

DURATION = 880
IDENT = 'liquid-authored-proof'
DENIAL_WARNING = 'recentered Liquid Close is unsupported'
ROOT = Path(__file__).resolve().parents[3]
BUNDLED_MANIFEST = ROOT / 'effects/liquid/liquid/effect.json'
ARMS = ('open-tiled', 'open', 'move', 'resize-translated', 'resize-same-anchor',
        'edge-open', 'edge-close', 'close-fixed', 'close-recenter',
        'close-fixed-clipped', 'close-recenter-clipped', 'close-interrupted',
        'protected')
# Every non-standard (custom) Liquid edge rule: deviation from the bundled
# screen/bottom/auto edge frame. Values are Lua literals.
OPEN_EDGE_RULES = {
    'open-edge-top': {'default_animation_edge': json.dumps('top')},
    'open-edge-left': {'default_animation_edge': json.dumps('left')},
    'open-edge-right': {'default_animation_edge': json.dumps('right')},
    'open-edge-work-area': {'edge_bounds': json.dumps('work_area')},
}
CLOSE_EDGE_RULES = {
    'close-side-nearest': {'side': json.dumps('nearest')},
    'close-side-origin': {'side': json.dumps('origin')},
    'close-side-top': {'side': json.dumps('top')},
    'close-side-bottom': {'side': json.dumps('bottom')},
    'close-side-left': {'side': json.dumps('left')},
    'close-side-right': {'side': json.dumps('right')},
    'close-edge-work-area': {'edge_bounds': json.dumps('work_area')},
    'close-edge-top': {'default_animation_edge': json.dumps('top')},
    'close-edge-left': {'default_animation_edge': json.dumps('left')},
    'close-edge-right': {'default_animation_edge': json.dumps('right')},
}


def require_unset_backend(session):
    # Current schema has no *.liquid.backend keys at all: the bundled route
    # is selected by built-in defaults alone. Assert only that no event
    # effect path has been configured (never read the deleted backend keys).
    for event in ('open', 'close', 'move', 'resize'):
        value = json.loads(session.hc('-j', 'getoption',
                                      f'plugin:hyprimate:window:{event}:effect'))
        if value.get('str', '') != '':
            raise RuntimeError(('scoped arm effect path is not unset', event, value))


def close_capabilities(manifest_data):
    capabilities = manifest_data.get('event_capabilities') or {}
    close = capabilities.get('close') or {}
    declared = set()
    for key in ('optional', 'required'):
        declared.update(close.get(key) or [])
    return declared


SMOKE_CLOSE_RECEIPT = re.compile(
    r'window-evidence close .*?source=([\d.eE+-]+),([\d.eE+-]+),([\d.eE+-]+),([\d.eE+-]+) '
    r'bounds=([\d.eE+-]+),([\d.eE+-]+),([\d.eE+-]+),([\d.eE+-]+)')


def smoke_close_receipts(log_path):
    # CloseRenderGuard diagnostics: source=<original crop x,y,w,h>
    # bounds=<rendered device bounds x,y,w,h>. A recentered Close renders
    # bounds centered on the output while source stays at the window crop.
    receipts = []
    for line in Path(log_path).read_text(errors='replace').splitlines():
        match = SMOKE_CLOSE_RECEIPT.search(line)
        if match:
            values = [float(group) for group in match.groups()]
            receipts.append({'source': values[:4], 'bounds': values[4:], 'line': line})
    return receipts


def _lua_options(options):
    return ''.join(f',{key}={value}' for key, value in (options or {}).items())


def configure_mode(session, manifest, mode, open_options=None, close_options=None):
    if mode == 'default':
        # Package-by-default arm: leave backend, effects and Liquid durations
        # unset so the built-in defaults (staged bundled package) decide.
        # This arm must run before any arm that sets backend="native"
        # explicitly, because omitted keys keep their previous values.
        # Edge options are the only additions: they are the rule under test,
        # never a backend/effect/duration selection.
        configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
                           'movement={enabled=true},open={enabled=true' +
                           (',options={liquid={' + _lua_options(open_options)[1:] + '}}' if open_options else '') +
                           '},close={enabled=true' +
                           (',options={liquid={' + _lua_options(close_options)[1:] + '}}' if close_options else '') +
                           '}}')
        return
    selection = 'effect=""'
    liquid = 'duration=' + str(DURATION)
    movement_backend = ''
    if mode == 'native':
        # After the package-by-default flip the native control must opt out
        # explicitly for every Liquid backend it exercises.
        liquid += ',backend="native"'
        movement_backend = ',options={liquid={backend="native"}}'
    elif mode == 'package':
        parameters = json.dumps(json.dumps({'natural_timing': False}))
        selection = ('effect=' + json.dumps(str(manifest)) +
                     ',effect_duration=' + str(DURATION) +
                     ',effect_parameters=' + parameters)
    open_tail = '' if 'default_animation_edge' in (open_options or {}) else ',default_animation_edge="bottom"'
    close_tail = ('side="auto",' if 'side' not in (close_options or {}) else '') + \
        ('splash=true' if 'splash' not in (close_options or {}) else '') + \
        ('' if 'default_animation_edge' in (close_options or {}) else ',default_animation_edge="bottom"')
    settings = (
        'workspace={enabled=false},window={enabled=true,style="liquid",movement={enabled=true' +
        movement_backend + '},'
        'open={enabled=true,options={liquid={' + liquid + _lua_options(open_options) +
        open_tail + '}},' + selection + '},'
        'close={enabled=true,options={liquid={' + liquid + _lua_options(close_options) +
        (',' + close_tail if close_tail else '') + '}},' + selection + '},'
        'move={' + selection + '},resize={' + selection + '}}'
    )
    configure(session, settings)


def _frames(report, style):
    return sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
               if row.get('domain') == 'window' and row.get('style') == style)


def verify(session, manifest, blur, centered_close=False, backend_default=False):
    lifecycle = json.loads(manifest.read_text())['window_lifecycle']
    placement = lifecycle.get('close_placement')
    expect_package_mapped = not blur or lifecycle.get('mapped_blur', False)
    expect_package_close = placement == 'fixed'
    package_key = 'default' if backend_default else 'package'
    if blur:
        session.hc('eval', 'hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,'
                   'rounding=22,blur={enabled=true,size=3,passes=2}}})')
        for option, expected in (('decoration:blur:enabled', True),
                                 ('decoration:active_opacity', .82),
                                 ('decoration:inactive_opacity', .82)):
            value = json.loads(session.hc('-j', 'getoption', option))
            actual = value.get('bool', value.get('int')) if isinstance(expected, bool) else value.get('float')
            if actual is None or abs(actual - expected) > .0001:
                raise RuntimeError(('blur setting did not stick', option, value))
    time.sleep(1.45)
    session.hc('dismissnotify', '-1')
    background = session.snap('comparison-background')
    observations = {}
    screenshots = {}

    def run_mode(mode):
        configure_mode(session, manifest, mode)
        time.sleep(.35)
        log_start = session.instance_log.stat().st_size
        observations[mode] = {}
        screenshots[mode] = []

        def stage(phase, action, offsets, settle):
            start = time.monotonic()
            session.hc('hyprimate:profile', 'start')
            action()
            samples = []
            for index, offset in enumerate(offsets):
                time.sleep(max(0, start + offset - time.monotonic()))
                image = session.snap(f'{mode}-{phase}-{index:02d}')
                client = session.lookup(IDENT)
                samples.append({
                    'at_s': time.monotonic() - start,
                    'geometry': ({'at': client['at'], 'size': client['size']} if client else None),
                    'background_difference': difference(image, background),
                })
                if index == 1:
                    screenshots[mode].append(image)
            time.sleep(max(0, start + settle - time.monotonic()))
            endpoint = session.snap(f'{mode}-{phase}-end')
            report = json.loads(session.hc('hyprimate:profile', 'stop'))
            evidence.save(session.out / f'{mode}-{phase}-profile.json', report)
            result = {
                'counts': {'liquid': _frames(report, 'liquid'),
                           'shader': _frames(report, 'shader')},
                'samples': samples,
                'settled_background_difference': difference(endpoint, background),
                'profile': f'{mode}-{phase}-profile.json',
            }
            observations[mode][phase] = result
            return endpoint

        opened = stage('open', lambda: session.open(IDENT),
                       (.15, .33, .57, .86), 1.55)
        client = session.lookup(IDENT)
        if not client or difference(opened, background) <= 5:
            raise RuntimeError((mode, 'opening did not reach visible terminal window', observations))
        moved = stage('move', lambda: session.move(session.lookup(IDENT), 480, 330),
                      (.12, .27, .50, .75), 1.5)
        client = session.lookup(IDENT)
        if (difference(opened, moved) <= 6 or not client
                or client['at'] != [480, 330]):
            raise RuntimeError((mode, 'move did not reach requested geometry', observations))
        if backend_default and mode == package_key:
            # Hyprland keeps the floating window centered when resizing it.
            # This moves the top-left without a separate Move request.
            size = [client['size'][0] + 80, client['size'][1] + 60]
            at = [client['at'][0] - 40, client['at'][1] - 30]
            selector = json.dumps('address:' + client['address'])
            def resize():
                session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.resize({x=' +
                           str(size[0]) + ',y=' + str(size[1]) +
                           ',relative=false,window=' + selector + '})).ok)')
            stage('resize', resize, (.15, .30, .50), 1.2)
            client = session.lookup(IDENT)
            if not client or client['at'] != at or client['size'] != size:
                raise RuntimeError((mode, 'independent resize did not reach requested geometry',
                                    observations[mode]['resize']))
            if observations[mode]['resize']['counts']['shader'] != 0:
                raise RuntimeError((mode, 'independent resize gained shader ownership',
                                    observations[mode]['resize']))
        if centered_close:
            from window_package_bench import centered_candidate, place_at_centered_candidate
            centered, _monitor = centered_candidate(session)
            place_at_centered_candidate(session, IDENT, centered)
            time.sleep(1.5)
        closed = stage('close', lambda: session.close(IDENT),
                       (.15, .31, .53, .77), 1.8)
        time.sleep(.2)
        stable = session.snap(f'{mode}-close-erased')
        endpoint_bbox = ImageChops.difference(
            closed.convert('RGB'), background.convert('RGB')).getbbox()
        stable_bbox = ImageChops.difference(
            stable.convert('RGB'), background.convert('RGB')).getbbox()
        observations[mode]['close']['erase'] = {
            'endpoint_difference_bbox': endpoint_bbox,
            'stable_difference_bbox': stable_bbox,
        }
        if session.lookup(IDENT) or endpoint_bbox is not None or stable_bbox is not None:
            raise RuntimeError((mode, 'close did not exactly erase to the background',
                                observations[mode]['close']['erase']))
        with session.instance_log.open() as stream:
            stream.seek(log_start)
            lines = [line.rstrip() for line in stream]
            observations[mode]['fallback_lines'] = [
                line for line in lines if 'using native fallback' in line]
            observations[mode]['close_blur_routes'] = [
                line for line in lines if 'shader close blur queued:' in line]

    # Package arm first: in backend-default mode it must observe pristine
    # built-in defaults before the native arm sets backend="native".
    modes = (package_key, 'native')
    run_mode(package_key)

    # Protected windows must never become package sources in any phase. Run
    # while the package/default configuration is still in effect.
    configure_mode(session, manifest, package_key)
    session.hc('hyprimate:profile', 'start')
    session.open('protected')
    time.sleep(1.2)
    protected = session.lookup('protected')
    if not protected:
        raise RuntimeError('protected fixture did not open')
    protected_rule = session.hc('getprop', 'address:' + protected['address'], 'no_screen_share')
    if protected_rule != 'true':
        raise RuntimeError(('protected fixture did not acquire no_screen_share', protected_rule))
    session.move(protected, 320, 240)
    time.sleep(1.2)
    session.close('protected')
    time.sleep(1.2)
    protected_profile = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'protected-profile.json', protected_profile)
    if _frames(protected_profile, 'shader'):
        raise RuntimeError(('protected source unexpectedly reached the package', protected_profile))
    observations['protected'] = {'shader_frames': _frames(protected_profile, 'shader'),
                                 'profile': 'protected-profile.json'}

    run_mode('native')

    sheet = Image.new('RGB', (960, 480))
    for row, mode in enumerate(modes):
        for column, image in enumerate(screenshots[mode][:3]):
            sheet.paste(image.resize((320, 240), Image.Resampling.LANCZOS),
                        (320 * column, 240 * row))
    sheet.save(session.out / 'visual-pairs.png')
    evidence.save(session.out / 'staged-results.json', observations)

    for phase in ('open', 'move'):
        native_count = observations['native'][phase]['counts']['liquid']
        package_count = observations[package_key][phase]['counts']['shader']
        # Native Liquid can also decline mapped blur; Close remains the positive control.
        if ((not blur and native_count < 8) or observations['native'][phase]['counts']['shader'] or
                (package_count < 8 or observations[package_key][phase]['counts']['liquid']
                 if expect_package_mapped else package_count != 0)):
            raise RuntimeError(('native control or declared package blur route did not match policy',
                                phase, observations))
    if (observations['native']['close']['counts']['liquid'] < 8 or
            observations['native']['close']['counts']['shader']):
        raise RuntimeError(('native close positive control did not draw', observations['native']['close']))

    package_close = observations[package_key]['close']['counts']['shader']
    native_close = observations[package_key]['close']['counts']['liquid']
    if expect_package_close:
        if package_close < 8 or native_close:
            raise RuntimeError(('authorized package close did not draw', observations[package_key]['close']))
    elif package_close or (native_close < 8 if backend_default else native_close != 0):
        raise RuntimeError(('recenter denial did not match the selection policy',
                            observations[package_key]['close']))
    return observations


def verify_arm(session, manifest, arm, native_reference=False, close_expect=None):
    # One short package-only case on the unset-backend bundled route (or, with
    # native_reference on an older binary, the same case on built-in Liquid).
    # Every case asserts direct profile counts and exact erasure; protected
    # asserts zero frames from either renderer.
    manifest_data = json.loads(manifest.read_text())
    lifecycle = manifest_data['window_lifecycle']
    placement = lifecycle.get('close_placement')
    capabilities = close_capabilities(manifest_data)
    mode = 'native' if native_reference else 'default'
    want = 'liquid' if native_reference else 'shader'
    other = 'shader' if native_reference else 'liquid'
    close_draw = 'ordinary' if (close_expect == 'ordinary' and not native_reference) else 'draw'
    observations = {'arm': arm, 'mode': mode, 'close_placement': placement,
                    'close_capabilities': sorted(capabilities),
                    'partial_close_source': lifecycle.get('partial_close_source', False),
                    'close_expect': close_draw, 'expected_denials': 0, 'cases': {}}
    time.sleep(1.45)
    session.hc('dismissnotify', '-1')
    background = session.snap('arm-background')

    def cfg(open_options=None, close_options=None):
        configure_mode(session, manifest, mode, open_options, close_options)
        if not native_reference:
            require_unset_backend(session)
        for prefix, options in (('open', open_options), ('close', close_options)):
            for key, expected in (options or {}).items():
                value = json.loads(session.hc(
                    '-j', 'getoption',
                    f'plugin:hyprimate:window:{prefix}:options:liquid:{key}'))
                if value.get('str') != json.loads(expected):
                    raise RuntimeError(('edge option did not stick', prefix, key, value))
        time.sleep(.35)

    def counts_of(name, action, settle=1.5):
        start = time.monotonic()
        session.hc('hyprimate:profile', 'start')
        action()
        samples = []
        for index, offset in enumerate((.18, .42)):
            time.sleep(max(0, start + offset - time.monotonic()))
            image = session.snap(f'{arm}-{name}-{index:02d}')
            samples.append({'at_s': time.monotonic() - start,
                            'background_difference': difference(image, background),
                            'difference_bbox': ImageChops.difference(
                                image.convert('RGB'), background.convert('RGB')).getbbox()})
        time.sleep(max(0, start + settle - time.monotonic()))
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / f'{name}-profile.json', report)
        return {'counts': {'liquid': _frames(report, 'liquid'),
                           'shader': _frames(report, 'shader')},
                'samples': samples, 'profile': f'{name}-profile.json'}

    def assert_counts(label, result, expect):
        if expect == 'draw' and (result['counts'][want] < 8 or result['counts'][other]):
            raise RuntimeError((label, 'expected drawn frames only', result))
        if expect == 'ordinary' and (result['counts'][want] or result['counts'][other]):
            raise RuntimeError((label, 'expected ordinary presentation, no effect frames', result))

    def wait_gone(ident):
        deadline = time.monotonic() + 8
        while session.lookup(ident) and time.monotonic() < deadline:
            time.sleep(.1)
        if session.lookup(ident):
            raise RuntimeError((arm, 'window did not disappear', ident))

    def erased(name, ident):
        wait_gone(ident)
        time.sleep(.3)
        shot = session.snap(name)
        bbox = ImageChops.difference(shot.convert('RGB'),
                                     background.convert('RGB')).getbbox()
        if bbox is not None:
            raise RuntimeError((name, 'close did not exactly erase to the background', bbox))
        return bbox

    def open_settled(ident):
        session.open(ident)
        time.sleep(1.3)
        client = session.lookup(ident)
        if not client:
            raise RuntimeError((arm, 'fixture did not open', ident))
        return client

    def close_case(name, ident, expect):
        result = counts_of(name, lambda: session.send('close', ident), settle=1.7)
        assert_counts(name, result, expect)
        result['erase_bbox'] = erased(f'{arm}-{name}-erased', ident)
        return result

    cases = observations['cases']
    if arm in ('open-tiled', 'open', 'edge-open', 'close-interrupted', 'protected'):
        tiled_titles = f'liquid-tiled|{IDENT}|liquid-open-.*|liquid-interrupted-open|protected'
        session.hc('eval', 'hl.window_rule({name="liquid-evidence-tiled",'
                           f'match={{title="^PaperEvidence-({tiled_titles})$"}},float=false}})')
    if arm == 'open-tiled':
        ident = 'liquid-tiled'
        cfg()
        result = counts_of('open-tiled', lambda: session.open(ident))
        client = session.lookup(ident)
        if not client or client.get('floating') is not False:
            raise RuntimeError((arm, 'stock Open specimen is not tiled', client))
        assert_counts(arm, result, 'draw')
        cases[arm] = {**result, 'floating': client.get('floating'),
                      'close': close_case('open-tiled-close', ident, 'draw')}
    elif arm == 'open':
        cfg()
        result = counts_of('open', lambda: session.open(IDENT))
        assert_counts(arm, result, 'draw')
        cases[arm] = {**result, 'close': close_case('open-close', IDENT, 'draw')}
    elif arm == 'move':
        ident = 'liquid-move'
        cfg()
        open_settled(ident)
        result = counts_of('move', lambda: session.move(session.lookup(ident), 480, 330))
        client = session.lookup(ident)
        if not client or client['at'] != [480, 330]:
            raise RuntimeError((arm, 'move did not reach requested geometry', client))
        assert_counts(arm, result, 'draw')
        cases[arm] = {**result, 'close': close_case('move-close', ident, 'draw')}
    elif arm in ('resize-translated', 'resize-same-anchor'):
        ident = 'liquid-resize'
        cfg()
        client = open_settled(ident)
        at, size = list(client['at']), list(client['size'])
        new_size = [size[0] + 80, size[1] + 60]
        selector = json.dumps('address:' + client['address'])
        def do_resize():
            code = ('assert(hl.dispatch(hl.dsp.window.resize({x=' + str(new_size[0]) +
                    ',y=' + str(new_size[1]) + ',relative=false,window=' + selector + '})).ok)')
            if arm == 'resize-same-anchor':
                code += (';assert(hl.dispatch(hl.dsp.window.move({x=' + str(at[0]) +
                         ',y=' + str(at[1]) + ',relative=false,window=' + selector + '})).ok)')
            session.hc('eval', code)
        result = counts_of(arm, do_resize, settle=1.4)
        expected_at = at if arm == 'resize-same-anchor' else [at[0] - 40, at[1] - 30]
        client = session.lookup(ident)
        if not client or client['at'] != expected_at or client['size'] != new_size:
            raise RuntimeError((arm, 'resize did not reach requested geometry', client))
        expect = 'draw' if (native_reference or arm == 'resize-translated') else 'ordinary'
        assert_counts(arm, result, expect)
        cases[arm] = {**result, 'geometry': {'at': client['at'], 'size': client['size']},
                      'close': close_case('resize-close', ident, 'draw')}
    elif arm == 'edge-open':
        for rule, options in OPEN_EDGE_RULES.items():
            ident = 'liquid-' + rule
            cfg(open_options=options)
            result = counts_of(rule, lambda ident=ident: session.open(ident))
            assert_counts(rule, result, 'draw')
            cases[rule] = {**result, 'options': options,
                           'close': close_case(rule + '-cleanup', ident, 'draw')}
    elif arm == 'edge-close':
        for rule, options in CLOSE_EDGE_RULES.items():
            ident = 'liquid-' + rule
            cfg()
            open_settled(ident)
            cfg(close_options=options)
            cases[rule] = {'options': options, 'close': close_case(rule, ident, 'draw')}
    elif arm in ('close-fixed', 'close-recenter', 'close-fixed-clipped',
                 'close-recenter-clipped'):
        # Production declaration is fixed + optional retained_close_recenter
        # + partial_close_source: placement alone proves nothing. Unclipped
        # close-recenter starts on-screen and off-center so recentering is
        # observable in the window-evidence receipt (bounds centered on the
        # output, source at the original crop); clipped arms use the fixed
        # path with the partial source, recentered or not.
        ident = 'liquid-close'
        if arm == 'close-fixed':
            configure_blur(session)
        cfg()
        client = open_settled(ident)
        if arm.endswith('clipped'):
            session.move(session.lookup(ident), 1150, 820)
            time.sleep(1.3)
            client = session.lookup(ident)
            if not client or client['at'][0] + client['size'][0] <= background.width:
                raise RuntimeError((arm, 'expected source clipped at the right edge', client))
        else:
            at, size = client['at'], client['size']
            if (at[0] < 0 or at[1] < 0 or at[0] + size[0] > background.width
                    or at[1] + size[1] > background.height):
                raise RuntimeError((arm, 'unclipped specimen is not fully on-screen', client))
        if close_draw == 'ordinary' and placement == 'recenter' and not native_reference:
            observations['expected_denials'] += 1
        result = close_case(arm, ident, close_draw)
        result['smoke_close_receipts'] = smoke_close_receipts(session.out / 'hyprland.log')
        result['source_geometry'] = {'at': client['at'], 'size': client['size']}
        if arm == 'close-recenter' and close_draw == 'draw' and not native_reference:
            center = (background.width / 2, background.height / 2)
            matching = [receipt for receipt in result['smoke_close_receipts']
                        if abs(receipt['bounds'][0] + receipt['bounds'][2] / 2 - center[0]) <= 4
                        and abs(receipt['bounds'][1] + receipt['bounds'][3] / 2 - center[1]) <= 4
                        and abs((receipt['source'][0] + receipt['source'][2] / 2)
                                - (receipt['bounds'][0] + receipt['bounds'][2] / 2)) > 20]
            if not matching:
                raise RuntimeError((arm, 'no window-evidence receipt shows observed recentering '
                                         '(bounds centered on output, source off-center); '
                                         'raw fixed close_placement is not contrary evidence',
                                    result['smoke_close_receipts']))
            result['recenter_receipts'] = matching
        if arm.endswith('clipped') and close_draw == 'draw' and not native_reference:
            receipts = result['smoke_close_receipts']
            if not receipts or not any(receipt['source'][0] + receipt['source'][2] > background.width
                                       and receipt['bounds'][0] > background.width * .75
                                       for receipt in receipts):
                raise RuntimeError((arm, 'partially retained Close did not draw at its fixed origin'))
        cases[arm] = result
    elif arm == 'close-interrupted':
        cfg()
        def interrupt_open():
            session.open('liquid-interrupted-open')
            time.sleep(.25)
            session.send('close', 'liquid-interrupted-open')
        result = counts_of('interrupted-open', interrupt_open, settle=1.7)
        assert_counts('interrupted-open', result, 'draw')
        if not native_reference and not smoke_close_receipts(session.out / 'hyprland.log'):
            raise RuntimeError((arm, 'interrupted Open did not produce a package Close receipt'))
        result['erase_bbox'] = erased('arm-interrupted-open-erased', 'liquid-interrupted-open')
        cases['interrupted-open'] = result
        ident = 'liquid-interrupted-move'
        prior_receipts = len(smoke_close_receipts(session.out / 'hyprland.log'))
        open_settled(ident)
        def interrupt_move():
            session.move(session.lookup(ident), 480, 330)
            time.sleep(.25)
            session.send('close', ident)
        result = counts_of('interrupted-move', interrupt_move, settle=1.7)
        assert_counts('interrupted-move', result, 'draw')
        if not native_reference and len(smoke_close_receipts(session.out / 'hyprland.log')) <= prior_receipts:
            raise RuntimeError((arm, 'interrupted Move did not produce a package Close receipt'))
        result['erase_bbox'] = erased('arm-interrupted-move-erased', ident)
        cases['interrupted-move'] = result
    elif arm == 'protected':
        cfg()
        session.hc('hyprimate:profile', 'start')
        session.open('protected')
        time.sleep(1.2)
        protected = session.lookup('protected')
        if not protected:
            raise RuntimeError('protected fixture did not open')
        rule_value = session.hc('getprop', 'address:' + protected['address'], 'no_screen_share')
        if rule_value != 'true':
            raise RuntimeError(('protected fixture did not acquire no_screen_share', rule_value))
        session.move(protected, 320, 240)
        time.sleep(1.2)
        session.send('close', 'protected')
        wait_gone('protected')
        time.sleep(.3)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / 'protected-profile.json', report)
        result = {'counts': {'liquid': _frames(report, 'liquid'),
                             'shader': _frames(report, 'shader')},
                  'profile': 'protected-profile.json'}
        assert_counts(arm, result, 'ordinary')
        result['erase_bbox'] = erased('arm-protected-erased', 'protected')
        cases[arm] = result
    else:
        raise ValueError(f'unknown arm {arm!r}')
    evidence.save(session.out / 'arm-results.json', observations)
    return observations


def verify_close_receipts(observations, log_path, manifest, blur, backend_default=False):
    # Runs on the finalized log after the private compositor has stopped.
    # The native control never selects a shader and the protected probe must
    # draw zero shader frames, so a denied recentered Close warns exactly once.
    lines = log_path.read_text().splitlines()
    package_key = 'default' if backend_default else 'package'
    package = observations[package_key]
    package['fallback_lines'] = [
        line for line in lines if 'shader close backend faulted; falling back' in line]
    package['close_blur_routes'] = [
        line for line in lines if 'shader close blur queued:' in line]
    lifecycle = json.loads(manifest.read_text())['window_lifecycle']
    admitted = lifecycle.get('close_placement') == 'fixed'
    if not admitted:
        warnings = [line for line in lines if DENIAL_WARNING in line]
        package['close_denial_warnings'] = warnings
        if len(warnings) != 1:
            raise RuntimeError(('expected exactly one recentered Liquid Close denial '
                                'in the finalized log', warnings))
    if blur:
        routes = package['close_blur_routes']
        if not admitted and routes:
            raise RuntimeError(('denied Close queued a blur submission', routes))
        policy = lifecycle.get('close_blur', 'posed')
        if admitted and not any(
                f'shader close blur queued: {policy}' in line for line in routes):
            raise RuntimeError(('declared Close blur route was not submitted', policy, routes))


def _manifest_route(manifest_path, expect_fixed=False):
    manifest = json.loads(manifest_path.read_text())
    lifecycle = manifest.get('window_lifecycle')
    placement = lifecycle.get('close_placement') if isinstance(lifecycle, dict) else None
    if placement not in ('fixed', 'recenter'):
        raise ValueError(f'package close_placement is {placement!r}; expected fixed or recenter')
    if expect_fixed and placement != 'fixed':
        raise ValueError(f'package close_placement is {placement!r}; fixed is required')
    if (lifecycle.get('version') != 1 or lifecycle.get('drive_body') is not True or
            lifecycle.get('motion_trigger') != 'translation'):
        raise ValueError('package must use the v1 driven-body translation Liquid lifecycle')
    if not {'open', 'move', 'close'}.issubset(set(manifest.get('events', []))):
        raise ValueError('package manifest must declare open, move, and close events')
    return manifest_path


def _sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    parser.add_argument('--package', type=Path,
                        help='Liquid package manifest (effect.json; default: bundled source manifest)')
    parser.add_argument('--arm', choices=ARMS,
                        help='run one short scoped case on the unset-backend bundled route '
                             '(implies --backend-default; no native arm)')
    parser.add_argument('--native-reference', action='store_true',
                        help='run the historical built-in Liquid reference on --old-binary only')
    parser.add_argument('--old-binary', type=Path,
                        help='pre-cutover plugin build containing built-in Liquid '
                             '(required by --native-reference)')
    parser.add_argument('--close-expect', choices=('package', 'ordinary'),
                        help='scoped Close expectation: package draw, or ordinary presentation '
                             'with no effect frames (fail-closed recentered Close)')
    parser.add_argument('--expect-fixed-close', action='store_true',
                        help='expect a separately staged fixed-close diagnostic package')
    parser.add_argument('--backend-default', action='store_true',
                        help='package arm sets no backend, effect or Liquid duration and relies '
                             'on the built-in defaults (bundled manifest in a staged private '
                             'install); native arm explicitly selects backend="native"')
    parser.add_argument('--centered-close', action='store_true',
                        help='match native/package Close geometry and use a fixed acquisition seed')
    parser.add_argument('--blur', action='store_true',
                        help='enable native blur and translucent fixture opacity (legacy mode only)')
    parser.add_argument('--runtime-root', type=Path,
                        help='absolute existing directory for private compositor sockets '
                             '(default: this run output directory)')
    args = parser.parse_args()
    if (args.native_reference or args.arm is None) and args.old_binary is None:
        parser.error('the historical paired or native reference requires --native-reference --old-binary')
    if args.old_binary is not None and not args.native_reference:
        parser.error('--old-binary is only meaningful with --native-reference')
    if args.arm is not None and args.blur:
        parser.error('--blur is legacy-mode only; scoped arms run the bundled default route')
    plugin = args.plugin.resolve(strict=True)
    old_binary = args.old_binary.resolve(strict=True) if args.old_binary is not None else None
    effective_plugin = old_binary if args.native_reference else plugin
    manifest = (args.package or BUNDLED_MANIFEST).resolve(strict=True)
    node = evidence.resolve_render_node(args.render_node)
    if not manifest.is_file() or not node.is_char_device():
        parser.error('expected a package manifest and DRM render character device')
    expect_fixed = (args.arm.startswith('close-fixed') if args.arm is not None
                    else args.expect_fixed_close)
    try:
        manifest = _manifest_route(manifest, expect_fixed)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    manifest_data = json.loads(manifest.read_text())
    placement = manifest_data['window_lifecycle'].get('close_placement')
    if args.arm is not None and args.arm.startswith('close-recenter'):
        # Accept the production declaration (fixed + optional
        # retained_close_recenter) as well as a legacy recenter-placement
        # package; clipped recenter arms still capture/use the fixed path.
        if placement != 'recenter' and 'retained_close_recenter' not in close_capabilities(manifest_data):
            parser.error(f'--arm {args.arm} needs close_placement="recenter" or an event_capabilities '
                         'close retained_close_recenter declaration; pass --package accordingly')
    output = args.output.resolve()
    runtime_root = args.runtime_root if args.runtime_root is not None else output
    if args.arm is not None:
        smoke_env = ({'HYPRIMATE_WINDOW_SYNCHRONOUS_EVIDENCE': '1',
                      'HYPRIMATE_WINDOW_TIMING_TRACE': '1'}
                     if args.arm.startswith('close-') else {})
        result = evidence.session_run(
            output, effective_plugin, node, 'native',
            lambda session: verify_arm(session, manifest, args.arm,
                                       args.native_reference, args.close_expect),
            compute=False, runtime_root=runtime_root, child_env=smoke_env)
        lines = (output / 'private-hyprland.log').read_text(errors='replace').splitlines()
        result['close_denial_warnings'] = [line for line in lines if DENIAL_WARNING in line]
        result['fallback_lines'] = [line for line in lines if 'using native fallback' in line]
        if not args.native_reference and result['fallback_lines']:
            raise RuntimeError(('unexpected built-in fallback', result['fallback_lines']))
        if args.arm == 'close-fixed' and not args.native_reference and args.close_expect != 'ordinary':
            receipts = [line for line in lines if 'shader close blur queued: native_unwarped' in line]
            if not receipts:
                raise RuntimeError('fixed Close did not preserve the native-unwarped blur pass')
            result['cases']['close-fixed']['blur_receipts'] = receipts
        if not args.native_reference and len(result['close_denial_warnings']) != result['expected_denials']:
            raise RuntimeError(('scoped Close denial warning count mismatch',
                                result['expected_denials'], result['close_denial_warnings']))
    else:
        result = evidence.session_run(
            output, effective_plugin, node, 'native',
            lambda session: verify(session, manifest, args.blur, args.centered_close,
                                   args.backend_default), compute=False,
            runtime_root=runtime_root,
            child_env={**({'HYPRIMATE_MAPPED_BLUR_TRACE': '1'} if args.blur else {}),
                       **({'HYPRIMATE_BENCHMARK_FIXED_SEED': '1'} if args.centered_close else {})})
        verify_close_receipts(result, output / 'private-hyprland.log', manifest,
                              args.blur, args.backend_default)
    result['invocation'] = sys.argv
    result['plugin_sha256'] = _sha256(effective_plugin)
    result['requested_plugin_sha256'] = _sha256(plugin)
    if old_binary is not None:
        result['old_binary'] = str(old_binary)
        result['old_binary_sha256'] = _sha256(old_binary)
    result['native_reference'] = args.native_reference
    result['arm'] = args.arm
    result['package_artifacts'] = {
        file.name: _sha256(file) for file in sorted(manifest.parent.iterdir()) if file.is_file()}
    result['manifest_path'] = str(manifest)
    result['requested_close_placement'] = placement
    result['backend_default'] = args.backend_default or args.arm is not None
    result['blur_enabled'] = args.blur
    result['png_sha256'] = {
        file.name: _sha256(file) for file in sorted(output.glob('*.png'))}
    evidence.save(output / 'observations.json', result)
    print(f'Liquid package evidence written to {output}')


if __name__ == '__main__':
    main()
