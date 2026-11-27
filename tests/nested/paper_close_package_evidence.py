#!/usr/bin/env python3
"""Record Paper package Close and interrupted handoffs on a private compositor.

The video is lossless, and every decoded frame from the armed recorder through
retirement is checked against the flat control for interrupted cases. Pixel
comparisons are visual/lifecycle evidence, not phase-matched native parity.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time

from PIL import Image, ImageChops, ImageStat

import compute_evidence as evidence
from cube_package_evidence import configure
from paper_worker_evidence import print_fiducial, printed_pixels
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import ORIGIN, SIZE, stable_wallpaper

IDENT = 'paper-close-package'
DURATION = 1400
RESIZED = (520, 356)
MOVE_END = (360, 290)


def diff(a, b):
    return sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3


def select(session, close, opening=False, movement=False, move='', resize=''):
    parameters = json.dumps(json.dumps({'duration_ms': DURATION}))
    configure(session, 'workspace={enabled=false},window={enabled=true,style="paper",'
              f'open={{enabled={str(opening).lower()},effect={json.dumps(str(close) if opening else "")},'
              f'effect_duration={DURATION},effect_parameters={parameters}}},'
              f'close={{enabled={str(bool(close)).lower()},effect={json.dumps(str(close) if close else "")},'
              f'effect_duration={DURATION},effect_parameters={parameters}}},'
              f'movement={{enabled={str(movement).lower()}}},'
              f'move={{effect={json.dumps(str(move))},effect_duration=12000}},'
              f'resize={{effect={json.dumps(str(resize))},effect_duration=12000}}}}')


def resize_client(session, client, size):
    selector = json.dumps('address:' + client['address'])
    session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={size[0]},y={size[1]},'
               f'relative=false,window={selector}}})).ok);'
               f'assert(hl.dispatch(hl.dsp.window.move({{x={ORIGIN[0]},y={ORIGIN[1]},'
               f'relative=false,window={selector}}})).ok)')
    evidence.until(lambda: (current := session.lookup(IDENT)) and
                   tuple(current['size']) == size and tuple(current['at']) == ORIGIN, session.hypr)


def same(session, name, reference):
    def match():
        shot = session.snap(name)
        return shot if not ImageChops.difference(shot, reference).getbbox() else None
    return evidence.until(match, session.hypr)


def run_case(session, close, move, resize, case, fade, recorder):
    label = f'{case}-fade-{int(fade)}'
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               f'hl.animation({{leaf="fade",enabled={str(fade).lower()},speed=20,bezier="liquidLinear"}}); '
               'hl.config({decoration={blur={enabled=false}}})')
    select(session, '')
    background = stable_wallpaper(session)
    client = session.open(IDENT, image=True)
    require(tuple(client['at']) == ORIGIN and tuple(client['size']) == SIZE,
            (label, 'unexpected initial geometry', client))
    time.sleep(.7)
    final_at = MOVE_END if case == 'move' else ORIGIN
    final_size = RESIZED if case == 'resize' else SIZE
    if case == 'move':
        session.move(client, *MOVE_END)
    elif case == 'resize':
        resize_client(session, client, RESIZED)
    time.sleep(.7)
    flat = session.snap(label + '-flat')
    print_fiducial(flat, (*final_at, *final_size))
    if case == 'open':
        session.close(IDENT)
        same(session, label + '-flat-erased', background)
        select(session, close, opening=True)
        session.hc('hyprimate:profile', 'start')
        client = session.open(IDENT, image=True)
        crop = (ORIGIN[0]-32, ORIGIN[1]-32, ORIGIN[0]+SIZE[0]+32, ORIGIN[1]+SIZE[1]+32)
        def visible_open():
            shot = session.snap(label + '-open-probe')
            report = profile(session, 'report')
            return shot if (sum(count_frames(report, op, 'shader') for op in ('open', 'shared')) > 2 and
                            diff(shot.crop(crop), flat.crop(crop)) > .5 and
                            diff(shot.crop(crop), background.crop(crop)) > .5) else None
        before = evidence.until(visible_open, session.hypr)
    else:
        if case == 'move':
            session.move(client, *ORIGIN)
        elif case == 'resize':
            resize_client(session, client, SIZE)
        time.sleep(.65)
        select(session, close, movement=case in ('move', 'resize'),
               move=move if case == 'move' else '', resize=resize if case == 'resize' else '')
        session.hc('hyprimate:profile', 'start')
        if case == 'move':
            for step in range(1, 15):
                session.move(client, *(round(a+(b-a)*step/14) for a, b in zip(ORIGIN, MOVE_END)))
                time.sleep(.035)
        elif case == 'resize':
            for step in range(1, 9):
                resize_client(session, client, tuple(round(a+(b-a)*step/8) for a, b in zip(SIZE, RESIZED)))
                time.sleep(.04)
        before = session.snap(label + '-before')
    crop = (final_at[0]-32, final_at[1]-32, final_at[0]+final_size[0]+32, final_at[1]+final_size[1]+32)
    if case != 'fresh':
        require(diff(before.crop(crop), flat.crop(crop)) > .5,
                (label, 'preceding event had no visible non-flat pose'))
    video = session.out / (label + '.mkv')
    with (session.out / (label + '-recorder.log')).open('wb') as log:
        process = subprocess.Popen([recorder, '-y', '-D', '-o', session.output, '-c', 'libx264rgb',
                                    '-p', 'crf=0', '-p', 'preset=ultrafast', '-p', 'threads=2',
                                    '-f', str(video)], env=session.env, stdout=log, stderr=subprocess.STDOUT,
                                   start_new_session=True)
        try:
            if case == 'move':
                for step in range(12):
                    offset = round(12 * (11 - step) / 11)
                    session.move(client, MOVE_END[0] - offset, MOVE_END[1])
                    time.sleep(.05)
            elif case == 'resize':
                for step in range(12):
                    extra = round(12 * (11 - step) / 11)
                    resize_client(session, client, (RESIZED[0] - extra, RESIZED[1]))
                    time.sleep(.05)
            else:
                time.sleep(.6)
            require(process.poll() is None, (label, 'recorder failed to start'))
            started = time.monotonic()
            session.close(IDENT)
            time.sleep(.35)
            during = session.snap(label + '-close')
            require(printed_pixels(during, (*final_at, *final_size)) > 1000,
                    (label, 'printed source missing during Close'))
            time.sleep(max(0, started + 3.5 - time.monotonic()))
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGINT)
            process.wait(timeout=20)
    require(process.returncode == 0, (label, 'recorder failed', process.returncode))
    same(session, label + '-wallpaper', background)
    report = profile(session, 'stop')
    evidence.save(session.out / (label + '-profile.json'), report)
    draws = count_frames(report, 'close', 'shader')
    require(draws > 2 and not count_frames(report, 'close', 'paper'), (label, 'Close not owned', report))
    require(diff(during.crop(crop), background.crop(crop)) > .5 and
            diff(during.crop(crop), flat.crop(crop)) > .5, (label, 'Close is not visibly folded'))
    frames = session.out / (label + '-frames')
    frames.mkdir()
    width, height = crop[2]-crop[0], crop[3]-crop[1]
    subprocess.run(['ffmpeg', '-v', 'error', '-i', str(video), '-vf',
                    f'crop={width}:{height}:{crop[0]}:{crop[1]}', '-fps_mode', 'passthrough',
                    str(frames / '%05d.png')], check=True, timeout=60)
    paths = sorted(frames.glob('*.png'))
    require(len(paths) > 10, (label, 'too few recorded frames', len(paths)))
    flat_crop, bg_crop = flat.crop(crop), background.crop(crop)
    flat_frames = []
    if case != 'fresh':
        # The first 0.6 s are already an active bent pose; all later frames
        # must stay bent until the source has completely disappeared.
        for path in paths:
            with Image.open(path) as image:
                shot = image.convert('RGB')
            if diff(shot, bg_crop) > .5 and diff(shot, flat_crop) < .1:
                flat_frames.append(path.name)
        require(not flat_frames, (label, 'flat intermediate recorded', flat_frames))
    return dict(case=case, fade=fade, close_draws=draws, decoded_frames=len(paths),
                flat_intermediate_frames=flat_frames, printed_source_seen=True,
                final_wallpaper_exact=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--move-manifest', required=True)
    parser.add_argument('--resize-manifest', required=True)
    args = parser.parse_args()
    require(args.render_node.is_char_device(), 'render node must be a character device')
    recorder = shutil.which('wf-recorder') or str(Path(__file__).resolve().parents[2] /
                                                  '.project-manager/tools/usr/bin/wf-recorder')
    require(Path(recorder).is_file(), 'wf-recorder is required')
    def verify(session):
        observations = [run_case(session, args.manifest, args.move_manifest, args.resize_manifest,
                                 case, fade, recorder)
                        for fade in (False, True) for case in ('fresh', 'open', 'move', 'resize')]
        return dict(observations=observations, version=json.loads(session.hc('-j', 'version')),
                    scope='Private NVIDIA compositor; 60 Hz lossless screencopy; not phase-matched parity.')
    result = evidence.session_run(args.output.resolve(), args.plugin.resolve(strict=True),
                                  args.render_node.resolve(strict=True), 'native', verify)
    log = (args.output / 'private-hyprland.log').read_text(errors='replace')
    require('using native fallback' not in log, 'unexpected native fallback in private compositor')
    evidence.save(args.output / 'observations.json', result)
    print(f'Paper Close package evidence written to {args.output}')


if __name__ == '__main__':
    main()
