#!/usr/bin/env python3
"""Capture private Cloth worker ownership and exact drawn-pose Close handoffs.

Records lossless VFR video with screencopy-ready monotonic timestamps. It fails
closed when a worker receipt cannot be paired with an unambiguous captured
frame. It never connects to the user's compositor or desktop session.
"""
import argparse
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import time

from PIL import Image, ImageChops, ImageStat

import compute_evidence as evidence
import construction_evidence as construction
from cube_package_evidence import configure
from paper_worker_evidence import print_fiducial, printed_pixels
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import ORIGIN, SIZE, stable_wallpaper

IDENT = 'cloth-transition-package'
DURATION = 1400
MOVE_END = (360, 290)
RESIZED = (520, 356)
RESIZE_AT = (ORIGIN[0] - 40, ORIGIN[1] - 28)
MARKER = re.compile(r'\[hyprimate\] window worker marker id=(\d+) event=(\w+) serial=(\d+) '
                    r'tick=(\d+) monitor=(\d+) handle=(\d+):(\d+) revision=(\d+) mono_ns=(\d+)')
HANDOFF = re.compile(r'\[hyprimate\] window worker handoff event=(\w+) serial=(\d+) mono_ns=(\d+)')
MARKER_BOX = (4, 4, 44, 28)


def distance(a, b):
    return sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3


def select(session, transition='', opening=False, movement=False, move='', resize=''):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="cloth",'
              f'open={{enabled={str(opening).lower()},effect={json.dumps(str(transition) if opening else "")},'
              f'effect_duration={DURATION}}},'
              f'close={{enabled={str(bool(transition)).lower()},effect={json.dumps(str(transition))},'
              f'effect_duration={DURATION}}},'
              f'movement={{enabled={str(movement).lower()}}},'
              f'move={{effect={json.dumps(str(move))},effect_duration=12000}},'
              f'resize={{effect={json.dumps(str(resize))},effect_duration=12000}}}}')


def geometry(session, client, location, size):
    selector = json.dumps('address:' + client['address'])
    session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={size[0]},y={size[1]},'
               f'relative=false,window={selector}}})).ok);'
               f'assert(hl.dispatch(hl.dsp.window.move({{x={location[0]},y={location[1]},'
               f'relative=false,window={selector}}})).ok)')
    evidence.until(lambda: (item := session.lookup(IDENT)) and tuple(item['size']) == size and
                   tuple(item['at']) == location, session.hypr)


def picture_difference(a, b):
    delta = ImageChops.difference(a.convert('RGB'), b.convert('RGB'))
    # Only the private-build receipt tag is excluded; all compositor pixels
    # outside this fixed rectangle must match byte-for-byte.
    delta.paste((0, 0, 0), MARKER_BOX)
    return delta.getbbox()


def same(session, label, reference):
    def match():
        shot = session.snap(label)
        return shot if picture_difference(shot, reference) is None else None
    return evidence.until(match, session.hypr)


def marker_id(image):
    image = image.convert('RGB')
    if max(image.getpixel((5, 5))) > 16:
        return None
    value = 0
    for bit in range(32):
        rgb = image.getpixel((10 + 4 * (bit % 8), 10 + 4 * (bit // 8)))
        if min(rgb) >= 239:
            value |= 1 << bit
        elif max(rgb) > 16:
            return None
    return value or None


def start_recorder(session, folder, recorder):
    process = session.start(folder / 'recorder.log', [recorder, '-y', '-D', '-o', session.output,
        '-c', 'libx264rgb', '-p', 'crf=0', '-p', 'preset=ultrafast', '-p', 'threads=2',
        '-f', folder / 'output.mkv'], extra={'WAYLAND_DEBUG': 'client'})
    evidence.until(lambda: construction.READY.search((folder / 'recorder.log').read_text(errors='replace')),
                   process)
    return process


def run_case(session, transition, move, resize, case, fade, recorder):
    label = f'{case}-fade-{int(fade)}'
    folder = session.out / label
    folder.mkdir()
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               f'hl.animation({{leaf="fade",enabled={str(fade).lower()},speed=20,bezier="liquidLinear"}}); '
               'hl.config({decoration={blur={enabled=false}}})')
    select(session)
    background = stable_wallpaper(session)
    client = session.open(IDENT, image=True)
    require(tuple(client['at']) == ORIGIN and tuple(client['size']) == SIZE,
            (label, 'unexpected initial geometry', client))
    time.sleep(.7)
    final_at = MOVE_END if case == 'move' else RESIZE_AT if case == 'resize' else ORIGIN
    final_size = RESIZED if case == 'resize' else SIZE
    if case in ('move', 'resize'):
        geometry(session, client, final_at, final_size)
    time.sleep(.7)
    flat = session.snap(label + '-flat')
    print_fiducial(flat, (*final_at, *final_size))
    recording = None
    if case == 'open':
        session.close(IDENT)
        same(session, label + '-flat-erased', background)
        select(session, transition, opening=True)
        session.hc('hyprimate:profile', 'start')
        recording = start_recorder(session, folder, recorder)
        open_start_ns = time.monotonic_ns()
        client = session.open(IDENT, image=True)
        crop = (ORIGIN[0] - 32, ORIGIN[1] - 32, ORIGIN[0] + SIZE[0] + 32, ORIGIN[1] + SIZE[1] + 32)
        def visible_open():
            shot = session.snap(label + '-open-probe')
            trace = (session.out / 'hyprland.log').read_text(errors='replace')
            mapped = sum(match[2] == 'open' and int(match[9]) >= open_start_ns for match in MARKER.finditer(trace))
            return shot if (mapped > 2 and
                            distance(shot.crop(crop), flat.crop(crop)) > .5 and
                            distance(shot.crop(crop), background.crop(crop)) > .5) else None
        evidence.until(visible_open, session.hypr)
    else:
        if case in ('move', 'resize'):
            geometry(session, client, ORIGIN, SIZE)
            time.sleep(.65)
        select(session, transition, movement=case in ('move', 'resize'),
               move=move if case == 'move' else '', resize=resize if case == 'resize' else '')
        session.hc('hyprimate:profile', 'start')
        if case == 'move':
            for step in range(1, 15):
                session.move(client, *(round(a + (b - a) * step / 14) for a, b in zip(ORIGIN, MOVE_END)))
                time.sleep(.035)
        elif case == 'resize':
            for step in range(1, 9):
                location = tuple(round(a + (b - a) * step / 8) for a, b in zip(ORIGIN, RESIZE_AT))
                size = tuple(round(a + (b - a) * step / 8) for a, b in zip(SIZE, RESIZED))
                geometry(session, client, location, size)
                time.sleep(.04)
    before = session.snap(label + '-before')
    crop = (final_at[0] - 32, final_at[1] - 32,
            final_at[0] + final_size[0] + 32, final_at[1] + final_size[1] + 32)
    if case != 'fresh':
        require(distance(before.crop(crop), flat.crop(crop)) > .5,
                (label, 'predecessor did not show a deformed pose'))
    if recording is None:
        recording = start_recorder(session, folder, recorder)
    try:
        if case == 'move':
            for step in range(8):
                session.move(client, MOVE_END[0] - 7 + step, MOVE_END[1])
                time.sleep(.035)
        elif case == 'resize':
            for step in range(8):
                offset = 7 - step
                geometry(session, client, (RESIZE_AT[0] + offset, RESIZE_AT[1] + offset),
                         (RESIZED[0] - offset, RESIZED[1] - offset))
                time.sleep(.035)
        request_ns = time.monotonic_ns()
        session.close(IDENT)
        time.sleep(.3)
        during = session.snap(label + '-close')
        require(printed_pixels(during, (*final_at, *final_size)) > 1000,
                (label, 'source pixels missing during Close'))
        time.sleep(2.5)
    finally:
        construction.stop(recording, signal.SIGINT)
    # A sandbox wrapper can itself report SIGINT after forwarding it to the
    # recorder. Require the encoder's completed summary in that case; the
    # timestamp and full decode checks below still validate the entire file.
    if recording.returncode == -signal.SIGINT:
        evidence.until(lambda: 'kb/s:' in (folder / 'recorder.log').read_text(errors='replace'), session.hypr)
    recorder_log = (folder / 'recorder.log').read_text(errors='replace')
    require(recording.returncode == 0 or
            (recording.returncode == -signal.SIGINT and '[libx264rgb' in recorder_log and 'kb/s:' in recorder_log),
            (label, 'recorder failed', recording.returncode))
    same(session, label + '-wallpaper', background)
    report = profile(session, 'stop')
    evidence.save(folder / 'profile.json', report)
    draws_count = count_frames(report, 'close', 'shader')
    require(draws_count > 2 and not count_frames(report, 'close', 'cloth'),
            (label, 'Close did not stay shader-owned', report))
    pts, times, _ = construction.timing(folder)
    require(times and len(times) == len(pts), (label, 'screencopy timestamps cannot be aligned'))
    trace = (session.out / 'hyprland.log').read_text(errors='replace')
    draws = [dict(id=int(m[1]), event=m[2], serial=int(m[3]), tick=int(m[4]), monitor=int(m[5]),
                  handle=(int(m[6]), int(m[7])), revision=int(m[8]), mono_ns=int(m[9]))
             for m in MARKER.finditer(trace)]
    handoffs = [dict(event=m[1], serial=int(m[2]), mono_ns=int(m[3])) for m in HANDOFF.finditer(trace)]
    after = [i for i, draw in enumerate(draws) if draw['event'] == 'close' and draw['mono_ns'] >= request_ns]
    require(after, (label, 'no confirmed Close monitor marker'))
    first_close = after[0]
    require(draws[first_close]['revision'] != 0, (label, 'Close marker has no confirmed revision'))
    frames = folder / 'frames'
    frames.mkdir()
    subprocess.run(['ffmpeg', '-v', 'error', '-i', str(folder / 'output.mkv'),
                    '-fps_mode', 'passthrough', str(frames / '%05d.png')], check=True, timeout=60)
    paths = sorted(frames.glob('*.png'))
    require(len(paths) == len(times), (label, 'decoded frame count differs from timestamps'))
    captured = {}
    for index, path in enumerate(paths):
        with Image.open(path) as image:
            marker = marker_id(image)
        if marker is not None:
            captured.setdefault(marker, []).append(index)
    close_marker = draws[first_close]
    require(close_marker['id'] in captured, (label, 'first confirmed Close marker missing from video', close_marker))
    close_index = captured[close_marker['id']][0]
    predecessor = None
    selected = None
    if case != 'fresh':
        expected_event = {'open': 'open', 'move': 'move', 'resize': 'resize'}[case]
        selected = next((item for item in handoffs if item['event'] == expected_event and
                         request_ns <= item['mono_ns'] <= close_marker['mono_ns']), None)
        require(selected and selected['serial'], (label, 'missing selected predecessor handoff serial'))
        before_draws = [draw for draw in draws if draw['event'] == expected_event and
                        draw['mono_ns'] <= selected['mono_ns']]
        require(before_draws, (label, 'no accepted predecessor marker'))
        predecessor = before_draws[-1]
        require(predecessor['serial'] == selected['serial'], (label, 'handoff serial differs from displayed marker',
                predecessor, selected))
        require(predecessor['id'] in captured, (label, 'selected predecessor marker missing from video', predecessor))
        before_index = captured[predecessor['id']][-1]
        require(before_index < close_index, (label, 'captured predecessor follows Close', before_index, close_index))
        with Image.open(paths[before_index]) as a, Image.open(paths[close_index]) as b:
            require(picture_difference(a, b) is None,
                    (label, 'first confirmed Close differs from selected predecessor', before_index, close_index))
    result = dict(case=case, fade=fade, request_ns=request_ns, close_draws=draws_count,
                  predecessor_receipt=predecessor, selected_handoff=selected,
                  first_close_receipt=close_marker, first_close_frame=close_index,
                  exact_first_handoff=predecessor is not None, exact_final_erase_outside_marker=True,
                  decoded_frames=len(paths), timestamp_basis='screencopy ready CLOCK_MONOTONIC')
    evidence.save(folder / 'result.json', result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--move-manifest', type=Path, required=True)
    parser.add_argument('--resize-manifest', type=Path, required=True)
    parser.add_argument('--recorder', help='path to a private wf-recorder executable or wrapper')
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'),
                        help='existing absolute directory for the disposable compositor runtime')
    args = parser.parse_args()
    node = args.render_node.resolve(strict=True)
    require(node.is_char_device(), 'render node must be a DRM character device')
    recorder = construction.recorder_path(args.recorder)
    os.environ['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
    def verify(session):
        observations = [run_case(session, args.manifest.resolve(strict=True), args.move_manifest.resolve(strict=True),
                                 args.resize_manifest.resolve(strict=True), case, fade, str(recorder))
                        for fade in (False, True) for case in ('fresh', 'open', 'move', 'resize')]
        return dict(observations=observations, version=json.loads(session.hc('-j', 'version')),
                    scope='Private NVIDIA compositor; lossless screencopy, not physical scanout timestamps.')
    result = evidence.session_run(args.output.resolve(), args.plugin.resolve(strict=True), node, 'native', verify,
                                  compute=False, runtime_root=args.runtime_root)
    log = '\n'.join((args.output / name).read_text(errors='replace')
                    for name in ('hyprland.log', 'private-hyprland.log'))
    require('using native fallback' not in log, 'unexpected native fallback')
    evidence.save(args.output / 'observations.json', result)
    print(f'Cloth lifecycle evidence written to {args.output}', flush=True)


if __name__ == '__main__':
    main()
