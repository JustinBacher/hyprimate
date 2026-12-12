#!/usr/bin/env python3
"""Probe stock Bubble lower-scene access in a disposable nested display.

The synthetic package emits an unmistakable marker and displays its lower-scene
input, or blue when unavailable. Outer KWin capture observes Hyprland's displayed
output; an inner screencopy is a separate request and may cause a replay. Neither
is a scene fence or a guarantee that final output capture excludes effects.
"""
import argparse
import json
from pathlib import Path
import shutil
import time

import numpy as np
from PIL import Image, ImageChops

import burn_capture_exclusion as display
import compute_evidence as evidence
from bubble_package_evidence import BubbleReadback, configure
from swarm_close_evidence import count_frames, profile, require

IDENT = 'bubble-backdrop-probe'
DURATION = 12000

class BubbleDisplay(BubbleReadback, display.PrivateDisplaySession):
    def outer_snap(self, name):
        # The outer KWin raw capture reports RGBX8888; the shared legacy
        # Burn reader decoded it as BGRA. Normalize only this witness.
        b, g, r = super().outer_snap(name).split()
        image = Image.merge('RGB', (r, g, b))
        image.save(self.out / (name + '.png'))
        return image



def counts(image):
    pixels = np.asarray(image.convert('RGB'))
    r, g, b = (pixels[:, :, i] for i in range(3))
    green = (r >= 14) & (r <= 22) & (g >= 240) & (b >= 169) & (b <= 177)
    pink = (r >= 236) & (g >= 21) & (g <= 29) & (b >= 182) & (b <= 190)
    ys, xs = np.nonzero(green)
    yp, xp = np.nonzero(pink)
    return {
        'open_marker': int(((r > 245) & (g < 10) & (b > 245)).sum()),
        'move_marker': int(((r > 245) & (g > 245) & (b < 10)).sum()),
        'unavailable_blue': int(((r < 10) & (g < 10) & (b > 245)).sum()),
        'lower_generation_0': int(green.sum()),
        'lower_generation_0_bbox': [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())] if xs.size else None,
        'lower_generation_1': int(pink.sum()),
        'lower_generation_1_bbox': [int(xp.min()), int(yp.min()), int(xp.max()), int(yp.max())] if xp.size else None,
    }


def probe_package(manifest, directory):
    # Keep the actual Bubble lifecycle and WASM, changing only its presentation
    # passes in a disposable copy. The production package is never modified.
    shutil.copytree(manifest.parent, directory)
    target = directory / manifest.name
    data = json.loads(target.read_text())
    membrane = next(p for p in data['passes'] if p['name'] == 'membrane')
    membrane['fragment'] = 'probe.frag'
    membrane.pop('inputs', None)
    data['event_capabilities'] = {'version': 1, 'open': {'optional': ['live_lower_scene']},
                                  'move': {'optional': ['live_lower_scene']}}
    target.write_text(json.dumps(data, indent=2) + '\n')
    shutil.copyfile(Path(__file__).parent / 'fixtures/bubble_backdrop_probe.frag', directory / 'probe.frag')
    return target


def settings(session, effect, *, enabled=True, opening=True, stock_default=False):
    # Stock-default arm omits the effect fragment entirely: the installed
    # bundled Bubble selected by style="bubble" defaults alone must draw.
    # The probe arm stays explicit; it is a synthetic copy, never the route
    # under test.
    choice = '' if stock_default else ',effect=' + (json.dumps(str(effect)) if effect else '\"\"')
    # Post-cutover Bubble Open duration comes from options.bubble.duration.
    duration_options = f',options={{bubble={{duration={DURATION}}}}}' if stock_default else ''
    active = 'true' if enabled else 'false'
    active_open = 'true' if enabled and opening else 'false'
    configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
              f'open={{enabled={active_open}{choice},effect_duration={DURATION}{duration_options}}},'
              f'close={{enabled=false}},movement={{enabled={active}}},'
              f'move={{{choice[1:] + "," if choice else ""}effect_duration={DURATION}}}}}')
    session.hc('eval', 'hl.config({decoration={blur={enabled=false}}}); '
               'hl.animation({leaf="windowsMove",enabled=false}); hl.animation({leaf="fade",enabled=false})')
    if stock_default:
        for event in ('open', 'move'):
            value = json.loads(session.hc('-j', 'getoption',
                                          f'plugin:hyprimate:window:{event}:effect'))
            require(value.get('str', '') == '', ('stock-default effect path is set', event, value))


def capture_until(session, name, predicate, detail, timeout=8):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline and session.hypr.poll() is None:
        last = counts(session.outer_snap(name))
        if predicate(last):
            return last
    raise RuntimeError((detail, last))


def mirrored_probe(session, probe):
    """Fail-closed mirrored route: the probe must not sample the lower scene."""
    from first_mirror_evidence import DESTINATION, configure_outputs
    configure_outputs(session)
    rows = {row['name']: row for row in json.loads(session.hc('-j', 'monitors', 'all'))}
    source_id = str(rows[session.output]['id'])
    try:
        session.hc('eval', f'hl.monitor({{output={json.dumps(DESTINATION)},mode="1280x960@60",'
                   f'position="1280x0",scale=1,mirror={json.dumps(session.output)}}})')

        def mirrored():
            current = {row['name']: row for row in json.loads(session.hc('-j', 'monitors', 'all'))}
            return current if (DESTINATION in current and
                               str(current[DESTINATION].get('mirrorOf')) == source_id) else None

        evidence.until(mirrored, session.hypr)
        settings(session, probe, opening=False)
        client = session.open(IDENT, image=True)
        time.sleep(.3)
        for i in range(1, 7):
            session.move(client, 180 + i * 3, 160)
            time.sleep(.04)
        last = None
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline and session.hypr.poll() is None:
            last = counts(session.outer_snap('probe-mirrored-move'))
            if last['lower_generation_0'] or last['lower_generation_1']:
                break
            if last['move_marker'] > 50 or last['unavailable_blue'] > 1000:
                break
            time.sleep(.1)
        require(last is not None and session.lookup(IDENT),
                ('mirrored probe owner vanished', last))
        require(last['lower_generation_0'] == 0 and last['lower_generation_1'] == 0,
                ('mirrored route leaked the lower scene into the probe', last))
        session.close(IDENT)
        return dict(counts=last, lower_scene_leaked=False,
                    outcome='denied-blue' if last['unavailable_blue'] > 1000 else
                    ('marker-without-lower-scene' if last['move_marker'] > 50 else 'no-effect-ordinary'),
                    scope='real private mirror edge; no lower-scene sample may reach the package')
    finally:
        if session.hypr.poll() is None:
            session.hc('eval', f'hl.monitor({{output={json.dumps(DESTINATION)},mode="1280x960@60",'
                       'position="1280x0",scale=1,mirror=""})')
            evidence.until(lambda: any(row['name'] == DESTINATION and
                                       row.get('mirrorOf') in ('none', None, '')
                                       for row in json.loads(session.hc('-j', 'monitors', 'all'))),
                           session.hypr)
            require(session.hc('output', 'remove', DESTINATION) == 'ok',
                    'could not remove private mirror destination')
            evidence.until(lambda: all(row['name'] != DESTINATION
                                       for row in json.loads(session.hc('-j', 'monitors', 'all'))),
                           session.hypr)
def align_open_fixture(session):
    # A mapped Open is tiled; give it the same geometry as the floating Move control.
    monitor = session.monitor()
    session.hc('eval', 'hl.config({general={gaps_out={top=160,left=180,'
               f'right={monitor["width"] - 620},bottom={monitor["height"] - 460}' + '}}})')


def run(session, manifest, probe, stock_default=False, native_reference=False):
    settings(session, None, enabled=False, stock_default=stock_default)
    lower_id = IDENT + '-lower'
    session.send('open', lower_id, width=440, height=300, construction='light')
    lower = evidence.until(lambda: session.lookup(lower_id), session.scene)
    session.move(lower, 180, 160)
    time.sleep(.7)
    lower_only = session.outer_snap('lower-only')
    lower_counts = counts(lower_only)
    require(lower_counts['lower_generation_0'] > 30, 'patterned lower window sentinel missing')
    result = {}
    align_open_fixture(session)

    def owner_rule(floating):
        rule = 'float=true,move="180 160"' if floating else 'float=false'
        session.hc('eval', f'hl.window_rule({{name="bubble-backdrop-owner",'
                   f'match={{title="^PaperEvidence-{IDENT}$"}},{rule}}})')

    # Record native and actual package with identical separate lower client. These
    # are diagnostic, not phase-locked claims of visual parity.
    modes = ((('native', None),) if native_reference else
             ((('package-default', None),) if stock_default else
              (('native', None), ('package', manifest))))
    for mode, effect in modes:
        owner_rule(False)
        settings(session, effect, stock_default=(mode == 'package-default'))
        profile(session, 'start')
        client = session.open(IDENT, image=True)
        time.sleep(.2)
        opened = session.outer_snap(mode + '-open')
        session.close(IDENT)
        owner_rule(True)
        settings(session, effect, opening=False, stock_default=(mode == 'package-default'))
        client = session.open(IDENT, image=True)
        time.sleep(.7)
        for i in range(1, 9):
            session.move(client, 180 + i * 8, 160 + i * 3)
            time.sleep(.025)
        moved = session.outer_snap(mode + '-move')
        report = profile(session, 'stop')
        evidence.save(session.out / (mode + '-profile.json'), report)
        route = 'bubble' if mode == 'native' else 'shader'
        require(count_frames(report, 'shared', route) > 1, (mode, 'no effect draws'))
        result[mode] = {'open_differs_from_lower': bool(ImageChops.difference(opened, lower_only).getbbox()),
                        'move_differs_from_lower': bool(ImageChops.difference(moved, lower_only).getbbox()),
                        'shared_draws': count_frames(report, 'shared', route)}
        session.close(IDENT)
        time.sleep(.5)

    owner_rule(False)
    settings(session, probe)
    client = session.open(IDENT, image=True)
    # Tiled Open can be occluded by the floating lower fixture. Record whether
    # the lease is admitted; require Move to sample and displace the lower client.
    public = capture_until(session, 'probe-public-open',
                           lambda c: max(c['open_marker'], c['unavailable_blue']) > 50,
                           'Open did not paint the lower-scene availability probe')
    public['lower_scene_authorized'] = public['open_marker'] > 50
    session.close(IDENT)
    owner_rule(True)
    settings(session, probe, opening=False)
    client = session.open(IDENT, image=True)
    time.sleep(.3)
    # Move the owner in small steps: only portions of the output are damaged by
    # each movement. The sampled lower-client sentinel must survive the redraw.
    for i in range(1, 7):
        session.move(client, 180 + i * 3, 160)
        time.sleep(.04)
    moved = capture_until(session, 'probe-public-move',
                          lambda c: c['move_marker'] > 50 and c['lower_generation_0'] > 20 and
                          c['lower_generation_0_bbox'][0] < lower_counts['lower_generation_0_bbox'][0] - 10,
                          'Move lost the lower client after incremental movement')
    inner = counts(session.capture_inner_once())
    (session.out / 'inner-capture.png').rename(session.out / 'inner-public.png')
    require(inner['move_marker'] > 50, ('synthetic package marker absent from inner output capture', inner))
    session.send('generation', lower_id, generation=1)
    session.move(client, 201, 160)
    repainted = capture_until(session, 'probe-repainted-lower',
                               lambda c: c['move_marker'] > 50 and c['lower_generation_1'] > 20 and
                               c['lower_generation_1_bbox'][0] < lower_counts['lower_generation_0_bbox'][0] - 10,
                               'the changed underlay was not sampled during the next Move')

    selector = 'address:' + lower['address']
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value="1",window=' +
               json.dumps(selector) + '})).ok)')
    require(session.hc('getprop', selector, 'no_screen_share').strip() == 'true', 'lower protection not applied')
    for i in range(1, 7):
        session.move(client, 198 + i * 3, 160)
        time.sleep(.04)
    protected = capture_until(session, 'probe-protected-move',
                              lambda c: c['move_marker'] > 50 and c['unavailable_blue'] > 1000,
                              'protected lower contributor did not deny the package input')
    protected_inner = counts(session.capture_inner_once())
    (session.out / 'inner-capture.png').rename(session.out / 'inner-protected.png')
    require(protected_inner['lower_generation_1'] == 0,
            ('protected lower sentinel visible in output capture', protected_inner))
    session.close(IDENT)
    mirrored = mirrored_probe(session, probe)
    session.close(lower_id)
    result['probe'] = {'public_open': public, 'public_move': moved, 'repainted_lower': repainted,
                       'protected_move': protected, 'protected_inner_output_capture': protected_inner,
                       'mirrored': mirrored,
                       'inner_output_capture': inner,
                       'inner_capture_scope': 'output capture; synthetic effect marker is not capture-excluded',
                       'damage_scope': 'incremental motion plus changed lower window; not an exact damage-area measurement'}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--package', required=True, type=Path,
                        help='built Bubble package directory used only as the synthetic probe source')
    parser.add_argument('--stock-default', '--builtin', action='store_true', dest='stock_default',
                        help='production arm uses the installed bundled Bubble selected by style="bubble" defaults alone')
    parser.add_argument('--native-reference', action='store_true',
                        help='production arm runs the built-in Bubble renderer (requires a pre-cutover --plugin binary)')
    parser.add_argument('--render-node', required=True, type=Path)
    parser.add_argument('--runtime-root', type=Path, default=Path('/tmp'))
    parser.add_argument('--private-net-parent', help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.stock_default and args.native_reference:
        parser.error('--stock-default conflicts with --native-reference')
    display.enter_private_network_namespace(__import__('sys').argv, args.private_net_parent)
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    manifest = args.package.resolve(strict=True)
    probe = probe_package(manifest, out / 'synthetic-probe')
    with display.private_session(out, args.plugin.resolve(strict=True), args.render_node.resolve(strict=True),
                                 args.runtime_root.resolve(strict=True), session_type=BubbleDisplay) as session:
        result = run(session, manifest, probe, args.stock_default, args.native_reference)
    result['scope'] = 'Private stock nested compositor, synthetic lower-scene probe; no scene-fence or final-capture-exclusion guarantee.'
    evidence.save(out / 'observations.json', result)


if __name__ == '__main__':
    main()
