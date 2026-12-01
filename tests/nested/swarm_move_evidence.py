#!/usr/bin/env python3
"""Exercise real held Swarm movement and exact flat handoff on a private output.

The input track is paced, not phase-locked; native and package RNG are distinct.
This is ownership and presentation evidence, not material or timing equivalence.
"""
import argparse
import json
from pathlib import Path
import socket
import time

from PIL import ImageChops

import compute_evidence as evidence
from construction_motion_evidence import HeldPointer, peer
from cube_package_evidence import configure, difference
from swarm_open_evidence import SIZE, ORIGIN, SWARM_OPTIONS, changed_pixels_outside, stable_wallpaper

IDENT = 'swarm-move-reference'
EXTENT = (1280, 960)
HOLD_SECONDS = .55
TARGETS = ((420, 146), (62, 244))


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def configure_move(session, manifest=None, enabled=True):
    choose = json.dumps(str(manifest)) if manifest else '""'
    # The generous shader duration is not the release: Swarm itself decides
    # when all agents have docked. The test expects native handoff much sooner.
    params = json.dumps(json.dumps(SWARM_OPTIONS))
    configure(session, 'workspace={enabled=false},window={enabled=true,style="swarm",'
              'movement={enabled=' + str(enabled).lower() + '},'
              'open={enabled=false,effect=""},close={enabled=false,effect=""},resize={effect=""},'
              'move={effect=' + choose + ',effect_duration=12000,effect_parameters=' + params + '}}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false})')


def output_geometry(session):
    item = session.lookup(IDENT)
    return tuple(item['at']) + tuple(item['size']) if item else None


def active_sample(session, name, background):
    image = session.snap(name)
    geometry = output_geometry(session)
    require(geometry and geometry[2:] == SIZE, ('Swarm drag changed source size', geometry))
    x, y, width, height = geometry
    outside = changed_pixels_outside(image, background, (x, y, x + width, y + height))
    return dict(image=name + '.png', geometry=geometry, outside_raster_pixels=outside)


def drag(session, manifest, background, mode):
    configure_move(session, manifest)
    time.sleep(.15)
    trace = []
    samples = []
    path = session.runtime / session.env['WAYLAND_DISPLAY']
    with socket.socket(socket.AF_UNIX) as sock:
        socket_peer = peer(sock, path, session.hypr.pid)
        pointer = HeldPointer(sock, EXTENT, trace)
        pointer.connect()
        session.hc('hyprimate:profile', 'start')
        try:
            start = ORIGIN[0] + SIZE[0] // 2, ORIGIN[1] + SIZE[1] // 2
            pointer.move(start)
            time.sleep(.05)
            pointer.button(True)
            pointer.segment((start[0] + TARGETS[0][0], start[1] + TARGETS[0][1]), .25)
            samples.append(active_sample(session, mode + '-outward', background))
            time.sleep(HOLD_SECONDS)
            samples.append(active_sample(session, mode + '-held', background))
            delta = TARGETS[-1]
            pointer.segment((start[0] + delta[0], start[1] + delta[1]), .25)
            samples.append(active_sample(session, mode + '-reverse', background))
            pointer.button(False)
            samples.append(active_sample(session, mode + '-release', background))
        finally:
            pointer.close()
        time.sleep(2.0)
        first_flat = session.snap(mode + '-settled')
        time.sleep(.15)
        repeat_flat = session.snap(mode + '-settled-repeat')
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
    actual_end = output_geometry(session)
    expected_end = (ORIGIN[0] + TARGETS[-1][0], ORIGIN[1] + TARGETS[-1][1], *SIZE)
    require(actual_end == expected_end, ('real pointer did not produce the expected geometry', actual_end, expected_end))
    require(ImageChops.difference(first_flat, repeat_flat).getbbox() is None,
            ('Swarm did not stop changing the output after release', mode))
    require(samples[0]['geometry'][:2] == (ORIGIN[0] + TARGETS[0][0], ORIGIN[1] + TARGETS[0][1])
            and samples[1]['geometry'] == samples[0]['geometry'],
            ('held trace moved the native body during the stationary hold', samples))
    require(samples[1]['outside_raster_pixels'] > 0 and samples[2]['outside_raster_pixels'] > 0,
            ('held or reversed Swarm did not visibly break outside the window', samples))
    selected = 'shader' if manifest else 'swarm'
    rows = [row for row in report.get('styles', []) if row.get('domain') == 'window'
            and row.get('drawn_frames', 0) > 0]
    require(rows and all(row['style'] == selected for row in rows), (mode, 'move draw route substituted', rows))
    evidence.save(session.out / (mode + '-profile.json'), report)
    evidence.save(session.out / (mode + '-pointer.json'), trace)
    return dict(samples=samples, socket_peer=socket_peer, final_geometry=actual_end,
                drawn_frames=sum(row['drawn_frames'] for row in rows)), first_flat


def verify(session, manifest):
    monitor = session.monitor()
    require((monitor['width'], monitor['height'], monitor['scale'], monitor['transform']) == (*EXTENT, 1, 0), monitor)
    configure_move(session, enabled=False)
    session.hc('eval', 'hl.unbind("mouse:272"); hl.bind("mouse:272",hl.dsp.window.drag(),{mouse=true})')
    background = stable_wallpaper(session)
    item = session.open(IDENT, image=True)
    require(output_geometry(session) == (*ORIGIN, *SIZE), ('incorrect opening geometry', output_geometry(session)))
    time.sleep(.6)
    flat = session.snap('flat-origin')
    require(difference(flat, background) > 1, 'missing printed Swarm client')
    results = {}
    routes = [('native', None)]
    if manifest:
        routes.append(('package', manifest))
    for mode, selected in routes:
        results[mode], settled = drag(session, selected, background, mode)
        configure_move(session, enabled=False)
        # Verify against the same mapped client and output,
        # not a newly opened window or a synthetic screenshot.
        time.sleep(.2)
        reference = session.snap(mode + '-native-flat-reference')
        require(ImageChops.difference(reference, settled).getbbox() is None,
                (mode, 'settled output was not the exact flat client'))
        session.move(item, *ORIGIN)
        evidence.until(lambda: output_geometry(session) == (*ORIGIN, *SIZE), session.hypr)
    fallback_lines = [line for line in session.instance_log.read_text(errors='replace').splitlines()
                      if '[hyprimate] shader move using native fallback:' in line]
    require(not fallback_lines, ('Swarm package fell back', fallback_lines))
    results['fallback_lines'] = fallback_lines
    results['hyprland_version'] = json.loads(session.hc('-j', 'version'))
    results['scope'] = 'private mapped translation only; natural release and exact handoff; seeds and phase unmatched'
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--es30', action='store_true')
    route = parser.add_mutually_exclusive_group(required=True)
    route.add_argument('--native-only', action='store_true')
    route.add_argument('--manifest', type=Path)
    args = parser.parse_args()
    output = args.output.resolve()
    plugin = args.plugin.resolve(strict=True)
    manifest = args.manifest.resolve(strict=True) if args.manifest else None
    render_node = args.render_node.resolve(strict=True)
    require(render_node.is_char_device(), 'render-node must be an actual DRM character device')
    result = evidence.session_run(output, plugin, render_node, 'auto',
                                  lambda session: verify(session, manifest), compute=False, es30=args.es30)
    evidence.save(output / 'observations.json', result)
    print(f'Swarm Move evidence written to {output}')


if __name__ == '__main__':
    main()
