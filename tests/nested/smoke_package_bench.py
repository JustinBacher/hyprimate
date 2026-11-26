#!/usr/bin/env python3
"""Collect private paired timing diagnostics for Smoke Open, Move and Bottom Close.

Each independent pair uses one fresh compositor for interleaved native/native
controls and native/package observations. Results are diagnostic, not a claim
of universal end-to-end performance or qualification.
"""
import argparse
import fcntl
import json
from pathlib import Path
import sys
import time

import compute_evidence as evidence
from cube_package_evidence import configure
from smoke_native_evidence import smoke_settings
from workspace_package_bench import MIN_PAIRS, MIN_SAMPLES, compare


GROUPS = ('control_a', 'control_b', 'native', 'package')
PHASES = {'open': ('shared', 1400, 'inside', 0),
          'close': ('close', 1600, 'bottom', 2),
          'move': ('shared', 1400, 'inside', 0)}
MOVE_TARGET = (135, 305)
GEOMETRY = {'size': [440, 300]}
SETTLE_SECONDS = 2.35
PROFILE_SECONDS = 2.35
METRICS = ('submission', 'gpu', 'draw_intervals',
           'presentation_intervals', 'presentation_callback_intervals')
CADENCE_METRICS = METRICS[2:]


def route_settings(manifest, phase, route):
    direction = PHASES[phase][3]
    return smoke_settings(None if route == 'native' else manifest,
                          None if route == 'native' else direction)


def configure_route(session, manifest, phase, route):
    # Keep both routes on the same native Smoke style and use equivalent,
    # deterministic transition choices for each separately measured phase.
    settings = route_settings(manifest, phase, route)
    configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",' + settings + '}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false})')


def size(client):
    return {'size': client['size']} if client else None


def prepare_window(session, ident):
    client = session.open(ident)
    actual = size(client)
    if actual != GEOMETRY:
        raise RuntimeError(('Smoke client geometry mismatch', actual, GEOMETRY))
    return client


def sweep(session, client, target, count=10):
    # The same programmatic translation as smoke_native_evidence.py: window
    # movement animation is disabled, so each request is one deterministic step.
    selector = 'window="address:' + client['address'] + '"'
    start = client['at']
    for step in range(1, count + 1):
        x, y = (round(a + (b - a) * step / count) for a, b in zip(start, target))
        session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},'
                           f'relative=false,{selector}}})).ok)')
        time.sleep(.022)


def measured_transition(session, manifest, phase, route, out):
    profile_path = out / 'profile.json'
    log_start = session.instance_log.stat().st_size

    if phase == 'open':
        ident = 'smoke-bench-open'
        if session.lookup(ident):
            session.close(ident)
        session.hc('hyprimate:profile', 'start')
        request_ns = time.monotonic_ns()
        session.send('open', ident, width=440, height=300, construction='light')
    elif phase == 'move':
        ident = 'smoke-bench-move'
        prepare_window(session, ident)
        time.sleep(SETTLE_SECONDS)
        client = session.lookup(ident)
        session.hc('hyprimate:profile', 'start')
        request_ns = time.monotonic_ns()
        sweep(session, client, MOVE_TARGET)
    else:
        ident = 'smoke-bench-close'
        prepare_window(session, ident)
        time.sleep(SETTLE_SECONDS)
        session.hc('hyprimate:profile', 'start')
        request_ns = time.monotonic_ns()
        session.send('close', ident)

    deadline = request_ns / 1e9 + PROFILE_SECONDS
    time.sleep(max(0, deadline - time.monotonic()))
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    stopped_ns = time.monotonic_ns()
    evidence.save(profile_path, report)
    client = session.lookup(ident)
    measured_geometry = size(client)
    if phase in ('open', 'move') and measured_geometry != GEOMETRY:
        raise RuntimeError(('measured geometry mismatch', phase, measured_geometry, GEOMETRY))
    if phase == 'close' and measured_geometry is not None:
        raise RuntimeError(('fixed Smoke close did not retire the client', measured_geometry))

    with session.instance_log.open(errors='replace') as stream:
        stream.seek(log_start)
        log_slice = stream.read()
    fallback = [line for line in log_slice.splitlines() if 'using native fallback' in line]
    if fallback:
        raise RuntimeError(('native fallback during measured transition', fallback))
    if report.get('dropped_style_samples', 0) or report.get('dropped_monitor_samples', 0):
        raise RuntimeError('profiler dropped style or monitor observations')

    key = 'smoke' if route == 'native' else 'shader'
    operation = PHASES[phase][0]
    rows = [row for row in report.get('styles', []) if row.get('domain') == 'window'
            and row.get('style') == key and row.get('operation') == operation]
    others = [row for row in report.get('styles', []) if row.get('domain') == 'window'
              and row.get('style') in ('smoke', 'shader') and row.get('style') != key
              and row.get('drawn_frames', 0)]
    if len(rows) != 1 or rows[0].get('drawn_frames', 0) < 8 or others:
        raise RuntimeError(('incorrect or absent Smoke transition route', phase, key, rows, others))

    if session.lookup(ident):
        session.close(ident)
    return {'route': route, 'phase': phase, 'row': rows[0],
            'profile': str(profile_path), 'geometry': measured_geometry,
            'request_monotonic_ns': request_ns,
            'profile_stop_reply_monotonic_ns': stopped_ns,
            'gpu_status': report.get('gpu_status'),
            'gpu_disjoint_events': report.get('gpu_disjoint_events'),
            'gpu_dropped_samples': report.get('gpu_dropped_samples'),
            'dropped_style_samples': report.get('dropped_style_samples', 0),
            'dropped_monitor_samples': report.get('dropped_monitor_samples', 0),
            'fallback_lines': fallback,
            'sized_workbuffer_allocations': log_slice.count(' sized workbuffer" created')}


def trial(session, manifest, phase, route, warmup, out):
    configure_route(session, manifest, phase, route)
    time.sleep(SETTLE_SECONDS)
    ident = 'smoke-bench-warmup'
    for _ in range(warmup):
        prepare_window(session, ident)
        time.sleep(SETTLE_SECONDS)
        session.close(ident)
        time.sleep(SETTLE_SECONDS)
    result = measured_transition(session, manifest, phase, route, out)
    return result


def run_pair(session, pair, manifest, warmup, phases):
    result = {}
    order = GROUPS if pair % 2 == 0 else GROUPS[::-1]
    for phase in phases:
        result[phase] = {}
        for name in order:
            route = 'package' if name == 'package' else 'native'
            folder = session.out / phase / name
            folder.mkdir(parents=True)
            item = trial(session, manifest, phase, route, warmup, folder)
            item.update(pair=pair, group=name)
            evidence.save(folder / 'result.json', item)
            result[phase][name] = item
    return result


def series_summary(series):
    return {'samples': series.get('samples', 0),
            'retained_samples': series.get('retained_samples', 0),
            **{name + '_ms': series.get(name + '_ms') for name in ('p50', 'p95', 'p99')}}


def scope_summaries(observations):
    result = []
    for item in observations:
        row = item['row']
        cpu = {phase: {category: series_summary(series) for category, series in categories.items()}
               for phase, categories in row.get('cpu', {}).items()}
        gpu = series_summary(row.get('gpu', {}))
        result.append({'profile': item['profile'], 'cpu': cpu, 'gpu': gpu})
    return result


def cadence_diagnostics(groups, metric):
    return {name: [{'profile': item['profile'], 'samples': item['row'][metric].get('samples', 0),
                    'retained_samples': item['row'][metric].get('retained_samples', 0),
                    'series': item['row'][metric]} for item in observations]
            for name, observations in groups.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True, help='staged ordinary Smoke package effect.json')
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--output', '--out', type=Path, required=True)
    parser.add_argument('--pairs', type=int, default=MIN_PAIRS)
    parser.add_argument('--warmup', type=int, default=1)
    parser.add_argument('--phase', choices=('all', *PHASES), default='all',
                        help='retime one affected phase without changing its controls')
    parser.add_argument('--cpu-affinity', metavar='CPU_LIST')
    args = parser.parse_args()
    if args.pairs < MIN_PAIRS or args.warmup < 1:
        parser.error(f'--pairs must be at least {MIN_PAIRS} and --warmup must be positive')
    plugin = args.plugin.resolve(strict=True)
    manifest = args.manifest.resolve(strict=True)
    node = args.render_node.resolve(strict=True)
    if not node.is_char_device():
        parser.error('--render-node must be a DRM character device')
    out = args.output.resolve()
    phases = tuple(PHASES) if args.phase == 'all' else (args.phase,)
    phase_config = {name: {'duration_ms': PHASES[name][1], 'direction': PHASES[name][2]}
                    for name in phases}
    if 'close' in phase_config:
        phase_config['close']['placement'] = 'fixed'
    out.mkdir(parents=True, exist_ok=False)
    evidence.save(out / 'provenance.json', {
        'command': sys.argv, 'plugin': str(plugin),
        'plugin_sha256': evidence.construction.digest(plugin),
        'manifest': str(manifest),
        'package_files_sha256': {str(path): evidence.construction.digest(path)
                                 for path in sorted(manifest.parent.iterdir()) if path.is_file()},
        'render_node': str(node), 'pairs': args.pairs,
        'independent_set': 'one fresh private Hyprland compositor per pair',
        'schedule': 'native/native control A/A and native/package A/B; order reversed each pair',
        'phases': phase_config,
        'variation': 0, 'geometry': GEOMETRY,
        'warmup_transitions_per_route_and_phase': args.warmup,
        'settle_seconds': SETTLE_SECONDS, 'profile_seconds_from_request': PROFILE_SECONDS,
        'cpu_affinity': args.cpu_affinity,
        'quiet_lock': '/tmp/hyprimate-compute-timing.lock (exclusive nonblocking)',
        'minimum_retained_samples_per_observation': MIN_SAMPLES,
        'comparison': 'existing paired exact 95% interval and same-route noise/drift gate; diagnostic only',
        'limitations': 'Private nested compositor, not end-to-end physical display performance; scope values '
                       'are per-profile and inclusive only as defined by profiler. Package and native scopes '
                       'may differ. No screenshots are taken during measured transitions.'})
    results = {phase: {name: [] for name in GROUPS} for phase in phases}
    with open('/tmp/hyprimate-compute-timing.lock', 'w') as lane:
        fcntl.flock(lane, fcntl.LOCK_EX | fcntl.LOCK_NB)
        evidence.quiet_environment(out)
        for pair in range(args.pairs):
            path = out / f'{pair:03d}'
            paired = evidence.session_run(
                path, plugin, node, 'native',
                lambda session, pair=pair: run_pair(session, pair, manifest, args.warmup, phases),
                cpu_affinity=args.cpu_affinity)
            evidence.save(path / 'paired-result.json', paired)
            for phase in phases:
                for name in GROUPS:
                    results[phase][name].append(paired[phase][name])

        summary = {}
        for phase, groups in results.items():
            comparisons = {metric: {percentile: compare(
                groups['native'], groups['package'], groups['control_a'], groups['control_b'],
                metric, percentile) for percentile in ('p50', 'p95', 'p99')}
                for metric in METRICS}
            summary[phase] = {
                'comparisons': comparisons,
                'cpu_gpu_scope_quantiles_per_profile': {
                    name: scope_summaries(items) for name, items in groups.items()},
                'cadence_series_per_profile': {
                    metric: cadence_diagnostics(groups, metric) for metric in CADENCE_METRICS},
                'sample_counts': {name: [{
                    'profile': item['profile'],
                    'drawn_frames': item['row'].get('drawn_frames', 0),
                    'cpu': {phase_name: {key: value.get('retained_samples', 0)
                                         for key, value in fields.items()}
                            for phase_name, fields in item['row'].get('cpu', {}).items()},
                    'gpu': item['row'].get('gpu', {}).get('retained_samples', 0),
                    **{metric: item['row'].get(metric, {}).get('retained_samples', 0)
                       for metric in CADENCE_METRICS}}
                    for item in items] for name, items in groups.items()},
                'fallback_proof': {name: [item.get('fallback_lines', []) for item in items]
                                   for name, items in groups.items()},
                'cadence_note': 'Timestamped presentation intervals and callback arrival intervals are '
                                'reported separately; neither is a per-image scanout guarantee.',
                'diagnostic_only': True,
                'interpretation': 'Absolute per-profile CPU/GPU quantiles and cadence are evidence for '
                                   'these matched private workloads only; a passed statistical gate is '
                                   'not universal end-to-end performance or retirement qualification.'}
        evidence.save(out / 'summary.json', summary)
    print(f'Paired Smoke diagnostic written to {out}; not universal performance or qualification.')


if __name__ == '__main__':
    main()
