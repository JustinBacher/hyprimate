#!/usr/bin/env python3
"""Capture private Swarm Move resizing, handoff, and Close after resize.

The native and package runs use independent production seeds; screenshots are
lifecycle witnesses, not phase-matched parity comparisons.
"""
from contextlib import contextmanager
import argparse
import json
from pathlib import Path
import socket
import time

from PIL import ImageChops

import compute_evidence as evidence
from construction_motion_evidence import HeldPointer, peer
from swarm_close_evidence import configure_events, count_frames, profile, require
from swarm_move_evidence import configure_move
from swarm_open_evidence import ORIGIN, SIZE, changed_pixels_outside, stable_wallpaper

IDENT = 'swarm-resize-reference'
RESIZED = (520, 356)
SMALLER = (480, 332)
TARGET = (360, 228)


def geometry(session, client, location, size):
    selector = json.dumps('address:' + client['address'])
    session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={size[0]},y={size[1]},'
               f'relative=false,window={selector}}})).ok);'
               f'assert(hl.dispatch(hl.dsp.window.move({{x={location[0]},y={location[1]},'
               f'relative=false,window={selector}}})).ok)')
    return evidence.until(lambda: (item := session.lookup(IDENT)) and
                          tuple(item['at']) == location and tuple(item['size']) == size and item,
                          session.hypr)


def resize_only(session, client, size):
    current = session.lookup(IDENT)
    require(current and current['address'] == client['address'], 'resize fixture disappeared')
    x, y = current['at']
    width, height = current['size']
    start = (x + width - 12, y + height - 12)
    target = (start[0] + size[0] - width, start[1] + size[1] - height)
    session.hc('eval', 'hl.unbind("mouse:272"); hl.bind("mouse:272",hl.dsp.window.resize(),{mouse=true})')
    trace = []
    try:
        with socket.socket(socket.AF_UNIX) as sock:
            peer(sock, session.runtime / session.env['WAYLAND_DISPLAY'], session.hypr_pid)
            pointer = HeldPointer(sock, (1280, 960), trace)
            pointer.connect()
            try:
                pointer.move(start)
                time.sleep(.08)
                pointer.button(True)
                pointer.segment(target, .25)
                pointer.button(False)
            finally:
                pointer.close()
    finally:
        session.hc('eval', 'hl.unbind("mouse:272")')
    return evidence.until(lambda: (item := session.lookup(IDENT)) and
                          item['address'] == client['address'] and tuple(item['at']) == (x, y) and
                          tuple(item['size']) == size and item, session.hypr)


@contextmanager
def held_move(session, name):
    trace = []
    session.hc('eval', 'hl.unbind("mouse:272"); hl.bind("mouse:272",hl.dsp.window.drag(),{mouse=true})')
    try:
        with socket.socket(socket.AF_UNIX) as sock:
            socket_peer = peer(sock, session.runtime / session.env['WAYLAND_DISPLAY'], session.hypr_pid)
            pointer = HeldPointer(sock, (1280, 960), trace)
            pointer.connect()
            try:
                start = (ORIGIN[0] + SIZE[0] // 2, ORIGIN[1] + SIZE[1] // 2)
                pointer.move(start)
                time.sleep(.08)
                pointer.button(True)
                pointer.segment((start[0] + 240, start[1] + 120), .25)
                evidence.until(lambda: (item := session.lookup(IDENT)) and
                               tuple(item['at']) == (ORIGIN[0] + 240, ORIGIN[1] + 120) and item,
                               session.hypr)
                yield pointer, socket_peer, trace
            finally:
                pointer.close()
    finally:
        session.hc('eval', 'hl.unbind("mouse:272")')
        evidence.save(session.out / (name + '-pointer.json'), trace)


def held_geometry(session, client, location, size, trace):
    trace.append(dict(kind='geometry', mono_ns=time.monotonic_ns(), at=location, size=size))
    item = geometry(session, client, location, size)
    trace.append(dict(kind='geometry-observed', mono_ns=time.monotonic_ns(),
                      at=item['at'], size=item['size']))
    return item


def active(session, name, background, route):
    item = session.lookup(IDENT)
    require(item, (name, 'client disappeared'))
    x, y = item['at']
    w, h = item['size']
    image = session.snap(name)
    outside = changed_pixels_outside(image, background, (x - 2, y - 2, x + w + 2, y + h + 2))
    report = profile(session, 'report')
    draws = sum(count_frames(report, operation, route) for operation in ('move', 'shared'))
    require(draws > 0 and outside > 0, (name, 'no active Move witness', draws, outside))
    return dict(geometry=dict(at=item['at'], size=item['size']), outside_pixels=outside, move_draws=draws)


def exact(session, label, reference):
    return evidence.until(lambda: (shot := session.snap(label)) and
                          not ImageChops.difference(shot, reference).getbbox() and shot, session.hypr)


def verify(session, manifest):
    monitor = session.monitor()
    require((monitor['width'], monitor['height'], monitor['scale'], monitor['transform']) ==
            (1280, 960, 1, 0), ('unexpected private output', monitor))
    configure_move(session, enabled=False)
    background = stable_wallpaper(session)
    observations = {}
    for mode, package in (('native', None), ('package', manifest)):
        route = 'shader' if package else 'swarm'
        log_start = session.instance_log.stat().st_size
        configure_move(session, enabled=False)
        client = session.open(IDENT, image=True)
        require(tuple(client['at']) == ORIGIN and tuple(client['size']) == SIZE,
                (mode, 'unexpected initial fixture', client))
        time.sleep(.6)
        # A native resize alone must not start a fresh Swarm Move owner.
        configure_move(session, package)
        profile(session, 'start')
        resting = resize_only(session, client, RESIZED)
        time.sleep(.3)
        session.snap(mode + '-resting-resize')
        resting_report = profile(session, 'stop')
        evidence.save(session.out / (mode + '-resting-resize-profile.json'), resting_report)
        resting_draws = sum(row.get('drawn_frames', 0) for row in resting_report.get('styles', [])
                            if row.get('domain') == 'window' and
                            row.get('operation') in ('move', 'shared'))
        require(resting_draws == 0, (mode, 'resize alone started a Move owner', resting_report))
        resting_geometry = dict(at=resting['at'], size=resting['size'])
        configure_move(session, enabled=False)
        geometry(session, client, ORIGIN, SIZE)
        time.sleep(.6)
        configure_move(session, package)
        profile(session, 'start')
        with held_move(session, mode + '-move') as (pointer, move_peer, trace):
            before = active(session, mode + '-move-before-resize', background, route)
            # Coalesce resize and translation while the real Move grab remains held.
            held_geometry(session, client, TARGET, RESIZED, trace)
            after = active(session, mode + '-move-after-resize', background, route)
            # Preserve the authoritative top-left while changing only the size.
            current = session.lookup(IDENT)
            require(current and current['address'] == client['address'], 'resize fixture disappeared')
            held_geometry(session, client, tuple(current['at']), SMALLER, trace)
            resize_sample = active(session, mode + '-move-resize-only', background, route)
            pointer.button(False)
        time.sleep(2)
        settled = session.snap(mode + '-resized-settled')
        time.sleep(.15)
        repeat = session.snap(mode + '-resized-settled-repeat')
        require(not ImageChops.difference(settled, repeat).getbbox(), (mode, 'handoff not stable'))
        move_report = profile(session, 'stop')
        evidence.save(session.out / (mode + '-move-profile.json'), move_report)
        rows = [row for row in move_report.get('styles', []) if row.get('domain') == 'window'
                and row.get('drawn_frames', 0)]
        require(rows and all(row['style'] == route for row in rows), (mode, 'unexpected Move route', rows))
        configure_move(session, enabled=False)
        time.sleep(.2)
        reference = session.snap(mode + '-flat-reference')
        require(not ImageChops.difference(settled, reference).getbbox(),
                (mode, 'settled frame differs from same fixture with effects disabled'))

        # Re-establish an active Move, resize it again, then interrupt with Close.
        geometry(session, client, ORIGIN, SIZE)
        time.sleep(.6)
        configure_events(session, package, 'move')
        profile(session, 'start')
        with held_move(session, mode + '-close') as (pointer, close_peer, trace):
            close_before = active(session, mode + '-close-before-resize', background, route)
            held_geometry(session, client, TARGET, RESIZED, trace)
            close_after = active(session, mode + '-close-after-resize', background, route)
            trace.append(dict(kind='close', mono_ns=time.monotonic_ns()))
            session.close(IDENT)
        samples = []
        started = time.monotonic()
        box = (TARGET[0] - 2, TARGET[1] - 2, TARGET[0] + RESIZED[0] + 2, TARGET[1] + RESIZED[1] + 2)
        for index, offset in enumerate((.12, .30, .55, .81, 1.08), 1):
            time.sleep(max(0, started + offset - time.monotonic()))
            samples.append(changed_pixels_outside(session.snap(f'{mode}-close-{index:02d}'), background, box))
        time.sleep(max(0, started + 1.7 - time.monotonic()))
        exact(session, mode + '-close-erased', background)
        close_report = profile(session, 'stop')
        evidence.save(session.out / (mode + '-close-profile.json'), close_report)
        close_draws = count_frames(close_report, 'close', route)
        other = 'swarm' if package else 'shader'
        require(close_draws > 4 and max(samples) > 10 and count_frames(close_report, 'close', other) == 0,
                (mode, 'Close route or dispersal missing', close_draws, samples, close_report))
        with session.instance_log.open() as stream:
            stream.seek(log_start)
            fallback = [line.rstrip() for line in stream if '[hyprimate]' in line.lower() and
                        ('fallback' in line.lower() or 'denied' in line.lower())]
        require(not fallback, (mode, 'fallback or denied', fallback))
        observations[mode] = dict(resting_resize=resting_geometry, resting_move_draws=resting_draws,
                                  move_peer=move_peer, close_peer=close_peer,
                                  move_before_resize=before, move_after_resize=after,
                                  move_resize_only=resize_sample,
                                  close_before_resize=close_before, close_after_resize=close_after,
                                  close_draws=close_draws, close_outside_pixels=samples,
                                  exact_flat_handoff=True, exact_wallpaper_erase=True,
                                  fallback_lines=fallback)
    return dict(output=monitor, backend=session.route, observations=observations,
                scope='Private resize lifecycle; production seeds and screenshot phases are not matched.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--es30', action='store_true')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    node = args.render_node.resolve(strict=True)
    manifest = args.package.resolve(strict=True)
    require(node.is_char_device() and manifest.is_file(), 'expected DRM render node and package manifest')
    output = args.output.resolve()
    result = evidence.session_run(output, plugin, node, 'native',
                                  lambda session: verify(session, manifest), compute=False, es30=args.es30)
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    result['package_sha256'] = evidence.construction.digest(manifest)
    evidence.save(output / 'observations.json', result)
    print(f'Swarm resize evidence written to {output}', flush=True)


if __name__ == '__main__':
    main()
