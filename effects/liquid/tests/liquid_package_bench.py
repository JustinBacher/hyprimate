#!/usr/bin/env python3
"""Collect diagnostic paired timings for the retimed Liquid opening only.

Each control/candidate set shares one fresh private compositor; every
opening has its own profile. Production seeds and exact animation phases
are uncontrolled, so these measurements are not qualification.
"""
import argparse
import fcntl
import json
from pathlib import Path
import sys
import time

_NESTED_DIR = str(Path(__file__).resolve().parents[3] / 'tests' / 'nested')
if _NESTED_DIR not in sys.path:
    sys.path.insert(0, _NESTED_DIR)

import compute_evidence as evidence
from nested_session import configure
from workspace_package_bench import MIN_PAIRS, MIN_SAMPLES, compare, summarize


DURATION = 880
METRICS = ('draw_intervals', 'presentation_intervals', 'presentation_callback_intervals')
GROUPS = ('control_a', 'control_b', 'native', 'package')
SETTLE_SECONDS = 1.55
PROFILE_SECONDS = 1.05
GEOMETRY = {'at': [96, 96], 'size': [440, 300]}


def _lua_options(options):
    return ''.join(f',{key}={value}' for key, value in (options or {}).items())


def configure_mode(session, manifest, mode, open_options=None, close_options=None):
    if mode == 'default':
        configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
                           'movement={enabled=true},open={enabled=true' +
                           (',options={liquid={' + _lua_options(open_options)[1:] + '}}' if open_options else '') +
                           '},close={enabled=true' +
                           (',options={liquid={' + _lua_options(close_options)[1:] + '}}' if close_options else '') +
                           '}}')
        return
    selection = 'effect=""'
    liquid = 'duration=' + str(DURATION)
    movement_backend = ''
    if mode == 'native':
        liquid += ',backend="native"'
        movement_backend = ',options={liquid={backend="native"}}'
    elif mode == 'package':
        parameters = json.dumps(json.dumps({'natural_timing': False}))
        selection = ('effect=' + json.dumps(str(manifest)) +
                     ',effect_duration=' + str(DURATION) +
                     ',effect_parameters=' + parameters)
    open_tail = '' if 'default_animation_edge' in (open_options or {}) else ',default_animation_edge="bottom"'
    close_tail = ('side="auto",' if 'side' not in (close_options or {}) else '') + \
        ('splash=true' if 'splash' not in (close_options or {}) else '') + \
        ('' if 'default_animation_edge' in (close_options or {}) else ',default_animation_edge="bottom"')
    settings = (
        'workspace={enabled=false},window={enabled=true,style="liquid",movement={enabled=true' +
        movement_backend + '},'
        'open={enabled=true,options={liquid={' + liquid + _lua_options(open_options) +
        open_tail + '}},' + selection + '},'
        'close={enabled=true,options={liquid={' + liquid + _lua_options(close_options) +
        (',' + close_tail if close_tail else '') + '}},' + selection + '},'
        'move={' + selection + '},resize={' + selection + '}}'
    )
    configure(session, settings)


def _manifest_route(manifest_path, expect_fixed=False):
    manifest = json.loads(manifest_path.read_text())
    lifecycle = manifest.get('window_lifecycle')
    placement = lifecycle.get('close_placement') if isinstance(lifecycle, dict) else None
    if placement not in ('fixed', 'recenter'):
        raise ValueError(f'package close_placement is {placement!r}; expected fixed or recenter')
    if expect_fixed and placement != 'fixed':
        raise ValueError(f'package close_placement is {placement!r}; fixed is required')
    if (lifecycle.get('version') != 1 or lifecycle.get('drive_body') is not True or
            lifecycle.get('motion_trigger') != 'translation'):
        raise ValueError('package must use the v1 driven-body translation Liquid lifecycle')
    if not {'open', 'move', 'close'}.issubset(set(manifest.get('events', []))):
        raise ValueError('package manifest must declare open, move, and close events')
    return manifest_path


def geometry(client):
    return {'at': client['at'], 'size': client['size']} if client else None


def trial(session, manifest, route, warmup, out):
    configure_mode(session, manifest, route)
    # Close is not qualified on the production route and is never profiled.
    session.hc('eval', 'hl.config({plugin={hyprimate={window={close={enabled=false}}}}})')
    enabled = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:window:close:enabled'))
    if enabled.get('int', enabled.get('bool')) not in (0, False):
        raise RuntimeError(('close animation not disabled', enabled))
    time.sleep(SETTLE_SECONDS)
    session.hc('dismissnotify', '-1')
    ident = 'liquid-bench'
    warmup_geometry = []
    for _ in range(warmup):
        session.open(ident)
        time.sleep(SETTLE_SECONDS)
        warmup_geometry.append(geometry(session.lookup(ident)))
        if warmup_geometry[-1] != GEOMETRY:
            raise RuntimeError(('warmup geometry mismatch', warmup_geometry[-1], GEOMETRY))
        session.close(ident)
        time.sleep(SETTLE_SECONDS)

    log_start = session.instance_log.stat().st_size
    session.hc('hyprimate:profile', 'start')
    request_ns = time.monotonic_ns()
    # The fixture process is already running; mapping itself necessarily starts
    # inside the profile because it triggers the opening animation.
    session.send('open', ident, width=440, height=300, construction='light')
    time.sleep(max(0, request_ns / 1e9 + PROFILE_SECONDS - time.monotonic()))
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    stopped_ns = time.monotonic_ns()
    profile_path = out / 'profile.json'
    evidence.save(profile_path, report)
    client = session.lookup(ident)
    measured_geometry = geometry(client)
    if measured_geometry != GEOMETRY:
        raise RuntimeError(('measured geometry mismatch', measured_geometry, GEOMETRY))
    with session.instance_log.open(errors='replace') as stream:
        stream.seek(log_start)
        fallback = [line.rstrip() for line in stream if 'using native fallback' in line]
    if fallback:
        raise RuntimeError(('native fallback during measured opening', fallback))
    if report.get('dropped_style_samples', 0) or report.get('dropped_monitor_samples', 0):
        raise RuntimeError('profiler dropped style or monitor observations')
    key = 'liquid' if route == 'native' else 'shader'
    rows = [row for row in report.get('styles', []) if row.get('domain') == 'window'
            and row.get('style') == key and row.get('operation') == 'shared']
    others = [row for row in report.get('styles', []) if row.get('domain') == 'window'
              and row.get('style') in ('liquid', 'shader') and row.get('style') != key
              and row.get('drawn_frames', 0)]
    if len(rows) != 1 or rows[0].get('drawn_frames', 0) < 8 or others:
        raise RuntimeError(('incorrect or insufficient opening draws', key, rows, others))
    session.close(ident)
    return {'route': route, 'row': rows[0], 'profile': str(profile_path),
            'geometry': measured_geometry, 'warmup_geometry': warmup_geometry,
            'request_monotonic_ns': request_ns, 'profile_stop_reply_monotonic_ns': stopped_ns,
            'gpu_status': report.get('gpu_status'),
            'gpu_disjoint_events': report.get('gpu_disjoint_events'),
            'gpu_dropped_samples': report.get('gpu_dropped_samples'),
            'rejected_presentation_events': report.get('rejected_presentation_events'),
            'fallback_lines': fallback}


def run_pair(session, pair, manifest, warmup):
    order = GROUPS if pair % 2 == 0 else GROUPS[::-1]
    results = {}
    for name in order:
        route = 'package' if name == 'package' else 'native'
        out = session.out / name
        out.mkdir()
        result = trial(session, manifest, route, warmup, out)
        result.update(pair=pair, group=name)
        evidence.save(out / 'result.json', result)
        results[name] = result
    return results


def diagnostic_summaries(observations, metric):
    """Expose per-opening quantiles even when the qualification sample gate fails."""
    return [{'profile': item['profile'], 'series': item['row'][metric]}
            for item in observations]
def diagnostic_scopes(observations):
    return [{'profile': item['profile'], 'cpu': item['row']['cpu'],
             'gpu': item['row']['gpu']} for item in observations]


def main():
    # Both routes read these when configuring and timing each opening.
    global DURATION, SETTLE_SECONDS, PROFILE_SECONDS
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--old-binary', type=Path, required=True,
                        help='pre-cutover plugin with the built-in Liquid renderer')
    parser.add_argument('--manifest', type=Path, required=True, help='staged production Liquid manifest')
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    parser.add_argument('--output', '--out', type=Path, required=True)
    parser.add_argument('--pairs', type=int, default=MIN_PAIRS)
    parser.add_argument('--warmup', type=int, default=1)
    parser.add_argument('--cpu-affinity', metavar='CPU_LIST')
    parser.add_argument('--duration-ms', type=int, default=DURATION,
                        help='opening duration for both routes; about 1800 ms or more reaches the '
                             '100-sample gate at 60 Hz (default: the 880 ms production fixture)')
    args = parser.parse_args()
    if args.pairs < MIN_PAIRS or args.warmup < 1:
        parser.error(f'--pairs must be at least {MIN_PAIRS} and --warmup must be positive')
    if not 200 <= args.duration_ms <= 10000:
        parser.error('--duration-ms must be between 200 and 10000')
    DURATION = args.duration_ms
    SETTLE_SECONDS = max(SETTLE_SECONDS, args.duration_ms / 1000 + .7)
    PROFILE_SECONDS = max(PROFILE_SECONDS, args.duration_ms / 1000 + .17)
    plugin = args.old_binary.resolve(strict=True)
    manifest = _manifest_route(args.manifest.resolve(strict=True), False)
    node = evidence.resolve_render_node(args.render_node)
    if not node.is_char_device():
        parser.error('--render-node must be a DRM character device')
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    provenance = {
        'command': sys.argv, 'plugin': str(plugin),
        'plugin_sha256': evidence.construction.digest(plugin),
        'manifest': str(manifest), 'render_node': str(node),
        'package_files_sha256': {str(p): evidence.construction.digest(p)
                                 for p in sorted(manifest.parent.iterdir()) if p.is_file()},
        'duration_ms': DURATION, 'package_parameters': {'natural_timing': False},
        'workload': 'one 440x300 light fixture at (96,96), 1280x960 scale 1 60Hz',
        'geometry_required': GEOMETRY, 'instances': 1,
        'seed': 'uncontrolled and unobserved: production plugin initializes from random_device',
        'phase': 'uncontrolled: profile starts before map and stops by elapsed wall time; no pose clock receipt',
        'pairs': args.pairs, 'warmup_openings_per_observation': args.warmup,
        'settle_seconds': SETTLE_SECONDS, 'profile_seconds_from_request': PROFILE_SECONDS,
        'schedule': 'one private compositor per set; A/A and A/B order reverses between consecutive sets',
        'cpu_affinity': args.cpu_affinity,
        'quiet_lock': '/tmp/hyprimate-compute-timing.lock (exclusive nonblocking)',
        'minimum_retained_samples_per_observation': MIN_SAMPLES,
        'limitations': 'Open only; close disabled and not qualified. Single-instance workload only. '
                       'Client mapping is in the profiler window; fixture process startup, warmup, '
                       'screenshots and close are outside it. Profile rows are shared operation, '
                       'not phase-tagged. Profiling and client mapping can perturb cadence.',
    }
    evidence.save(out / 'provenance.json', provenance)
    groups = {name: [] for name in GROUPS}
    with open('/tmp/hyprimate-compute-timing.lock', 'w') as lane:
        fcntl.flock(lane, fcntl.LOCK_EX | fcntl.LOCK_NB)
        evidence.quiet_environment(out, node=node)
        for pair in range(args.pairs):
            path = out / f'{pair:03d}'
            result = evidence.session_run(
                path, plugin, node, 'native',
                lambda session: run_pair(session, pair, manifest, args.warmup),
                cpu_affinity=args.cpu_affinity)
            evidence.save(path / 'paired-result.json', result)
            for name in GROUPS:
                groups[name].append(result[name])

        comparisons = {}
        for metric in METRICS:
            comparisons[metric] = {}
            for percentile in ('p50', 'p95', 'p99'):
                result = compare(groups['native'], groups['package'], groups['control_a'],
                                 groups['control_b'], metric, percentile)
                # The statistical helper cannot account for unmatched random seeds
                # or phase boundaries; never present its gate as qualification.
                result['statistical_gate_verdict'] = result['verdict']
                result['verdict'] = 'inconclusive'
                result['qualification_reason'] = 'production seeds and exact opening phases are uncontrolled'
                comparisons[metric][percentile] = result
        summary = {
            'comparisons': comparisons,
            'gated_summaries': {metric: {name: summarize(items, metric)
                                        for name, items in groups.items()} for metric in METRICS},
            'per_opening_series': {metric: {name: diagnostic_summaries(items, metric)
                                           for name, items in groups.items()} for metric in METRICS},
            'per_opening_scopes': {name: diagnostic_scopes(items) for name, items in groups.items()},
            'profiles': {name: [item['profile'] for item in items] for name, items in groups.items()},
            'scope_note': 'CPU thread/wall phase scopes and labeled GPU query scopes are preserved '
                          'per opening; they are not whole-compositor end-to-end frame times, and '
                          'native/package scopes need not be equivalent. GPU samples may be unavailable, '
                          'dropped or disjoint.',
            'presentation_note': 'Output-wide cadence while the style is drawn, not per-image scanout; '
                                 'callback arrival intervals are not physical presentation timestamps. '
                                 'A nested backend may not provide physical presentation timestamps.',
            'sampling_note': 'One profile per opening avoids cross-opening idle intervals. At 60Hz an '
                             'opening of about 1700 ms or less has fewer than the required 100 samples '
                             'per observation; raw per-opening series remain diagnostic and no pooling '
                             'or invented sample counts are used.',
            'qualification': False,
            'qualification_note': 'Random seeds and exact phases are not controlled; opening only, '
                                  'not a production close or retirement qualification.',
        }
        evidence.save(out / 'summary.json', summary)
    print(f'Liquid opening timing evidence written to {out}; diagnostic only, not qualification.')


if __name__ == '__main__':
    main()
