#!/usr/bin/env python3
"""Witness native and ordinary Liquid package events in a private compositor.

This records visible draws, endpoint images, geometry, and renderer receipts;
frame counts are not timing or phase-locked parity claims. The pinned
Hyprland v0.57.2 production recentered close is expected to fail closed.
"""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import time

from PIL import Image

import compute_evidence as evidence
from cube_package_evidence import configure, difference

DURATION = 880
IDENT = 'liquid-authored-proof'


def configure_mode(session, manifest, mode):
    selection = 'effect=""'
    if mode == 'package':
        parameters = json.dumps(json.dumps({'natural_timing': False}))
        selection = ('effect=' + json.dumps(str(manifest)) +
                     ',effect_duration=' + str(DURATION) +
                     ',effect_parameters=' + parameters)
    settings = (
        'workspace={enabled=false},window={enabled=true,style="liquid",movement={enabled=true},'
        'open={enabled=true,options={liquid={duration=' + str(DURATION) +
        ',default_animation_edge="bottom"}},' + selection + '},'
        'close={enabled=true,options={liquid={duration=' + str(DURATION) +
        ',side="auto",splash=true}},' + selection + '},'
        'move={' + selection + '},resize={' + selection + '}}'
    )
    configure(session, settings)


def _frames(report, style):
    return sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
               if row.get('domain') == 'window' and row.get('style') == style)


def verify(session, manifest, fixed_close):
    time.sleep(1.45)
    session.hc('dismissnotify', '-1')
    background = session.snap('comparison-background')
    observations = {}
    screenshots = {}
    for mode in ('native', 'package'):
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
        if difference(opened, moved) <= 6 or not client or client['at'] != [480, 330]:
            raise RuntimeError((mode, 'move did not reach requested geometry', observations))
        closed = stage('close', lambda: session.close(IDENT),
                       (.15, .31, .53, .77), 1.8)
        if session.lookup(IDENT) or difference(closed, background) > 1:
            raise RuntimeError((mode, 'close did not return to background', observations))
        with session.instance_log.open() as stream:
            stream.seek(log_start)
            observations[mode]['fallback_lines'] = [
                line.rstrip() for line in stream if 'using native fallback' in line]

    sheet = Image.new('RGB', (960, 480))
    for row, mode in enumerate(('native', 'package')):
        for column, image in enumerate(screenshots[mode]):
            sheet.paste(image.resize((320, 240), Image.Resampling.LANCZOS),
                        (320 * column, 240 * row))
    sheet.save(session.out / 'visual-pairs.png')
    evidence.save(session.out / 'staged-results.json', observations)

    for phase in ('open', 'move'):
        if (observations['native'][phase]['counts']['liquid'] < 8 or
                observations['package'][phase]['counts']['shader'] < 8):
            raise RuntimeError(('matched workload did not draw both routes', phase, observations))
    if observations['native']['close']['counts']['liquid'] < 8:
        raise RuntimeError(('native close positive control did not draw', observations['native']['close']))

    package_close = observations['package']['close']['counts']['shader']
    native_substitution = observations['package']['close']['counts']['liquid']
    if native_substitution:
        raise RuntimeError(('ordinary package close unexpectedly used the native Liquid renderer',
                            observations['package']['close']))
    if fixed_close:
        if package_close < 8:
            raise RuntimeError(('fixed diagnostic close did not draw', observations['package']['close']))
    elif package_close != 0:
        raise RuntimeError(('recentered production close must fail closed',
                            observations['package']['close']))
    return observations


def _manifest_route(manifest_path, expect_fixed):
    manifest = json.loads(manifest_path.read_text())
    lifecycle = manifest.get('window_lifecycle')
    placement = lifecycle.get('close_placement') if isinstance(lifecycle, dict) else None
    expected = 'fixed' if expect_fixed else 'recenter'
    if placement != expected:
        raise ValueError(f'package close_placement is {placement!r}; requested route requires {expected!r}')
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
    parser.add_argument('--render-node', required=True, type=Path)
    parser.add_argument('--package', required=True, type=Path,
                        help='Liquid package manifest (effect.json)')
    parser.add_argument('--expect-fixed-close', action='store_true',
                        help='expect a separately staged fixed-close diagnostic package')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    manifest = args.package.resolve(strict=True)
    node = args.render_node.resolve(strict=True)
    if not manifest.is_file() or not node.is_char_device():
        parser.error('expected a package manifest and DRM render character device')
    try:
        manifest = _manifest_route(manifest, args.expect_fixed_close)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    output = args.output.resolve()
    result = evidence.session_run(
        output, plugin, node, 'native',
        lambda session: verify(session, manifest, args.expect_fixed_close), compute=False)
    result['invocation'] = sys.argv
    result['plugin_sha256'] = _sha256(plugin)
    result['package_artifacts'] = {
        file.name: _sha256(file) for file in sorted(manifest.parent.iterdir()) if file.is_file()}
    result['manifest_path'] = str(manifest)
    result['requested_close_placement'] = 'fixed' if args.expect_fixed_close else 'recenter'
    result['png_sha256'] = {
        file.name: _sha256(file) for file in sorted(output.glob('*.png'))}
    evidence.save(output / 'observations.json', result)
    print(f'Liquid package evidence written to {output}')


if __name__ == '__main__':
    main()
