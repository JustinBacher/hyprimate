#!/usr/bin/env python3
"""Witness native and ordinary Liquid package events in a private compositor.

This records visible draws, endpoint images, geometry, and renderer receipts;
frame counts are not timing or phase-locked parity claims. Stock Hyprland
cannot certify exterior pixels for ordinary off-centre recentered closes.
"""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import time

from PIL import Image, ImageChops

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


def verify(session, manifest, fixed_close, expect_recentered, blur, centered_close=False):
    lifecycle = json.loads(manifest.read_text())['window_lifecycle']
    expect_package_mapped = not blur or lifecycle.get('mapped_blur', False)
    expect_package_close = fixed_close or expect_recentered
    if blur:
        session.hc('eval', 'hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,'
                   'rounding=22,blur={enabled=true,size=3,passes=2}}})')
        for option, expected in (('decoration:blur:enabled', True),
                                 ('decoration:active_opacity', .82),
                                 ('decoration:inactive_opacity', .82)):
            value = json.loads(session.hc('-j', 'getoption', option))
            actual = value.get('bool', value.get('int')) if isinstance(expected, bool) else value.get('float')
            if actual is None or abs(actual - expected) > .0001:
                raise RuntimeError(('blur setting did not stick', option, value))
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
        if centered_close:
            from window_package_bench import centered_candidate, place_at_centered_candidate
            centered, _monitor = centered_candidate(session)
            place_at_centered_candidate(session, IDENT, centered)
            time.sleep(1.5)
        closed = stage('close', lambda: session.close(IDENT),
                       (.15, .31, .53, .77), 1.8)
        time.sleep(.2)
        stable = session.snap(f'{mode}-close-erased')
        endpoint_bbox = ImageChops.difference(
            closed.convert('RGB'), background.convert('RGB')).getbbox()
        stable_bbox = ImageChops.difference(
            stable.convert('RGB'), background.convert('RGB')).getbbox()
        observations[mode]['close']['erase'] = {
            'endpoint_difference_bbox': endpoint_bbox,
            'stable_difference_bbox': stable_bbox,
        }
        if session.lookup(IDENT) or endpoint_bbox is not None or stable_bbox is not None:
            raise RuntimeError((mode, 'close did not exactly erase to the background',
                                observations[mode]['close']['erase']))
        with session.instance_log.open() as stream:
            stream.seek(log_start)
            lines = [line.rstrip() for line in stream]
            observations[mode]['fallback_lines'] = [
                line for line in lines if 'using native fallback' in line]
            observations[mode]['close_blur_routes'] = [
                line for line in lines if 'shader close blur queued:' in line]

    sheet = Image.new('RGB', (960, 480))
    for row, mode in enumerate(('native', 'package')):
        for column, image in enumerate(screenshots[mode]):
            sheet.paste(image.resize((320, 240), Image.Resampling.LANCZOS),
                        (320 * column, 240 * row))
    sheet.save(session.out / 'visual-pairs.png')
    evidence.save(session.out / 'staged-results.json', observations)

    for phase in ('open', 'move'):
        native_count = observations['native'][phase]['counts']['liquid']
        package_count = observations['package'][phase]['counts']['shader']
        # Native Liquid can also decline mapped blur; Close remains the positive control.
        if ((not blur and native_count < 8) or
                (package_count < 8 if expect_package_mapped else package_count != 0)):
            raise RuntimeError(('native control or declared package blur route did not match policy',
                                phase, observations))
    if observations['native']['close']['counts']['liquid'] < 8:
        raise RuntimeError(('native close positive control did not draw', observations['native']['close']))

    package_close = observations['package']['close']['counts']['shader']
    native_substitution = observations['package']['close']['counts']['liquid']
    if native_substitution:
        raise RuntimeError(('ordinary package close unexpectedly used the native Liquid renderer',
                            observations['package']['close']))
    if expect_package_close:
        if package_close < 8:
            raise RuntimeError(('authorized package close did not draw', observations['package']['close']))
    elif package_close != 0:
        raise RuntimeError(('stock recentered close must fail closed',
                            observations['package']['close']))

    # Protected windows must never become package sources in any phase.
    configure_mode(session, manifest, 'package')
    session.hc('hyprimate:profile', 'start')
    session.open('protected')
    time.sleep(1.2)
    protected = session.lookup('protected')
    if not protected:
        raise RuntimeError('protected fixture did not open')
    protected_rule = session.hc('getprop', 'address:' + protected['address'], 'no_screen_share')
    if protected_rule != 'true':
        raise RuntimeError(('protected fixture did not acquire no_screen_share', protected_rule))
    session.move(protected, 320, 240)
    time.sleep(1.2)
    session.close('protected')
    time.sleep(1.2)
    protected_profile = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'protected-profile.json', protected_profile)
    if _frames(protected_profile, 'shader'):
        raise RuntimeError(('protected source unexpectedly reached the package', protected_profile))
    observations['protected'] = {'shader_frames': _frames(protected_profile, 'shader'),
                                 'profile': 'protected-profile.json'}
    return observations


def verify_close_receipts(observations, log_path, manifest, fixed_close, expect_recentered, blur):
    # Debug receipts may still be buffered while the compositor is running.
    # This private scene has one unprotected shader Close; the native control
    # never selects a shader and the protected probe must draw zero shader frames.
    lines = log_path.read_text().splitlines()
    package = observations['package']
    package['fallback_lines'] = [
        line for line in lines if 'shader close using native fallback' in line]
    package['close_blur_routes'] = [
        line for line in lines if 'shader close blur queued:' in line]
    expect_package_close = fixed_close or expect_recentered
    if not expect_package_close and not any(
            'recentered snapshot exterior is not certified' in line
            for line in package['fallback_lines']):
        raise RuntimeError(('stock recentered denial was not explicitly reported',
                            package['fallback_lines']))
    if blur:
        routes = package['close_blur_routes']
        if not expect_package_close and routes:
            raise RuntimeError(('denied Close queued a blur submission', routes))
        policy = json.loads(manifest.read_text())['window_lifecycle'].get('close_blur', 'posed')
        if expect_package_close and not any(
                f'shader close blur queued: {policy}' in line for line in routes):
            raise RuntimeError(('declared Close blur route was not submitted', policy, routes))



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
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    parser.add_argument('--package', required=True, type=Path,
                        help='Liquid package manifest (effect.json)')
    parser.add_argument('--expect-fixed-close', action='store_true',
                        help='expect a separately staged fixed-close diagnostic package')
    parser.add_argument('--expect-recentered-close', action='store_true',
                        help='expect a capable compositor to admit the recentered close')
    parser.add_argument('--centered-close', action='store_true',
                        help='match native/package Close geometry and use a fixed acquisition seed')
    parser.add_argument('--blur', action='store_true',
                        help='enable native blur and translucent fixture opacity')
    parser.add_argument('--runtime-root', type=Path,
                        help='absolute existing directory for private compositor sockets '
                             '(default: this run output directory)')
    args = parser.parse_args()
    if args.expect_fixed_close and args.expect_recentered_close:
        parser.error('fixed and recentered expectations are mutually exclusive')
    plugin = args.plugin.resolve(strict=True)
    manifest = args.package.resolve(strict=True)
    node = evidence.resolve_render_node(args.render_node)
    if not manifest.is_file() or not node.is_char_device():
        parser.error('expected a package manifest and DRM render character device')
    try:
        manifest = _manifest_route(manifest, args.expect_fixed_close)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    output = args.output.resolve()
    result = evidence.session_run(
        output, plugin, node, 'native',
        lambda session: verify(session, manifest, args.expect_fixed_close,
                               args.expect_recentered_close, args.blur, args.centered_close), compute=False,
        runtime_root=args.runtime_root if args.runtime_root is not None else output,
        child_env={**({'HYPRIMATE_MAPPED_BLUR_TRACE': '1'} if args.blur else {}),
                   **({'HYPRIMATE_BENCHMARK_FIXED_SEED': '1'} if args.centered_close else {})})
    verify_close_receipts(result, output / 'private-hyprland.log', manifest,
                          args.expect_fixed_close, args.expect_recentered_close, args.blur)
    result['invocation'] = sys.argv
    result['plugin_sha256'] = _sha256(plugin)
    result['package_artifacts'] = {
        file.name: _sha256(file) for file in sorted(manifest.parent.iterdir()) if file.is_file()}
    result['manifest_path'] = str(manifest)
    result['requested_close_placement'] = 'fixed' if args.expect_fixed_close else 'recenter'
    result['expect_recentered_close'] = args.expect_recentered_close
    result['blur_enabled'] = args.blur
    result['png_sha256'] = {
        file.name: _sha256(file) for file in sorted(output.glob('*.png'))}
    evidence.save(output / 'observations.json', result)
    print(f'Liquid package evidence written to {output}')


if __name__ == '__main__':
    main()
