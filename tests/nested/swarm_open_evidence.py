#!/usr/bin/env python3
"""Capture scoped native and ordinary-package Swarm openings in private Hyprland.

This records integral physical output captures and endpoint placement. It does not
claim numerical or phase-locked parity: production Swarm seeds come from
random_device, and screenshot requests are not synchronized to compositor frames.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import time

from PIL import Image, ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure, difference

IDENT = 'swarm-open-reference'
SIZE = (440, 300)
ORIGIN = (96, 96)
DURATION_MS = 1400
SAMPLE_OFFSETS = (.12, .32, .58, .88, 1.18)
SETTLE_AT = 1.9

# These are shared by the built-in style and the staged package. The package
# manifest supplies the same values as Open effect parameters.
SWARM_OPTIONS = {
    'count': 250,
    'speed': 1400,
    'stagger': 0.6,
    'cohesion': 0.5,
    'separation': 0.5,
    'settling': 0.5,
    'wander': 0.5,
    'variation': 0.5,
    'responsiveness': 0.5,
}


def save(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')


def fixture_geometry(session, scale, size, titles, output_size=None):
    # 1280 / .75 and 1280 / 1.5 are nonintegral logical widths,
    # which Hyprland rejects. Keep both axes integral at those scales.
    width, height = output_size or ((1284, 960) if scale in (.75, 1.5) else (1280, 960))
    session.hc('eval', 'hl.monitor({output=' + json.dumps(session.output) +
               f',mode="{width}x{height}@60",position="0x0",scale={scale}}})')
    monitor = evidence.until(lambda: (m := session.monitor()) and abs(m['scale'] - scale) < .001 and m,
                             session.hypr)
    if (monitor['width'], monitor['height'], monitor['transform']) != (width, height, 0):
        raise RuntimeError(('unexpected output', monitor))
    def physical_snap(name):
        path = session.out / (name + '.png')
        subprocess.run(['grim', '-l', '1', '-s', str(scale), '-o', session.output, path],
                       env=session.env, check=True, timeout=10)
        with Image.open(path) as image:
            return image.convert('RGB')

    session.snap = physical_snap
    home = (98, 98) if scale in (.75, 1.25) else ORIGIN
    edges = (home[0] - 2, home[1] - 2, home[0] + size[0] + 2, home[1] + size[1] + 2)
    if any(value * scale != round(value * scale) for value in edges):
        raise ValueError(('full capture must be device aligned', home, size, scale, edges))
    if home != ORIGIN:
        session.hc('eval', 'hl.window_rule({name="swarm-capture-alignment",match={title=' +
                   json.dumps('^PaperEvidence-(' + '|'.join(titles) + ')$') +
                   f'}},move="{home[0]} {home[1]}"}})')
    return monitor, home


def open_fixture(session, ident, size):
    session.send('open', ident, width=size[0], height=size[1], construction='light', image=True)
    return evidence.until(lambda: session.lookup(ident), session.scene)


def configure_mode(session, manifest):
    base = ('workspace={enabled=false},window={enabled=true,style="swarm",'
            'movement={enabled=false},close={enabled=false},move={effect="",effect_duration=0},'
            'resize={effect="",effect_duration=0},'
            'options={swarm={count=250,speed=1400,stagger=0.6,cohesion=0.5,'
            'separation=0.5,agility=0.5,settling=0.5,wander=0.5,variation=0.5}},')
    if manifest is None:
        opening = ('open={enabled=true,options={swarm={duration=' + str(DURATION_MS) + '}}}')
    else:
        parameters = json.dumps(json.dumps(SWARM_OPTIONS))
        opening = ('open={enabled=true,effect=' + json.dumps(str(manifest)) +
                   ',effect_duration=' + str(DURATION_MS) +
                   ',effect_parameters=' + parameters +
                   ',options={swarm={duration=' + str(DURATION_MS) + '}}}')
    configure(session, base + opening + '}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false})')
    return 'swarm' if manifest is None else 'shader'


def changed_pixels_outside(image, background, source_box, threshold=18):
    """Count changed physical pixels outside the original client bounds."""
    delta = ImageChops.difference(image, background).convert('RGB')
    red, green, blue = delta.split()
    maximum = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    maximum.paste(0, source_box)
    return sum(maximum.histogram()[threshold:])


def stable_wallpaper(session):
    previous = None

    def settled():
        nonlocal previous
        current = session.snap('swarm-background-probe')
        width, height = current.size
        colorful_corners = all(max(pixel) != min(pixel) for pixel in (
            current.getpixel((0, 0)), current.getpixel((width - 1, 0)),
            current.getpixel((0, height - 1)), current.getpixel((width - 1, height - 1))))
        stable = previous is not None and difference(current, previous) == 0
        previous = current
        return current if colorful_corners and stable else None

    return evidence.until(settled, session.hypr)


def profile_open(session, mode, route, background, source, home, size, scale):
    source_box = tuple(round(value * scale) for value in
                       (home[0] - 2, home[1] - 2, home[0] + size[0] + 2, home[1] + size[1] + 2))
    session.hc('hyprimate:profile', 'start')
    started = time.monotonic()
    open_fixture(session, IDENT, size)

    samples = []
    for index, offset in enumerate(SAMPLE_OFFSETS, 1):
        time.sleep(max(0, started + offset - time.monotonic()))
        frame = session.snap(f'{mode}-open-phase-{index:02d}')
        outside = changed_pixels_outside(frame, background, source_box)
        samples.append({
            'phase': index,
            'requested_offset_s': offset,
            'captured_at_s': time.monotonic() - started,
            'changed_pixels_outside_original_source': outside,
        })
    time.sleep(max(0, started + SETTLE_AT - time.monotonic()))
    endpoint = session.snap(f'{mode}-open-settled')
    client = session.lookup(IDENT)
    actual_geometry = {'at': client['at'], 'size': client['size']} if client else None
    if not client or tuple(client['at']) != home or tuple(client['size']) != size:
        raise RuntimeError((mode, 'client capture/goal placement mismatch', actual_geometry))
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / f'{mode}-open-profile.json', report)

    drawn = sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
                if row.get('domain') == 'window' and row.get('style') == route
                and row.get('operation') in ('open', 'shared'))
    foreign_draws = [row for row in report.get('styles', [])
                     if row.get('domain') == 'window' and row.get('style') != route
                     and row.get('drawn_frames', 0) > 0]
    settled_difference = difference(endpoint, source)
    result = {
        'mode': mode,
        'route': route,
        'drawn_open_frames': drawn,
        'foreign_window_draws': foreign_draws,
        'request_to_capture_samples': samples,
        'settled_endpoint_mean_rgb_difference': settled_difference,
        'exact_settled_endpoint': ImageChops.difference(endpoint, source).getbbox() is None,
        'source_geometry': actual_geometry,
        'profile': f'{mode}-open-profile.json',
        'parity_scope': 'scoped physical capture/goal-placement evidence only; not numerical or phase-locked parity',
        'seed': {
            'status': 'unmatched and uncontrolled',
            'reason': 'Swarm production seeds initialize from std::random_device; no Swarm replay-seed test hook is present.',
        },
        'backend': session.route,
    }
    save(session.out / f'{mode}-open.json', result)

    if drawn < 4 or foreign_draws:
        raise RuntimeError((mode, 'package/native owner draw evidence missing or substituted',
                            drawn, foreign_draws))
    if settled_difference != 0 or result['exact_settled_endpoint'] is not True:
        raise RuntimeError((mode, 'settled endpoint differs from the original flat client',
                            settled_difference))
    if not any(sample['changed_pixels_outside_original_source'] > 0 for sample in samples[1:-1]):
        raise RuntimeError((mode, 'no intermediate helper/creature pixels observed outside source bounds', samples))
    return result


def verify(session, manifest, scale=1, size=SIZE, output_size=None):
    monitor, home = fixture_geometry(session, scale, size, (IDENT,), output_size)

    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false})')
    configure(session, 'workspace={enabled=false},window={enabled=true,style="swarm",'
              'movement={enabled=false},open={enabled=false},close={enabled=false},'
              'move={effect="",effect_duration=0},resize={effect="",effect_duration=0}}')
    background = stable_wallpaper(session)
    source_client = open_fixture(session, IDENT, size)
    geometry = {'at': source_client['at'], 'size': source_client['size']}
    if tuple(source_client['at']) != home or tuple(source_client['size']) != size:
        raise RuntimeError(('flat source placement mismatch', geometry))
    time.sleep(.6)
    source = session.snap('flat-source-endpoint')
    if difference(source, background) <= 1:
        raise RuntimeError('flat source client was not visibly captured')
    session.close(IDENT)
    if session.lookup(IDENT):
        raise RuntimeError('flat source client did not retire before the opening trials')

    observations = {}
    for mode, package in (('native', None), ('open-package', manifest)):
        configure_mode(session, package)
        observations[mode] = profile_open(
            session, mode, 'swarm' if package is None else 'shader', background, source, home, size, scale)
        session.close(IDENT)
        if session.lookup(IDENT):
            raise RuntimeError((mode, 'fixture remained mapped after evidence capture'))

    log = session.instance_log.read_text(errors='replace')
    fallback_lines = [line.rstrip() for line in log.splitlines()
                      if re.search(r'\[hyprimate\].*(?:denied|fallback)', line, re.IGNORECASE)]
    if fallback_lines:
        raise RuntimeError(('Swarm open logged denied/fallback behavior', fallback_lines))
    observations['fallback_or_denied_lines'] = fallback_lines
    observations['source_geometry'] = geometry
    observations['output'] = monitor
    observations['backend'] = session.route
    observations['wallpaper_stable_reference'] = 'swarm-background-probe.png'
    save(session.out / 'observations.json', observations)
    return observations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', required=True, type=Path)
    parser.add_argument('--package', required=True, type=Path,
                        help='staged ordinary Swarm Open effect manifest (effect.json)')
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
    manifest = args.package.resolve(strict=True)
    if not node.is_char_device() or not manifest.is_file():
        parser.error('expected a DRM render character device and Swarm package manifest')
    out = args.output.resolve()
    result = evidence.session_run(
        out, plugin, node, 'native',
        lambda session: verify(session, manifest, args.scale, tuple(args.size), args.output_size),
        compute=False, es30=args.es30)
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    result['manifest_path'] = str(manifest)
    result['package_artifacts'] = {
        path.name: evidence.construction.digest(path)
        for path in sorted(manifest.parent.iterdir()) if path.is_file()}
    evidence.save(out / 'session.json', result)
    print(f'Swarm Open scoped evidence written to {out}')


if __name__ == '__main__':
    main()
