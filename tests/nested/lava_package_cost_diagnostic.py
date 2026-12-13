#!/usr/bin/env python3
"""Alternating private-output Lava native/package frame-cost diagnostic.

Each arm runs in a fresh private compositor on the selected GPU. Output timing
uses whole-output thread CPU and wall time for frames inside the route's first-to-
last draw interval. Those values are not GPU-only or physical-presentation timings.
"""
import argparse
import json
from pathlib import Path
import statistics
import time

import compute_evidence as evidence
from cube_package_evidence import configure
import lava_cutover_evidence as lava
import smoke_gpu_session

PCI = '0000:04:00.0'
DURATION_MS = 600
WINDOWS = ((12, 675, 525), (11, 125, 120))
TURNS = (('warmup-out', 12), ('warmup-back', 11),
         ('out-1', 12), ('back-1', 11), ('out-2', 12), ('back-2', 11))
METRICS = ('thread_cpu_ns', 'total_wall_ns')


def route_frames(report, style):
    rows = [row for row in report.get('styles', []) if row.get('domain') == 'workspace'
            and row.get('style') == style and row.get('drawn_frames', 0) > 0]
    others = [row for row in report.get('styles', []) if row.get('domain') == 'workspace'
              and row.get('style') != style and row.get('drawn_frames', 0) > 0]
    if len(rows) != 1 or others:
        raise RuntimeError(f'expected exclusive {style} workspace draws: {rows} {others}')
    row = rows[0]
    first, last = row.get('first_draw_monotonic_ns'), row.get('last_draw_monotonic_ns')
    if first is None or last is None or first >= last:
        raise RuntimeError('missing draw interval timestamps')
    timing = report.get('output_timing', {})
    if not timing.get('enabled'):
        raise RuntimeError('output timing was not enabled at process start')
    monitors = timing.get('monitors', [])
    if len(monitors) != 1:
        raise RuntimeError(f'expected one measured output, got {len(monitors)}')
    frames = [frame for frame in monitors[0]['frames']
              if frame['start_monotonic_ns'] >= first and frame['end_monotonic_ns'] <= last
              and all(frame.get(key, 0) > 0 for key in METRICS)]
    if len(frames) < 8:
        raise RuntimeError(f'too few complete output frames in the draw interval: {len(frames)}')
    if report.get('dropped_style_samples') or report.get('dropped_monitor_samples'):
        raise RuntimeError('profile dropped style or monitor observations')
    return row, frames


def trial(session, manifest, route, mode):
    session.hc('eval', lava.monitor_rule(session))
    evidence.until(lambda: (m := session.monitor()) and (m['width'], m['height']) == (1280, 960), session.hypr)
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false,speed=6,bezier="default"})')
    for number, x, y in WINDOWS:
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
        session.move(session.open(f'lava-cost-{number}'), x, y)
    behavior = 'burn_up' if mode == 'burn-up' else 'melt_with_workspace'
    settings = ('workspace={enabled=true,style="lava",options={lava={variant="crust_plates",'
                + 'window_behavior=' + json.dumps(behavior) + '}}')
    if route == 'package':
        settings += (f',effect={json.dumps(str(manifest))},effect_duration={DURATION_MS},effect_parameters='
                     + json.dumps(json.dumps({'variant': lava.VARIANTS.index('crust_plates')})))
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=6,bezier="default"})')
    configure(session, settings + '}')
    time.sleep(.05)
    receipt = lava.configuration_receipt(session)
    selected = receipt['options']['plugin:hyprimate:workspace:effect'].get('str', '')
    if selected != (str(manifest) if route == 'package' else ''):
        raise RuntimeError('unexpected workspace effect selection')
    # 'default' selects no effect: a package-only build must route the bundle.
    style = 'lava' if route == 'native' else 'shader'
    legs = []
    for name, destination in TURNS:
        session.hc('hyprimate:profile', 'start')
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{destination}"}})')
        time.sleep(.9)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / f'profile-{name}.json', report)
        if lava.active(session) != destination:
            raise RuntimeError(f'{name}: did not land on workspace {destination}')
        row, frames = route_frames(report, style)
        if name.startswith('warmup'):
            continue
        legs.append({'name': name, 'destination': destination, 'drawn_frames': row['drawn_frames'],
                     'gpu_status': report.get('gpu_status'), 'frames': frames})
    return {'route': route, 'mode': mode, 'style': style, 'configuration': receipt,
            'monitor': session.monitor(), 'legs': legs}


def summarize(trial_result):
    frames = [frame for leg in trial_result['legs'] for frame in leg['frames']]
    out = {'frames': len(frames)}
    for key in METRICS:
        values = sorted(frame[key] / 1e6 for frame in frames)
        out[key] = {'mean_ms': statistics.fmean(values), 'p50_ms': statistics.median(values),
                    'p95_ms': values[min(len(values) - 1, round(.95 * (len(values) - 1)))]}
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True, help='plugin that still carries native Lava')
    parser.add_argument('--private-lib', type=Path, required=True)
    parser.add_argument('--bundle-root', type=Path)
    parser.add_argument('--mode', choices=('melt', 'burn-up'), default='melt')
    parser.add_argument('--default-witness', action='store_true',
                        help='one arm with no effect override; requires the installed bundle root')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    manifest = (evidence.ROOT / 'effects' / 'lava' / (args.mode + '.json')).resolve(strict=True)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    summaries = {}
    if args.default_witness:
        if not args.bundle_root:
            raise SystemExit('--default-witness requires --bundle-root')
        result = smoke_gpu_session.session_run(
            out / 'default', plugin, lambda session: trial(session, manifest, 'default', args.mode),
            private_lib=args.private_lib.resolve(strict=True), child_env={'HYPRIMATE_OUTPUT_TIMING': '1'},
            pci=PCI, bundle_root=args.bundle_root)
        evidence.save(out / 'default' / 'result.json', result)
        evidence.save(out / 'summary.json', {
            'pci': PCI, 'plugin_sha256': evidence.construction.digest(plugin), 'mode': args.mode,
            'bundle_root': str(args.bundle_root), 'default_route': summarize(result)})
        print(json.dumps({'out': str(out), 'default_route': summarize(result)}, indent=1))
        return
    for label in ('native-a', 'package-a', 'native-b', 'package-b'):
        route = label.split('-')[0]
        result = smoke_gpu_session.session_run(
            out / label, plugin, lambda session, route=route: trial(session, manifest, route, args.mode),
            private_lib=args.private_lib.resolve(strict=True), child_env={'HYPRIMATE_OUTPUT_TIMING': '1'},
            pci=PCI, **({'bundle_root': args.bundle_root} if args.bundle_root else {}))
        evidence.save(out / label / 'result.json', result)
        summaries[label] = summarize(result)

    def ratio(a, b, key, stat):
        return summaries[b][key][stat] / summaries[a][key][stat]

    comparison = {f'{key}.{stat}': {'native_aa': ratio('native-a', 'native-b', key, stat),
                                    'pair_a': ratio('native-a', 'package-a', key, stat),
                                    'pair_b': ratio('native-b', 'package-b', key, stat)}
                  for key in METRICS for stat in ('mean_ms', 'p50_ms', 'p95_ms')}
    evidence.save(out / 'summary.json', {
        'pci': PCI, 'plugin': str(plugin), 'plugin_sha256': evidence.construction.digest(plugin),
        'manifest': str(manifest), 'manifest_sha256': evidence.construction.digest(manifest),
        'mode': args.mode, 'duration_ms': DURATION_MS, 'summaries': summaries, 'ratios': comparison,
        'scope': 'Whole-output thread CPU and wall time per frame in the route draw interval; '
                 'not GPU-only, not physical presentation, not a confidence interval.'})
    print(json.dumps({'out': str(out), 'ratios': comparison}, indent=1))


if __name__ == '__main__':
    main()
