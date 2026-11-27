#!/usr/bin/env python3
"""Exercise isolated window Open/Close ownership and exact native handoff."""
import argparse
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure, difference
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import ORIGIN, SIZE, stable_wallpaper

IDENT = 'window-open-lifecycle'
DURATION_MS = 1400


def verify(session, manifest, style):
    def select(mode):
        package = json.dumps(str(manifest)) if mode == 'package' else '""'
        opening = 'false' if mode == 'flat' else 'true'
        configure(session, f'workspace={{enabled=false}},window={{enabled=true,style="{style}",'
                  f'open={{enabled={opening},effect={package},effect_duration={DURATION_MS},'
                  f'options={{{style}={{duration={DURATION_MS}}}}}}},close={{enabled=false}},'
                  'movement={enabled=false}}')
        session.hc('eval', 'hl.config({decoration={blur={enabled=false}}})')

    def wait_same(name, image):
        def match():
            current = session.snap(name)
            return current if not ImageChops.difference(image, current).getbbox() else None
        return evidence.until(match, session.hypr)

    select('flat')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    background = stable_wallpaper(session)
    left, top = ORIGIN
    size = (left, top, left + SIZE[0], top + SIZE[1])
    session.open(IDENT, image=True)
    # A mapped client can still be in the compositor's opening placement.
    # Take the flat reference only after that native placement has settled.
    time.sleep(.65)

    def source_difference(a, b):
        return difference(a.crop(size), b.crop(size))

    def settled_print():
        current = session.snap('native-flat')
        return current if source_difference(current, background) > 10 else None

    flat = evidence.until(settled_print, session.hypr)
    session.close(IDENT)
    wait_same('baseline-after-unmap', background)

    def open_client(ident, route):
        client = session.open(ident, image=True)
        require((tuple(client['at']), tuple(client['size'])) == (ORIGIN, SIZE),
                (route, 'unexpected source geometry', client))
        return client

    for mode in ('native', 'package'):
        select(mode)
        route = 'shader' if mode == 'package' else style
        log_offset = session.instance_log.stat().st_size
        session.hc('hyprimate:profile', 'start')
        start = time.monotonic()
        open_client(IDENT, mode)
        metrics = []
        for index, offset in enumerate((.16, .38, .62, .86, 1.12), 1):
            time.sleep(max(0, start + offset - time.monotonic()))
            shot = session.snap(f'{mode}-open-{index}')
            metrics.append(dict(vs_source=source_difference(shot, flat),
                                vs_wallpaper=source_difference(shot, background)))
        time.sleep(max(0, start + 2.6 - time.monotonic()))
        wait_same(mode + '-settled', flat)
        report = profile(session, 'stop')
        evidence.save(session.out / f'{mode}-profile.json', report)
        owning = sum(count_frames(report, kind, route) for kind in ('open', 'shared'))
        require(owning > 10 and any(row['vs_source'] > 4 and row['vs_wallpaper'] > 4
                                    for row in metrics), (mode, 'missing visual Open ownership', owning, metrics))
        if mode == 'package':
            with session.instance_log.open() as stream:
                stream.seek(log_offset)
                fallback = [line.strip() for line in stream if 'using native fallback' in line]
            require(not fallback, ('unexpected package fallback', fallback))
            require(not sum(count_frames(report, kind, style) for kind in ('open', 'shared')),
                    'native Open substituted under the package')
        session.close(IDENT)
        wait_same(mode + '-erased', background)
        evidence.save(session.out / f'{mode}.json', dict(owning_draws=owning, metrics=metrics,
                                                        exact_settle_and_erase=True))

    session.hc('hyprimate:profile', 'start')
    protected = open_client('protected', 'protected')
    require(session.hc('getprop', 'address:' + protected['address'], 'no_screen_share') == 'true',
            'protected control is not protected')
    time.sleep(.5)
    denied = profile(session, 'stop')
    require(not sum(count_frames(denied, kind, 'shader') for kind in ('open', 'shared')),
            'the package presented a protected window')
    session.close('protected')
    wait_same('protected-erased', background)

    session.hc('hyprimate:profile', 'start')
    open_client(IDENT, 'unload')
    evidence.until(lambda: sum(count_frames(profile(session, 'report'), kind, 'shader')
                               for kind in ('open', 'shared')) > 2, session.hypr)
    interrupted = session.snap('before-unload')
    require(source_difference(interrupted, flat) > 4, 'unload did not interrupt a visibly active Open')
    session.unload_plugin()
    wait_same('unloaded-native', flat)
    session.close(IDENT)
    wait_same('unloaded-erased', background)
    return dict(style=style, manifest=str(manifest), protected_shader_draws=0,
                active_unload_exact_handoff=True, version=json.loads(session.hc('-j', 'version')))


def verify_close(session, manifest, style):
    def select(case):
        opened = case == 'retained-open'
        params = {}
        if style == 'burn':
            direction = {'fresh-curl': 0, 'fresh-consume': 2, 'retained-open': 3, 'protected': 0}[case]
            params = {'consume': int(case == 'fresh-consume'), 'debris_direction': direction}
        effect = json.dumps(str(manifest))
        opening_effect = effect if opened else '""'
        configure(session, f'workspace={{enabled=false}},window={{enabled=true,style="{style}",'
                  f'open={{enabled={str(opened).lower()},effect={opening_effect},effect_duration={DURATION_MS}}},'
                  f'close={{enabled=true,effect={effect},effect_parameters={json.dumps(json.dumps(params))},'
                  f'effect_duration={DURATION_MS}}},movement={{enabled=false}}}}')

    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false}); '
               'hl.config({decoration={blur={enabled=false}}})')
    background = stable_wallpaper(session)
    observations = {}
    cases = ('fresh-curl', 'fresh-consume', 'retained-open') if style == 'burn' else ('fresh',)
    for case in (*cases, 'protected'):
        ident = 'protected' if case == 'protected' else IDENT
        select(case)
        session.hc('hyprimate:profile', 'start')
        client = session.open(ident, image=True)
        require((tuple(client['at']), tuple(client['size'])) == (ORIGIN, SIZE),
                (case, 'unexpected source geometry', client))
        if case == 'protected':
            require(session.hc('getprop', 'address:' + client['address'], 'no_screen_share') == 'true',
                    'protected Close fixture was not protected')
        time.sleep(.48 if case == 'retained-open' else .65)
        before = session.snap(f'{case}-before')
        prior = profile(session, 'report')
        if case == 'retained-open':
            require(sum(count_frames(prior, op, 'shader') for op in ('open', 'shared')) > 4,
                    'Close did not interrupt an active package Open')
        started = time.monotonic()
        session.close(ident)
        require(session.lookup(ident) is None, (case, 'client remained mapped'))
        moving = []
        for index, offset in enumerate((.16, .34, .62, .96)):
            time.sleep(max(0, started + offset - time.monotonic()))
            shot = session.snap(f'{case}-{index}')
            moving.append((difference(shot, background), difference(shot, before)))
        time.sleep(max(0, started + 2.8 - time.monotonic()))

        def erased():
            shot = session.snap(f'{case}-erased')
            return shot if not ImageChops.difference(shot, background).getbbox() else None

        evidence.until(erased, session.hypr)
        report = profile(session, 'stop')
        evidence.save(session.out / f'{case}-profile.json', report)
        draws = count_frames(report, 'close', 'shader')
        if case == 'protected':
            require(draws == 0, ('protected Close drew a package pose', draws))
        else:
            require(draws > 10 and not count_frames(report, 'close', style) and
                    any(min(pair) > .25 for pair in moving),
                    (case, 'missing visible owning Close', draws, moving))
        observations[case] = dict(draws=draws, differences=moving, exact_final_erase=True)
    return dict(style=style, observations=observations, manifest=str(manifest),
                version=json.loads(session.hc('-j', 'version')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--manifest', required=True, help='Manifest path or installed bundled selector')
    parser.add_argument('--style', required=True, choices=('burn', 'construction'))
    parser.add_argument('--close', action='store_true', help='Exercise isolated fixed Close acquisition')
    args = parser.parse_args()
    if not args.render_node.is_char_device():
        parser.error('expected a DRM render node')
    manifest = args.manifest if args.manifest.startswith('bundled:') else Path(args.manifest).resolve(strict=True)
    check = (lambda session: verify_close(session, manifest, args.style)) if args.close else (
        lambda session: verify(session, manifest, args.style))
    result = evidence.session_run(args.output.resolve(), args.plugin.resolve(strict=True),
                                  args.render_node.resolve(strict=True), 'native',
                                  check)
    if args.close:
        # Log delivery may lag quiet output; check it after compositor cleanup.
        log = (args.output / 'private-hyprland.log').read_text(errors='replace')
        copies = log.count('shader close source copies=1 ')
        expected = sum(case['draws'] > 0 for case in result['observations'].values())
        require(copies == expected and 'using native fallback' not in log,
                ('expected one isolated crop for every owning Close', copies, expected))
        result['authorized_source_copies'] = copies
    evidence.save(args.output / 'observations.json', result)
    print(f'{args.style} live lifecycle evidence written to {args.output}')


if __name__ == '__main__':
    main()
