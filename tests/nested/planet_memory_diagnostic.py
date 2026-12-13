#!/usr/bin/env python3
"""Sample matched private Planet native/default-package turns; not a peak-memory certification."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import time

import compute_evidence as evidence
from cube_package_evidence import configure
from lava_memory_diagnostic import Sampler, identity, parent_identity, selected_fd, summarize_samples
import planet_package_cost_diagnostic as planet
import smoke_gpu_session
import workspace_live_layers_evidence as layers

PCI = '0000:04:00.0'
DURATION_MS = 600


def run_trial(session, route):
    parent = parent_identity(session)
    hypr = identity(session.hypr_pid)
    hypr['selected_gpu_fds'] = selected_fd(session.hypr_pid, session.gpu)
    if not hypr['selected_gpu_fds']:
        raise RuntimeError('private Hyprland has no selected GPU descriptor')
    result = {'route': route, 'pci': PCI, 'hyprland': hypr, 'kwin': parent,
              'kwin_gpu_ownership_verified': bool(parent['selected_gpu_fds']),
              'memory_scope': ('10 ms target sampled PSS across owned process trees and per-process '
                               'NVML graphics memory; the parent is reported separately. Neither is '
                               'instantaneous peak, style-owned heap, physical VRAM sum or presentation.'),
              'turns': []}
    sampler = Sampler(session, parent)
    sampler.start()
    try:
        monitor = session.monitor()
        active = json.loads(session.hc('-j', 'monitors'))
        if (len(active) != 1 or monitor['name'] != session.output or
                (monitor['width'], monitor['height'], monitor['scale'], monitor['x'], monitor['y']) !=
                (1280, 960, 1, 0, 0)):
            raise RuntimeError(('unexpected private output topology', active))
        result['monitor'] = monitor
        result['active_monitors'] = active
        configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
        session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
                   'hl.animation({leaf="windowsMove",enabled=false}); '
                   'hl.animation({leaf="workspacesIn",enabled=false}); '
                   'hl.animation({leaf="workspacesOut",enabled=false})')
        layer_log = session.out / 'layers.log'
        session.layers = session.start(layer_log, [sys.executable, layers.__file__, '--layers'],
                                       stdin=subprocess.PIPE)
        evidence.until(lambda: layer_log.exists() and '"ready": true' in layer_log.read_text(),
                       session.layers)
        for number, name, x, y in ((2, 'planet-memory-destination', 675, 525),
                                   (1, 'planet-memory-source', 125, 120)):
            planet.switch(session, number)
            session.move(session.open(name), x, y)
        time.sleep(.8)
        clients = json.loads(session.hc('-j', 'clients'))
        expected_clients = {'PaperEvidence-planet-memory-source': 1,
                            'PaperEvidence-planet-memory-destination': 2}
        endpoints = [item for item in clients if item.get('title') in expected_clients and
                     item.get('pid') and session.owns_scene_client(item['pid'])]
        if (len(endpoints) != len(expected_clients) or
                {item['title']: item['workspace']['id'] for item in endpoints} != expected_clients):
            raise RuntimeError(('missing or mismatched owned endpoint clients', endpoints))
        result['endpoint_clients'] = endpoints
        result['layers'] = json.loads(session.hc('-j', 'layers'))
        session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"}); '
                   'hl.animation({leaf="workspacesOut",enabled=true,speed=14,bezier="default"})')
        # Deliberately do not override backend or effect: each plugin's ordinary default is measured.
        settings = ('workspace={enabled=true,style="planet_hop",options={planet_hop={'
                    'curve="linear",duration=600,planet_layout="monitor",'
                    'overlay_mode="hud",window_mode="floating"}}}')
        configure(session, settings)
        options = {key: planet.option(session, 'options:planet_hop:' + key)
                   for key in ('curve', 'duration', 'planet_layout', 'overlay_mode', 'window_mode')}
        expected = {'curve': 'linear', 'duration': DURATION_MS, 'planet_layout': 'monitor',
                    'overlay_mode': 'hud', 'window_mode': 'floating'}
        if any(planet.value(options[key]) != value for key, value in expected.items()):
            raise RuntimeError(('Planet option mismatch', options))
        admission = {key: planet.option(session, key) for key in ('enabled', 'style', 'effect')}
        if not planet.value(admission['enabled']) or planet.value(admission['style']) != 'planet_hop':
            raise RuntimeError(('Planet default style not selected', admission))
        if admission['effect'].get('str', ''):
            raise RuntimeError(('explicit workspace effect is set, not the default', admission))
        result.update(requested_config=settings, options=options, admission=admission)
        evidence.save(session.out / 'configuration.json', result)
        sampler.phase = 'configured'
        time.sleep(.05)
        style = 'planet_hop' if route == 'native' else 'shader'
        for phase, workspace in (('warmup-out', 2), ('warmup-back', 1),
                                 ('turn-out', 2), ('turn-back', 1)):
            previous = session.hc('rollinglog').splitlines()
            session.hc('hyprimate:profile', 'start')
            window_start_ns = time.monotonic_ns()
            sampler.phase = phase
            planet.switch(session, workspace)
            planet.completed(session, workspace, previous)
            sampler.phase = 'between-turns'
            window_end_ns = time.monotonic_ns()
            report = json.loads(session.hc('hyprimate:profile', 'stop'))
            evidence.save(session.out / f'profile-{phase}.json', report)
            rows = [row for row in report['styles'] if row['domain'] == 'workspace' and
                    row['style'] == style and row['operation'] == 'transition']
            other = [row for row in report['styles'] if row['domain'] == 'workspace' and
                     row['style'] != style and row.get('drawn_frames', 0)]
            if len(rows) != 1 or other or rows[0]['drawn_frames'] <= 0:
                raise RuntimeError(('default route did not draw exclusively', phase, rows, other))
            result['turns'].append({'phase': phase, 'destination': workspace, 'landed': True,
                                    'style': style, 'drawn_frames': rows[0]['drawn_frames'],
                                    'window_start_monotonic_ns': window_start_ns,
                                    'window_end_monotonic_ns': window_end_ns,
                                    'window_scope': ('dispatch through observed landing; includes the '
                                                     '0.75 s minimum wait and any polling, not exact active-turn time'),
                                    'profile': f'profile-{phase}.json'})
        sampler.phase = 'settled'
        time.sleep(.2)
    finally:
        sampler.stop()
    result['samples'] = str(sampler.path)
    result['sampled_maxima_by_phase'] = summarize_samples(sampler.path, (session.hypr_pid, parent['pid']))
    limitations = []
    for phase in ('turn-out', 'turn-back'):
        item = result['sampled_maxima_by_phase'].get(phase)
        if not item or not item['samples'] or item['sampled_max_sum_pss_bytes'] is None:
            limitations.append(f'{phase}: sampled process-tree PSS unavailable')
        if not item or item['graphics'][str(session.hypr_pid)]['sampled_max_bytes'] is None:
            limitations.append(f'{phase}: private Hyprland graphics-memory samples unavailable')
        if not item or item['graphics'][str(parent['pid'])]['sampled_max_bytes'] is None:
            limitations.append(f'{phase}: private KWin graphics-memory samples unavailable or not attributable')
    result['limitations'] = limitations
    result['status'] = 'limitation' if limitations else 'observed, not a peak-memory certification'
    return result


def validate_bundle(bundle):
    root = (bundle / 'planet-hop').resolve(strict=True)
    if not root.is_relative_to(bundle) or not root.is_dir():
        raise ValueError('Planet directory escapes the installed bundle')
    manifest = (root / 'effect-wide-live-layers.json').resolve(strict=True)
    if not manifest.is_relative_to(root) or not manifest.is_file():
        raise ValueError('wide live-layer manifest escapes the Planet bundle or is not a file')
    data = json.loads(manifest.read_text())
    if not isinstance(data, dict) or not isinstance(data.get('passes'), list) or not data['passes']:
        raise ValueError('wide live-layer manifest has no passes')
    capture = data.get('workspace_capture')
    if (not isinstance(capture, dict) or capture.get('profile') != 'scene_stack' or
            capture.get('scene') != 'planet_hop' or capture.get('live_layers') is not True):
        raise ValueError('wide live-layer manifest does not select the live Planet scene stack')
    if any(not isinstance(item, dict) or not item.get('name') or item.get('phase') != 'render' or
           not isinstance(item.get('fragment'), str) or not item['fragment'] for item in data['passes']):
        raise ValueError('wide live-layer manifest has an invalid render pass')
    paths = set(data.get('helpers', []))

    def collect(value):
        if isinstance(value, dict):
            for key, item in value.items():
                if key in ('path', 'vertex', 'fragment') and isinstance(item, str):
                    paths.add(item)
                else:
                    collect(item)
        elif isinstance(value, list):
            for item in value:
                collect(item)

    collect(data)
    for name in paths:
        path = Path(name)
        if path.is_absolute() or '..' in path.parts:
            raise ValueError(f'unsafe Planet asset path: {name}')
        actual = (root / path).resolve(strict=True)
        if not actual.is_relative_to(root) or not actual.is_file():
            raise ValueError(f'Planet asset is not a regular bundle file: {name}')
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--private-lib', type=Path, required=True)
    parser.add_argument('--bundle-root', type=Path, required=True)
    parser.add_argument('--pci', default=PCI)
    args = parser.parse_args()
    if args.pci != PCI:
        parser.error(f'only the explicitly authorized PCI {PCI} is permitted')
    for plugin in (args.native_plugin, args.plugin):
        if not plugin.is_file():
            parser.error(f'plugin must be a regular file: {plugin}')
    if not args.private_lib.is_dir() or not (args.bundle_root / 'planet-hop').is_dir():
        parser.error('private library and installed Planet bundle directories are required')
    native = args.native_plugin.resolve(strict=True)
    candidate = args.plugin.resolve(strict=True)
    private_lib = args.private_lib.resolve(strict=True)
    bundle = args.bundle_root.resolve(strict=True)
    try:
        manifest = validate_bundle(bundle)
    except (OSError, ValueError, TypeError) as error:
        parser.error(f'invalid installed Planet bundle: {error}')
    native_sha = evidence.construction.digest(native)
    if native_sha != '1621525d81021ba5a5890a8d33a3e04f606cbbf7dc53ff44dd4454d47acabdc7':
        parser.error('native plugin is not the frozen 16215 reference')
    candidate_sha = evidence.construction.digest(candidate)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    provenance = {'pci': PCI, 'private_lib': str(private_lib), 'bundle_root': str(bundle),
                  'selected_manifest': str(manifest),
                  'plugins': {'native': str(native), 'package': str(candidate)},
                  'plugin_sha256': {'native': native_sha, 'package': candidate_sha},
                  'planet_assets_sha256': {
                      str(p.relative_to(bundle)): evidence.construction.digest(p)
                      for p in sorted((bundle / 'planet-hop').rglob('*')) if p.is_file()},
                  'sequence': ['native', 'package', 'native', 'package'],
                  'scope': ('Private 1280x960 monitor/floating 600 ms turns, sampled 10 ms target. '
                            'Turn samples cover dispatch through observed landing, including at least '
                            '0.75 s wait and any polling; not exact active-turn intervals. Not an '
                            'instantaneous peak, physical style heap, physical VRAM sum, physical '
                            'presentation or timing benchmark.')}
    evidence.save(out / 'provenance.json', provenance)
    results = []
    for index, route in enumerate(provenance['sequence'], 1):
        plugin = native if route == 'native' else candidate
        folder = out / f'{index}-{route}'
        result = smoke_gpu_session.session_run(
            folder, plugin, lambda session, route=route: run_trial(session, route),
            private_lib=private_lib, bundle_root=bundle, child_env={}, pci=PCI)
        result['plugin_sha256'] = provenance['plugin_sha256'][route]
        evidence.save(folder / 'observations.json', result)
        results.append(result)
    reference = {key: planet.value(value) for key, value in results[0]['options'].items()}
    geometry = sorted((item['title'], item['workspace']['id'], item['at'], item['size'])
                      for item in results[0]['endpoint_clients'])
    for result in results[1:]:
        if {key: planet.value(value) for key, value in result['options'].items()} != reference:
            raise RuntimeError('effective Planet options differ across trials')
        if sorted((item['title'], item['workspace']['id'], item['at'], item['size'])
                  for item in result['endpoint_clients']) != geometry:
            raise RuntimeError('endpoint client geometries differ across trials')
    evidence.save(out / 'observations.json', {
        'trials': results, 'scope': provenance['scope'],
        'sampled_comparison': [
            {'route': result['route'], 'status': result['status'],
             'turns': {phase: result['sampled_maxima_by_phase'].get(phase)
                       for phase in ('turn-out', 'turn-back')}} for result in results],
        'retirement_qualified': False})
    print(f'Planet sampled memory observations written to {out}; not a peak certification.')


if __name__ == '__main__':
    main()
