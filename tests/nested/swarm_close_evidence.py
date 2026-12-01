#!/usr/bin/env python3
"""Exercise fresh and interrupted Swarm Close in a private compositor."""
import argparse
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_open_evidence import (SIZE, SWARM_OPTIONS, changed_pixels_outside,
                                 fixture_geometry, open_fixture, stable_wallpaper)


DURATION_MS = 1400
IDENT = 'swarm-close-reference'


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def configure_events(session, manifest, prior):
    settings = ('workspace={enabled=false},window={enabled=true,style="swarm",'
                'options={swarm={sprite="spider",count=250,speed=1400,stagger=0.6,cohesion=0.5,'
                'separation=0.5,agility=0.5,settling=0.5,wander=0.5,variation=0.5}},'
                f'movement={{enabled={str(prior in ("move", "open-move")).lower()}}},')
    params = json.dumps(json.dumps(SWARM_OPTIONS))

    def select(enabled):
        path = json.dumps(str(manifest)) if enabled and manifest else '""'
        return f'effect={path},effect_duration={DURATION_MS},effect_parameters={params}'

    opening = str(prior in ('open', 'open-move')).lower()
    options = 'options={swarm={duration=' + str(DURATION_MS) + '}}'
    configure(session, settings +
              f'open={{enabled={opening},{options},{select(prior in ("open", "open-move"))}}},'
              f'close={{enabled=true,{options},{select(True)}}},'
              f'move={{{select(prior in ("move", "open-move"))}}},resize={{effect=""}}' + '}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')


def count_frames(report, operation, route):
    return sum(row['drawn_frames'] for row in report.get('styles', [])
               if row['domain'] == 'window' and row['style'] == route and
               row['operation'] == operation)


def profile(session, command):
    result = session.hc('hyprimate:profile', command)
    return result if command == 'start' else json.loads(result)


def verify(session, manifest, scale, size=SIZE, output_size=None):
    monitor, home = fixture_geometry(session, scale, size, (IDENT, 'protected'), output_size)
    padding = 2
    physical = lambda value: round(value * scale)
    background = stable_wallpaper(session)
    require(background.size == (monitor['width'], monitor['height']),
            ('expected physical screenshot dimensions', background.size, monitor))
    cases = ('fresh', 'open', 'open-move', 'move', 'protected') if manifest else ('fresh', 'open', 'open-move', 'move')
    modes = [('native', None)] + ([('package', manifest)] if manifest else [])
    observations = {}
    for mode, package in modes:
        route = 'shader' if package else 'swarm'
        for case in cases:
            if case == 'protected' and not package:
                continue
            prefix = f'{mode}-{case}'
            ident = 'protected' if case == 'protected' else IDENT
            configure_events(session, package, case)
            log_start = session.instance_log.stat().st_size
            session.hc('hyprimate:profile', 'start')
            before_open = time.monotonic()
            client = open_fixture(session, ident, size)
            require(tuple(client['at']) == home and tuple(client['size']) == size,
                    (prefix, 'unexpected client geometry', client))
            if case == 'protected':
                require(session.hc('getprop', 'address:' + client['address'], 'no_screen_share') == 'true',
                        'protected Close control did not carry native protection')
            open_draws_before_move = 0
            if case in ('move', 'open-move'):
                delay = .3 if case == 'open-move' else .6
                time.sleep(max(0, before_open + delay - time.monotonic()))
                if case == 'open-move':
                    before_move_report = profile(session, 'report')
                    open_draws_before_move = sum(count_frames(before_move_report, op, route)
                                                 for op in ('open', 'shared'))
                for index in range(1, 11):
                    x, y = home[0] + 24 * index, home[1] + 12 * index
                    require(all(value * scale == round(value * scale) for value in (x - padding, y - padding)),
                            (prefix, 'Move step is not device aligned', x, y))
                    session.move(client, x, y)
                    time.sleep(.022)
                moved = session.lookup(ident)
                require(moved and moved['at'] == [home[0] + 240, home[1] + 120],
                        (prefix, 'translation did not reach fixture target', moved))
                origin = tuple(moved['at'])
            else:
                origin = home
                delay = .56 if case == 'open' else .65
                time.sleep(max(0, before_open + delay - time.monotonic()))
            source_box = tuple(physical(value) for value in
                               (origin[0] - padding, origin[1] - padding,
                                origin[0] + size[0] + padding, origin[1] + size[1] + padding))
            capture_edges = (origin[0] - padding, origin[1] - padding,
                             origin[0] + size[0] + padding, origin[1] + size[1] + padding)
            require(all(value * scale == round(value * scale) for value in capture_edges),
                    (prefix, 'source region is not device aligned', origin, size, scale))
            prior_draws = 0
            if case in ('open', 'open-move', 'move'):
                prior = session.snap(prefix + '-before-close')
                outside = changed_pixels_outside(prior, background, source_box)
                prior_report = profile(session, 'report')
                operations = ('open', 'shared') if case == 'open-move' else ('open', 'move', 'shared')
                prior_draws = sum(count_frames(prior_report, op, route) for op in operations)
                if case == 'open-move':
                    require(prior_draws > open_draws_before_move,
                            (prefix, 'no selected Open/shared draws during movement',
                             open_draws_before_move, prior_draws))
                require(outside > 10 and prior_draws > 0,
                        (prefix, 'no active mapped Swarm before interruption', outside, prior_draws))

            started = time.monotonic()
            session.close(ident)
            require(not session.lookup(ident), (prefix, 'client still mapped after Close'))
            outside = []
            for index, offset in enumerate((.12, .30, .55, .81, 1.08), 1):
                time.sleep(max(0, started + offset - time.monotonic()))
                frame = session.snap(f'{prefix}-close-{index:02d}')
                outside.append(changed_pixels_outside(frame, background, source_box))
            # An invisible last pose can match the wallpaper before the owner
            # has completed. Do not attribute its final draws to the next case.
            time.sleep(max(0, started + DURATION_MS / 1000 + .3 - time.monotonic()))

            def clean_output():
                current = session.snap(prefix + '-settled')
                return current if not ImageChops.difference(current, background).getbbox() else None

            evidence.until(clean_output, session.hypr)
            report = profile(session, 'stop')
            drawn = count_frames(report, 'close', route)
            evidence.save(session.out / f'{prefix}-profile.json', report)
            if case == 'protected':
                require(drawn == 0, (prefix, 'protected retained source was drawn by package', drawn))
            else:
                require(drawn > 4 and max(outside) > 10,
                        (prefix, 'no visible dispersal outside the removed window', drawn, outside))
                other = 'swarm' if package else 'shader'
                require(count_frames(report, 'close', other) == 0,
                        (prefix, 'unexpected renderer substitution', report))
            with session.instance_log.open() as stream:
                stream.seek(log_start)
                case_log = stream.readlines()
            fallback = [line.rstrip() for line in case_log if 'using native fallback' in line]
            if case == 'protected':
                require(not any('shader close source copies=' in line for line in case_log),
                        'protected Close acquired a retained source')
            if case != 'protected':
                require(not fallback, (prefix, 'unexpected fallback', fallback))
            observations[prefix] = dict(prior_draws=prior_draws, close_draws=drawn,
                                        outside_pixels=outside, exact_final_erase=True,
                                        fallback_lines=fallback, source_box=source_box)
    return dict(observations=observations, output=monitor, version=json.loads(session.hc('-j', 'version')),
                scope='Private lifecycle and visual footprint; seeds and phases not matched.')
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--package', type=Path, help='Staged Swarm package; omit for a native control')
    parser.add_argument('--scale', type=float, choices=(.75, 1, 1.25, 1.5), default=1)
    parser.add_argument('--size', type=int, nargs=2, metavar=('W', 'H'), default=SIZE)
    parser.add_argument('--output-size', type=int, nargs=2, metavar=('W', 'H'),
                        help='physical output mode supported by the private backend')
    parser.add_argument('--es30', action='store_true')
    args = parser.parse_args()
    if min(args.size) <= 0:
        parser.error('size must be positive')
    if args.output_size and min(args.output_size) <= 0:
        parser.error('output size must be positive')
    plugin = args.plugin.resolve(strict=True)
    node = args.render_node.resolve(strict=True)
    manifest = args.package.resolve(strict=True) if args.package else None
    require(node.is_char_device(), 'render-node must be an actual DRM character device')
    result = evidence.session_run(args.output.resolve(), plugin, node, 'native',
                                  lambda session: verify(session, manifest, args.scale,
                                                         tuple(args.size), args.output_size),
                                  es30=args.es30)
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    if manifest:
        result['package_sha256'] = evidence.construction.digest(manifest)
    evidence.save(args.output / 'observations.json', result)
    print(f'Swarm Close evidence written to {args.output}', flush=True)


if __name__ == '__main__':
    main()


