#!/usr/bin/env python3
"""Check installed Rotation or compare with a pre-retirement plugin in private Hyprland.

The raw GLES comparator checks phase-locked pixels. This driver checks actual
motion and reversal with asymmetric clients and translucent bottom/top layers.
"""
import argparse
import json
from pathlib import Path
import subprocess as sp
import sys
import time

import compute_evidence as evidence
from cube_package_evidence import configure, difference
import workspace_stack_evidence as stack

MODES = ('morph', 'background', 'wallpaper', 'still')
DURATION = 1400


def verify(session, manifest, stock_default, missing_bundle):
    def switch(number):
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
        evidence.until(lambda: json.loads(session.hc('-j', 'activeworkspace'))['id'] == number,
                       session.hypr)

    def wait_from(start, offset):
        time.sleep(max(0, start + offset - time.monotonic()))

    layer_log = session.out / 'fixture-layers.log'
    session.layers = session.start(layer_log, [sys.executable, stack.__file__, '--layers'],
                                   stdin=sp.PIPE)
    evidence.until(lambda: '"ready": true' in layer_log.read_text(), session.layers)
    stack.set_layers(session, wallpaper=(.07, .22, .36), bottom=(.96, .61, .12, .65),
                     top=(.24, .85, .62, .42))
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
                        'hl.animation({leaf="windowsMove",enabled=false})')
    switch(2)
    session.move(session.open('rotation-destination'), 690, 510)
    time.sleep(.9)
    destination = session.snap('settled-destination')
    switch(1)
    source_window = session.open('rotation-source')
    session.move(source_window, 108, 117)
    time.sleep(.9)
    source = session.snap('settled-source')
    if difference(source, destination) < 10:
        raise RuntimeError('Rotation fixture needs asymmetric workspaces')

    def workspace_draws(command, name=None):
        report = json.loads(session.hc('hyprimate:profile', command))
        if name is not None:
            evidence.save(session.out / f'{name}-profile.json', report)
        return {row['style']: row['drawn_frames'] for row in report['styles']
                if row['domain'] == 'workspace'}

    missing_manifest = session.out / 'intentionally-absent.json'
    missing_effect = ',effect=' + json.dumps(str(missing_manifest))

    observations = {}
    if stock_default or missing_bundle:
        configure(session, 'workspace={enabled=true,style="rotation",effect_duration=1400' +
                  (',effect=""' if missing_bundle else missing_effect) + '}')
        session.hc('hyprimate:profile', 'start')
        switch(2)
        time.sleep(1.6)
        at_destination = difference(session.snap('missing-destination'), destination)
        switch(1)
        time.sleep(1.6)
        at_source = difference(session.snap('missing-returned'), source)
        draws = workspace_draws('stop', 'missing')
        if any(draws.values()) or max(at_source, at_destination) > 2:
            raise RuntimeError(('Missing workspace effect did not leave ordinary presentation',
                                draws, at_source, at_destination))
        observations['missing'] = {'drawn_frames': draws, 'settled_difference': [at_source, at_destination]}
        if missing_bundle:
            return observations

        configure(session, 'workspace={enabled=true,style="rotation",effect="",'
                  'options={rotation={duration=1400,curve="linear"}}}')
        selector = 'address:' + source_window['address']

        def protect(enabled):
            session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value=' +
                       json.dumps('1' if enabled else '0') + ',window=' + json.dumps(selector) + '})))')
            evidence.until(lambda: session.hc('getprop', selector, 'no_screen_share').strip() ==
                           ('true' if enabled else 'false'), session.hypr)

        session.hc('hyprimate:profile', 'start')
        switch(2)
        evidence.until(lambda: workspace_draws('report').get('shader', 0) > 0, session.hypr)
        protect(True)
        at_revocation = workspace_draws('report').get('shader', 0)
        time.sleep(1.6)
        settled = difference(session.snap('revoked-destination'), destination)
        interrupted = workspace_draws('stop', 'protected-mid-turn')
        session.hc('hyprimate:profile', 'start')
        switch(1)
        time.sleep(1.6)
        denied = workspace_draws('stop', 'protected-before-turn')
        if (interrupted.get('shader', 0) != at_revocation or interrupted.get('rotation', 0) or
                settled > 2 or any(denied.values())):
            raise RuntimeError(('Protected scene did not leave ordinary presentation', at_revocation,
                                interrupted, settled, denied))
        observations['protected'] = {'draws_at_revocation': at_revocation, 'interrupted_draws': interrupted,
                                     'pre_admission_draws': denied, 'settled_difference': settled}
        protect(False)
        time.sleep(.2)

    for index, mode in enumerate(MODES):
        base = ('workspace={enabled=true,style="rotation",options={rotation={duration=' +
                str(DURATION) + ',curve="linear",gap_fill_style=' + json.dumps(mode) +
                ',gap_fill_blur=14,gap_fill_color="0xff40235c",keep_overlays_static=false}}')
        routes = ('default', 'zero-explicit-duration') if stock_default and index == 0 else (
            ('default',) if stock_default else ('native', 'package'))
        for route in routes:
            settings = base
            if route == 'package':
                params = {'gap_fill_style': index, 'gap_fill_blur': 14,
                          'gap_fill_color': [64 / 255, 35 / 255, 92 / 255, 1]}
                settings += (',effect=' + json.dumps(str(manifest)) + ',effect_duration=' +
                             str(DURATION) + ',effect_parameters=' + json.dumps(json.dumps(params)))
            elif route == 'zero-explicit-duration':
                settings += missing_effect + ',effect_duration=0'
            else:
                settings += ',effect=""'
            configure(session, settings + '}')
            name = f'{mode}-{route}'
            session.hc('hyprimate:profile', 'start')
            start = time.monotonic()
            switch(2)
            samples = []
            for label, phase in [('early', .23), ('middle', .58), ('late', .87)]:
                wait_from(start, phase)
                receipt = time.monotonic() - start
                frame = session.snap(f'{name}-{label}')
                samples.append({'label': label, 'request_at_s': receipt,
                                'endpoint_distance': [difference(frame, source),
                                                      difference(frame, destination)]})
            start = time.monotonic()
            switch(1)
            wait_from(start, .26)
            receipt = time.monotonic() - start
            returning = session.snap(f'{name}-reversal')
            samples.append({'label': 'reversal', 'request_at_s': receipt,
                            'endpoint_distance': [difference(returning, source),
                                                  difference(returning, destination)]})
            wait_from(start, 1.6)
            final = session.snap(f'{name}-returned')
            draws = workspace_draws('stop', name)
            style = 'rotation' if route == 'native' else 'shader'
            returned = difference(final, source)
            if (draws.get(style, 0) < 30 or any(count for key, count in draws.items() if key != style) or
                    returned > 2 or
                    min(min(sample['endpoint_distance']) for sample in samples) < 3):
                raise RuntimeError(('Rotation did not move and return', name, draws, returned, samples))
            observations[name] = {'drawn_frames': draws, 'samples': samples,
                                  'returned_difference': returned}
    return observations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    route = parser.add_mutually_exclusive_group(required=True)
    route.add_argument('--package', type=Path, help='compare using a pre-retirement plugin')
    route.add_argument('--stock-default', action='store_true')
    route.add_argument('--missing-bundle', action='store_true',
                       help='assert ordinary presentation in a namespace without bundled Rotation')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    package = args.package.resolve(strict=True) if args.package else None
    node = evidence.resolve_render_node(args.render_node)
    if not node.is_char_device():
        parser.error('expected a DRM render character device')
    output = args.output.resolve()
    observations = evidence.session_run(output, plugin, node, 'native',
                                        lambda session: verify(session, package, args.stock_default,
                                                               args.missing_bundle), compute=False)
    observations['plugin_sha256'] = evidence.construction.digest(plugin)
    observations['selector'] = str(package) if package else 'bundled:rotation'
    observations['missing_bundle'] = args.missing_bundle
    if package is not None:
        observations['materials_sha256'] = {
            file.name: evidence.construction.digest(file) for file in sorted(package.parent.iterdir())
            if file.is_file()}
    evidence.save(output / 'observations.json', observations)
    print(f'Rotation evidence written to {output}')


if __name__ == '__main__':
    main()
