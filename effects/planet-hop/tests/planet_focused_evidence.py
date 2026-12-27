#!/usr/bin/env python3
"""Exercise all focused Planet window/shell variants in a private compositor."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import time

from PIL import ImageChops

_NESTED_DIR = str(Path(__file__).resolve().parents[3] / 'tests' / 'nested')
if _NESTED_DIR not in sys.path:
    sys.path.insert(0, _NESTED_DIR)

import compute_evidence as evidence
from nested_session import configure, difference
import workspace_live_layers_evidence as live
import workspace_stack_evidence as stack
import smoke_gpu_session

DURATION_MS = 2000
PACKAGE = Path(__file__).resolve().parents[3] / 'effects/planet-hop/planet-hop/effect.json'


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def resolve_plugin(parser, path, option):
    try:
        plugin = path.resolve(strict=True)
    except OSError as error:
        parser.error(f'{option}: {error}')
    if not plugin.is_file():
        parser.error(f'{option} must be a regular file: {plugin}')
    return plugin


def scene_topology(session, roles):
    clients = json.loads(session.hc('-j', 'clients'))
    result = []
    for role in roles:
        rows = [c for c in clients if c.get('title') == 'PaperEvidence-' + role]
        if len(rows) != 1:
            raise RuntimeError(('missing or duplicate scene role', role, rows))
        c = rows[0]
        result.append({'role': role, 'class': c.get('class'), 'initialClass': c.get('initialClass'),
                       'at': c['at'], 'size': c['size'], 'workspace': c['workspace']['id']})
    return result


def effective_config(session):
    names = ('enabled', 'effect', 'effect_duration', 'effect_parameters', 'options:planet_hop:curve',
             'options:planet_hop:duration', 'options:planet_hop:planet_layout',
             'options:planet_hop:overlay_mode', 'options:planet_hop:window_mode')
    return {name: json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:workspace:' + name))
            for name in names}


def option_value(receipt):
    return next((receipt[key] for key in ('str', 'bool', 'int', 'float') if key in receipt), None)


def common_config(config):
    return {k: option_value(v) for k, v in config.items() if k not in ('effect', 'effect_duration', 'effect_parameters')}


def validate_config(config, *, route, selector, layout, overlay, windows, duration,
                    package_mode='explicit'):
    if package_mode not in ('explicit', 'automatic'):
        raise ValueError(('invalid package mode', package_mode))
    automatic = route == 'package' and package_mode == 'automatic'
    expected = {'enabled': True, 'effect': str(selector) if route == 'package' and not automatic else '',
                'options:planet_hop:curve': 'linear', 'options:planet_hop:duration': duration,
                'options:planet_hop:planet_layout': layout, 'options:planet_hop:overlay_mode': overlay,
                'options:planet_hop:window_mode': windows}
    if route == 'package':
        expected['effect_duration'] = 600 if automatic else duration
    if automatic:
        expected['effect_parameters'] = '{}'
    actual = {key: option_value(config[key]) for key in expected}
    if actual != expected:
        raise RuntimeError(('effective Planet configuration mismatch', route, expected, actual))


def verify(session, selector, hud=False, window_mode=None, *, route):
    def switch(workspace):
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{workspace}"}})')
        evidence.until(lambda: json.loads(session.hc('-j', 'activeworkspace'))['id'] == workspace,
                       session.hypr)

    configure(session, 'window={enabled=false},workspace={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    layer_log = session.out / 'planet-layers.log'
    layer_client = live.__file__ if hud else stack.__file__
    session.layers = session.start(layer_log, [sys.executable, layer_client, '--layers'],
                                   stdin=subprocess.PIPE)
    evidence.until(lambda: '"ready": true' in layer_log.read_text(), session.layers)
    if hud:
        stack.set_layers(session, bottom=live.OLD_BOTTOM, top=live.OLD_TOP)
    else:
        stack.set_layers(session, wallpaper=(.08, .20, .72), bottom=(.95, .16, .10, .55),
                         top=(.10, .90, .26, .45))
    endpoints = {}
    for workspace, pos in ((2, (775, 615)), (1, (85, 70))):
        switch(workspace)
        session.move(session.open(f'planet-source-{workspace}', image=True), *pos)
        session.move(session.open(f'planet-overlap-{workspace}'), pos[0] - 30, pos[1] - 25)
        time.sleep(.8)
        endpoints[workspace] = session.snap(f'flat-{workspace}')
    require(difference(endpoints[1], endpoints[2]) > 5, 'expected visually distinct workspace endpoints')
    topology = scene_topology(session, ('planet-source-1', 'planet-overlap-1', 'planet-source-2', 'planet-overlap-2'))
    configs = {}
    observations = {}
    for overlay in (('hud',) if hud else ('fade', 'world')):
        for windows in ((window_mode,) if window_mode else ('surface', 'fade')):
            for route in (route,):
                mode = f'{overlay}-{windows}-{route}'
                expected = 'shader' if route == 'package' else 'planet_hop'
                options = (f'curve=\"linear\",duration={DURATION_MS},planet_layout=\"focused\",'
                           f'overlay_mode=\"{overlay}\",window_mode=\"{windows}\"')
                settings = ('workspace={enabled=true,style=\"planet_hop\",'
                            f'options={{planet_hop={{{options}}}}}')
                if route == 'package':
                    params = json.dumps({'overlay_world': overlay == 'world', 'window_fade': windows == 'fade'})
                    settings += (',effect=' + json.dumps(selector) + ',effect_duration=' + str(DURATION_MS) +
                                 ',effect_parameters=' + json.dumps(params))
                else:
                    settings += ',effect=""'
                configure(session, settings + '}')
                configs[f'{overlay}-{windows}'] = effective_config(session)
                validate_config(configs[f'{overlay}-{windows}'], route=route, selector=selector,
                                layout='focused', overlay=overlay, windows=windows, duration=DURATION_MS)
                turns = []
                for workspace in (2, 1):
                    session.hc('hyprimate:profile', 'start')
                    start_receipt = len(stack.presented(session)) if route == 'package' else 0
                    started = time.monotonic()
                    switch(workspace)
                    time.sleep(.36)
                    early = session.snap(f'{mode}-to-{workspace}-early')
                    if hud:
                        stack.set_layers(session, bottom=live.NEW_BOTTOM, top=live.NEW_TOP)
                    time.sleep(.24)
                    later = session.snap(f'{mode}-to-{workspace}-later')
                    report = json.loads(session.hc('hyprimate:profile', 'stop'))
                    draws = {row['style']: row['drawn_frames'] for row in report['styles']
                             if row['domain'] == 'workspace' and row['drawn_frames']}
                    require(set(draws) == {expected} and draws[expected] > 4,
                            (mode, workspace, 'missing or substituted workspace owner', draws))
                    require(difference(early, later) > 1 and
                            min(difference(early, endpoint) for endpoint in endpoints.values()) > 3,
                            (mode, workspace, 'no distinct intermediate motion'))
                    receipts = stack.presented(session)[start_receipt:] if route == 'package' else []
                    if route == 'package':
                        # The logfile may flush the preceding turn's tail after
                        # its endpoint is already visible. Select the new turn
                        # by its authored phase-zero receipt, not the tail count.
                        starts = [i for i, row in enumerate(receipts) if row['progress'] == 0]
                        require(len(starts) == 1, (mode, workspace, 'expected one new authored turn', starts))
                        receipts = receipts[starts[0]:]
                        require(receipts and len({(r['generation'], r['source'], r['destination'], r['direction'])
                                                  for r in receipts}) == 1 and
                                receipts[-1]['progress'] > receipts[0]['progress'],
                                (mode, workspace, 'missing continuous authored turn', receipts))
                    repaint = live.assert_repaint(early, later) if hud else None
                    if hud:
                        require(min(live.world_difference(later, endpoint) for endpoint in endpoints.values()) > 3,
                                (mode, workspace, 'no motion outside the replayed shells'))
                        stack.set_layers(session, bottom=live.OLD_BOTTOM, top=live.OLD_TOP)
                    # A forward turn can show endpoint pixels before the
                    # compositor gives up ownership; do not retarget that turn.
                    time.sleep(max(0, started + DURATION_MS / 1000 + .2 - time.monotonic()))

                    def settled():
                        frame = session.snap(f'{mode}-to-{workspace}-settled')
                        return frame if not ImageChops.difference(frame, endpoints[workspace]).getbbox() else None

                    evidence.until(settled, session.hypr)
                    turns.append(dict(workspace=workspace, drawn_frames=draws[expected],
                                      exact_endpoint=True, receipts=receipts, repaint=repaint))
                observations[mode] = turns
    return dict(modes=observations, topology=topology, effective_configs=configs, effect=selector, version=json.loads(session.hc('-j', 'version')),
                scope='Private forward and reverse lifecycle and exact endpoints; sampling not phase-matched.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, required=True)
    parser.add_argument('--private-lib', type=Path, required=True)
    parser.add_argument('--pci', default=smoke_gpu_session.DEFAULT_PCI)
    parser.add_argument('--effect', help='Manifest path or installed bundled selector')
    parser.add_argument('--hud', action='store_true', help='Verify stationary, repainting live shells')
    parser.add_argument('--window-mode', choices=('surface', 'fade'), help='Run one window mode')
    args = parser.parse_args()
    selector = args.effect or str(PACKAGE.with_name('effect-live-layers.json') if args.hud else PACKAGE)
    plugins = {'native': resolve_plugin(parser, args.native_plugin, '--native-plugin'),
               'package': resolve_plugin(parser, args.plugin, '--plugin')}
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    results = {}
    for route, plugin in plugins.items():
        results[route] = smoke_gpu_session.session_run(
            output / route, plugin, lambda session: verify(session, selector, args.hud, args.window_mode, route=route),
            private_lib=args.private_lib, child_env={}, pci=args.pci)
        results[route]['plugin_sha256'] = evidence.construction.digest(plugin)
        results[route]['plugin'] = str(plugin)
        evidence.save(output / route / 'observations.json', results[route])
    if results['native']['topology'] != results['package']['topology']:
        raise RuntimeError(('native/package client topology mismatch', results['native']['topology'], results['package']['topology']))
    native_configs = results['native']['effective_configs']
    package_configs = results['package']['effective_configs']
    if set(native_configs) != set(package_configs) or any(
            common_config(native_configs[k]) != common_config(package_configs[k]) for k in native_configs):
        raise RuntimeError(('native/package effective configuration mismatch', native_configs, package_configs))
    evidence.save(output / 'observations.json', {'routes': results})
    print(f'Focused Planet evidence written to {args.output}', flush=True)


if __name__ == '__main__':
    main()
