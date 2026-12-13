#!/usr/bin/env python3
"""Bounded private-output Planet cost diagnostic; not a retirement benchmark."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import time

import compute_evidence as evidence
from cube_package_evidence import configure
import smoke_gpu_session
import workspace_live_layers_evidence as layers

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / 'effects/planet-hop/effect-wide-live-layers.json'
PCI = '0000:04:00.0'
DURATION_MS = 600
PLANET_OPTIONS = (
    'backend', 'window_mode', 'overlay_mode', 'planet_layout', 'duration', 'curve',
    'live_boundary', 'sampling_quality', 'planet_size', 'planet_separation',
    'solar_vertical_spread', 'solar_background_scale', 'planet_coverage', 'elevation',
    'fade', 'rotation_enabled', 'rotation_limit', 'stars_enabled', 'star_density',
    'star_parallax', 'atmosphere_enabled', 'atmosphere_intensity',
    'atmosphere_thickness', 'lighting_enabled', 'light_direction_x',
    'light_direction_y', 'light_direction_z', 'night_brightness',
    'indirect_brightness', 'clouds_enabled', 'cloud_coverage', 'cloud_opacity',
    'cloud_speed', 'depth_enabled', 'depth_strength', 'depth_source',
)


def option(session, path):
    return json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:workspace:' + path))


def value(receipt):
    return next((receipt[key] for key in ('str', 'bool', 'int', 'float') if key in receipt), None)


def switch(session, number):
    session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
    evidence.until(lambda: json.loads(session.hc('-j', 'activeworkspace'))['id'] == number,
                   session.hypr)


def completed(session, workspace, previous):
    # The landed receipt is emitted only after the endpoint was actually drawn.
    time.sleep(.75)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and session.hypr.poll() is None:
        text = session.hc('rollinglog')
        current = text.splitlines()
        overlap = min(len(previous), len(current))
        while overlap and previous[-overlap:] != current[:overlap]:
            overlap -= 1
        fresh = current[overlap:]
        if any('[hyprimate] workspace landed monitor=' + session.output in line for line in fresh):
            if json.loads(session.hc('-j', 'activeworkspace'))['id'] != workspace:
                raise RuntimeError('landed on a different workspace')
            return
        time.sleep(.05)
    raise RuntimeError(f'no completed workspace landing for workspace {workspace}')


def selected_frames(report, row):
    timing = report.get('output_timing', {})
    if not timing.get('enabled'):
        raise RuntimeError('output timing was not enabled at process start')
    monitors = timing.get('monitors', [])
    if len(monitors) != 1:
        raise RuntimeError(('expected one measured output', monitors))
    first, last = row.get('first_draw_monotonic_ns'), row.get('last_draw_monotonic_ns')
    if first is None or last is None or first >= last:
        raise RuntimeError('missing draw interval timestamps')
    frames = [frame for frame in monitors[0]['frames']
              if frame['start_monotonic_ns'] >= first and frame['end_monotonic_ns'] <= last
              and frame['end_monotonic_ns'] > frame['start_monotonic_ns']
              and frame['total_wall_ns'] > 0]
    if len(frames) < 4:
        raise RuntimeError(('not enough complete output frames in draw interval', len(frames)))
    # Four distinct, evenly spaced observations per leg, eight per trial.
    return [frames[i * (len(frames) - 1) // 3] for i in range(4)]


def trial(session, route):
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
    switch(session, 2)
    session.move(session.open('planet-cost-destination'), 675, 525)
    switch(session, 1)
    session.move(session.open('planet-cost-source'), 125, 120)
    time.sleep(.8)
    clients = json.loads(session.hc('-j', 'clients'))
    endpoints = [item for item in clients if item.get('pid') == session.scene.pid and
                 item.get('title') in ('PaperEvidence-planet-cost-source',
                                       'PaperEvidence-planet-cost-destination')]
    if len(endpoints) != 2 or {item['workspace']['id'] for item in endpoints} != {1, 2}:
        raise RuntimeError(('missing static endpoint clients', endpoints))
    # Restore workspace timing before configuring the style; otherwise duration can latch disabled.
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"}); '
               'hl.animation({leaf="workspacesOut",enabled=true,speed=14,bezier="default"})')
    common = ('workspace={enabled=true,style="planet_hop",options={planet_hop={'
              'curve="linear",duration=600,planet_layout="monitor",'
              'overlay_mode="hud",window_mode="floating"}}')
    choice = (',effect=' + json.dumps(str(MANIFEST)) + ',effect_duration=600'
              if route == 'package' else ',effect=""')
    configure(session, common + choice + '}')
    config = {name: option(session, 'options:planet_hop:' + name) for name in PLANET_OPTIONS}
    admission = {name: option(session, name) for name in ('enabled', 'effect', 'effect_duration')}
    expected = {'window_mode': 'floating', 'overlay_mode': 'hud', 'planet_layout': 'monitor',
                'duration': DURATION_MS, 'curve': 'linear'}
    if any(value(config[key]) != wanted for key, wanted in expected.items()):
        raise RuntimeError(('Planet configuration mismatch', config))
    if not value(admission['enabled']) or value(admission['effect']) != (str(MANIFEST) if route == 'package' else ''):
        raise RuntimeError(('workspace route configuration mismatch', admission))
    if route == 'package' and value(admission['effect_duration']) != DURATION_MS:
        raise RuntimeError(('workspace package duration mismatch', admission))
    monitor = session.monitor()
    if (monitor['width'], monitor['height'], monitor['scale']) != (1280, 960, 1):
        raise RuntimeError(('unexpected output geometry', monitor))
    result = {'route': route, 'requested_config': common + choice + '}', 'options': config,
              'admission': admission, 'monitor': monitor, 'endpoint_clients': endpoints,
              'layers': json.loads(session.hc('-j', 'layers')),
              'animations': json.loads(session.hc('-j', 'animations')), 'legs': []}
    evidence.save(session.out / 'configuration.json', result)
    expected_style = 'shader' if route == 'package' else 'planet_hop'
    for name, destination in (('outward', 2), ('return', 1)):
        previous = session.hc('rollinglog').splitlines()
        session.hc('hyprimate:profile', 'start')
        switch(session, destination)
        completed(session, destination, previous)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / f'profile-{name}.json', report)
        rows = [r for r in report['styles'] if r['domain'] == 'workspace' and
                r['style'] == expected_style and r['operation'] == 'transition']
        others = [r for r in report['styles'] if r['domain'] == 'workspace' and
                  r['style'] != expected_style and r.get('drawn_frames', 0)]
        if len(rows) != 1 or others or rows[0]['drawn_frames'] < 8:
            raise RuntimeError(('wrong or insufficient workspace effect frames', rows, others))
        if report.get('dropped_style_samples') or report.get('dropped_monitor_samples'):
            raise RuntimeError('profile lost style or monitor observations')
        result['legs'].append({'name': name, 'destination_workspace': destination,
                               'completed_landing': True, 'style_row': rows[0],
                               'gpu_status': report.get('gpu_status'),
                               'gpu_disjoint_events': report.get('gpu_disjoint_events'),
                               'gpu_dropped_samples': report.get('gpu_dropped_samples'),
                               'selected_output_frames': selected_frames(report, rows[0]),
                               'raw_profile': f'profile-{name}.json'})
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, required=True)
    parser.add_argument('--private-lib', type=Path, required=True)
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    native = args.native_plugin.resolve(strict=True)
    private_lib = args.private_lib.resolve(strict=True)
    manifest = MANIFEST.resolve(strict=True)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    provenance = {'pci': PCI, 'plugins': {'native': str(native), 'package': str(plugin)},
                  'plugin_sha256': {'native': evidence.construction.digest(native),
                                    'package': evidence.construction.digest(plugin)},
                  'manifest': str(manifest),
                  'package_sha256': {str(p): evidence.construction.digest(p)
                                     for p in sorted(manifest.parent.iterdir()) if p.is_file()},
                  'private_lib': str(private_lib), 'duration_ms_per_leg': DURATION_MS,
                  'schedule': ['native-a', 'package-a', 'native-b', 'package-b'],
                  'scope': 'Bounded diagnostic only; no 3% confidence interval or retirement decision.',
                  'output_scope': ('Output frames are bounded by first and last effect draw timestamps, '
                      'not individually proven to contain an effect draw. Output timing includes other '
                      'compositor work and excludes earlier renderMonitor and later commit/presentation; '
                      'initial and terminal glFinish perturb execution. Times are nanoseconds.'),
                  'route_scope': ('Native and package style draw scopes differ; raw style CPU/GPU series '
                      'are not directly comparable. Terminal finish wall is not GPU-only duration. '
                      'Unavailable or disjoint GPU queries are not zero cost.')}
    evidence.save(out / 'provenance.json', provenance)
    results = []
    for label, route in (('native-a', 'native'), ('package-a', 'package'),
                         ('native-b', 'native'), ('package-b', 'package')):
        result = smoke_gpu_session.session_run(out / label, native if route == 'native' else plugin,
            lambda session, route=route: trial(session, route), private_lib=private_lib,
            child_env={'HYPRIMATE_OUTPUT_TIMING': '1'}, pci=PCI)
        evidence.save(out / label / 'result.json', result)
        results.append(result)
    reference = {key: value(receipt) for key, receipt in results[0]['options'].items()}
    if any({key: value(receipt) for key, receipt in result['options'].items()} != reference
           for result in results[1:]):
        raise RuntimeError('effective Planet options differ between trials; inspect saved results')
    def endpoint_geometry(result):
        return sorted((item['title'], item['workspace']['id'], tuple(item['at']),
                       tuple(item['size'])) for item in result['endpoint_clients'])
    geometry = endpoint_geometry(results[0])
    if any(endpoint_geometry(result) != geometry for result in results[1:]):
        raise RuntimeError('endpoint client geometries differ between trials; inspect saved results')
    evidence.save(out / 'summary.json', {'trials': results, 'native_aa': ['native-a', 'native-b'],
        'paired_ab': [['native-a', 'package-a'], ['native-b', 'package-b']],
        'style_scope_comparable': False, 'retirement_qualified': False})
    print(f'Planet private-output diagnostic written to {out}; not a retirement qualification.')


if __name__ == '__main__':
    main()
