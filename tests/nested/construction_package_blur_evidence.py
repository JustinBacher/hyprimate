#!/usr/bin/env python3
"""Witness packaged Construction lifecycle ownership with blur on a private output.

This checks actual event ownership, bounded visible changes, no fallback and exact
endpoint erasure. It is not phase-matched pixel parity or a dynamic pre-blur proof.
"""
import argparse
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

IDENT = 'construction-package-blur'
SIZE = (440, 300)
ORIGIN = (96, 96)
TRANSPORT = {'crew_carry': 1, 'crane': 2, 'piece_by_piece': 3}


def verify(session, manifest, transport):
    session.hc('eval', 'hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,'
               'rounding=22,shadow={enabled=false},blur={enabled=true,size=3,passes=2}}})')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    session.hc('eval', 'hl.window_rule({name="construction-package-blur",'
               'match={title="^PaperEvidence-construction-package-blur$"},'
               'float=true,move="96 96",no_blur=false,no_screen_share=false})')
    choice = json.dumps(str(manifest))
    parameters = json.dumps({'transport': TRANSPORT[transport]}, separators=(',', ':'))
    selection = 'effect=' + choice + ',effect_parameters=' + json.dumps(parameters)
    session.hc('eval', 'hl.config({plugin={hyprimate={workspace={enabled=false},window={'
               'enabled=true,style="construction",movement={enabled=true},'
               'open={enabled=true,' + selection + ',effect_duration=1400},'
               'close={enabled=true,' + selection + ',effect_duration=1400},'
               'move={' + selection + ',effect_duration=10000},'
               'resize={' + selection + ',effect_duration=10000}}}}})')
    require(not session.hc('configerrors').strip(), 'Construction blur settings rejected')
    for key, expected in [('decoration:blur:enabled', True),
                          ('plugin:hyprimate:window:open:effect', str(manifest)),
                          ('plugin:hyprimate:window:close:effect', str(manifest)),
                          ('plugin:hyprimate:window:move:effect', str(manifest)),
                          ('plugin:hyprimate:window:resize:effect', str(manifest))]:
        value = json.loads(session.hc('-j', 'getoption', key))
        actual = value.get('str') if isinstance(expected, str) else value.get('bool', value.get('int'))
        require(actual == expected, ('setting not applied', key, value))
    for event in ('open', 'close', 'move', 'resize'):
        key = f'plugin:hyprimate:window:{event}:effect_parameters'
        value = session.hc('getoption', key)
        require(f'str: {parameters}' in value.splitlines(), ('transport not applied', event, value))
    for key in ('decoration:active_opacity', 'decoration:inactive_opacity'):
        value = json.loads(session.hc('-j', 'getoption', key))
        require(abs(value.get('float', -1) - .82) < 1e-5, ('opacity not applied', key, value))
    background = stable_wallpaper(session)
    start_offset = session.instance_log.stat().st_size
    counts = {}
    def finish(label):
        report = profile(session, 'stop')
        evidence.save(session.out / (label + '-profile.json'), report)
        counts[label] = sum(count_frames(report, operation, 'shader')
                            for operation in (('close',) if label == 'close' else ('shared', label)))
        require(counts[label] > 0, (label, 'missing owning package draw', report))
        require(not sum(count_frames(report, operation, 'construction')
                        for operation in (('close',) if label == 'close' else ('shared', label))),
                (label, 'native Construction substituted for package', report))
    session.hc('hyprimate:profile', 'start')
    item = session.open(IDENT, image=True)
    require(tuple(item['at']) == ORIGIN and tuple(item['size']) == SIZE, ('unexpected initial geometry', item))
    evidence.until(lambda: count_frames(profile(session, 'report'), 'shared', 'shader') > 0, session.hypr)
    opening = session.snap('open-active')
    require(ImageChops.difference(opening, background).getbbox(), 'blurred Open has no visible pixels')
    time.sleep(1.8)
    session.snap('open-settled')
    finish('open')
    observed = {}
    for label, target in [('move', (180, 146)), ('resize', (500, 340))]:
        session.hc('hyprimate:profile', 'start')
        if label == 'move':
            for i in range(1, 9):
                session.move(item, ORIGIN[0] + (target[0] - ORIGIN[0]) * i // 8,
                             ORIGIN[1] + (target[1] - ORIGIN[1]) * i // 8)
                time.sleep(.045)
        else:
            for i in range(1, 9):
                x = SIZE[0] + (target[0] - SIZE[0]) * i // 8
                y = SIZE[1] + (target[1] - SIZE[1]) * i // 8
                session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={x},y={y},'
                           f'relative=false,window="address:{item["address"]}"}})).ok)')
                time.sleep(.045)
        shot = session.snap(label + '-active')
        bounds = ImageChops.difference(shot, background).getbbox()
        require(bounds and 0 <= bounds[0] < bounds[2] <= 1280 and 0 <= bounds[1] < bounds[3] <= 960,
                (label, 'missing or invalid output bounds', bounds))
        observed[label] = {'active_bounds': bounds}
        time.sleep(1.4)
        finish(label)
    session.hc('hyprimate:profile', 'start')
    session.close(IDENT)
    time.sleep(.35)
    close = session.snap('close-active')
    bounds = ImageChops.difference(close, background).getbbox()
    require(bounds, 'blurred Close has no visible pixels')
    def erased():
        return not ImageChops.difference(session.snap('closed'), background).getbbox()
    evidence.until(erased, session.hypr)
    finish('close')
    with session.instance_log.open() as stream:
        stream.seek(start_offset)
        logs = stream.read()
    require('using native fallback' not in logs, 'unexpected package fallback')
    return dict(manifest=str(manifest), transport=transport, counts=counts, move_resize=observed,
                close_active_bounds=bounds, exact_background_erase=True,
                blur_enabled=True, opacity=.82, rounding=22,
                version=json.loads(session.hc('-j', 'version')),
                limitations=['Configuration establishes blur preconditions, not a matte hook receipt.',
                             'No phase-matched blur or dynamic pre-blur alpha comparison.'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--transport', choices=tuple(TRANSPORT), default='crew_carry')
    args = parser.parse_args()
    require(args.render_node.is_char_device(), 'expected DRM render node')
    manifest = args.manifest.resolve(strict=True)
    result = evidence.session_run(args.output.resolve(), args.plugin.resolve(strict=True),
                                  args.render_node.resolve(strict=True), 'native',
                                  lambda session: verify(session, manifest, args.transport), compute=False)
    evidence.save(args.output / 'observations.json', result)
    print(f'Construction blur evidence written to {args.output}')


if __name__ == '__main__':
    main()
