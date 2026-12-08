#!/usr/bin/env python3
"""Collect matched, draw-bounded stock compositor timing diagnostics.

The output callback span is not a complete compositor frame or GPU-only time.
Results are observations, not effect qualification.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import sys
import time
import re

import compute_evidence as evidence
from cube_package_evidence import configure
from liquid_package_bench import GEOMETRY, GROUPS, geometry
from smoke_package_bench import monitor_evidence
from workspace_package_bench import MIN_PAIRS, MIN_SAMPLES


DROPS = ('preempted', 'unmatched', 'non_normal', 'context', 'clock', 'removed')
METRICS = ('wall_ns', 'thread_cpu_ns', 'terminal_finish_wall_ns', 'cadence_ns')


def configure_route(session, style, manifest, route, phase, duration_ms):
    selection = ('effect=' + json.dumps(str(manifest)) + ',effect_duration=' + str(duration_ms)
                 if route == 'package' else 'effect=""')
    settings = []
    for event in ('open', 'close'):
        active = event == phase
        settings.append(event + '={enabled=' + str(active).lower() + ',' + selection +
                        ',options={' + style + '={duration=' + str(duration_ms) + '}}}')
    configure(session, 'workspace={enabled=false},window={enabled=true,style=' + json.dumps(style) +
              ',movement={enabled=false},' + ','.join(settings) + '}')
    session.hc('eval', 'hl.config({decoration={blur={enabled=false},shadow={enabled=false}}})')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    for key, expected in [('style', style), (phase + ':effect', str(manifest) if route == 'package' else '')]:
        value = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:window:' + key))
        if value.get('str', '') != expected:
            raise RuntimeError(('window setting did not stick', key, expected, value))
    for event in ('open', 'close'):
        value = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:window:' + event + ':enabled'))
        if value.get('int', value.get('bool')) != (event == phase):
            raise RuntimeError(('phase enable setting did not stick', event, value))
    keys = [phase + ':options:' + style + ':duration']
    if route == 'package':
        keys.append(phase + ':effect_duration')
    for key in keys:
        value = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:window:' + key))
        if value.get('int', value.get('float')) != duration_ms:
            raise RuntimeError(('duration not applied', key, duration_ms, value))
    blur = json.loads(session.hc('-j', 'getoption', 'decoration:blur:enabled'))
    if blur.get('int', blur.get('bool')) not in (0, False):
        raise RuntimeError(('blur is not disabled', blur))


def trial(session, style, manifest, route, phase, warmup, duration_ms, out):
    configure_route(session, style, manifest, route, phase, duration_ms)
    settle = max(4.5, duration_ms / 1000 + 3.0)
    # Opening is disabled in close-only trials; it needs geometry to settle,
    # not another full close animation and aftermath interval.
    open_settle = 1.0 if phase == 'close' else settle
    time.sleep(open_settle)
    session.hc('dismissnotify', '-1')
    ident = 'window-package-bench'
    warmup_geometry = []
    for _ in range(warmup):
        session.open(ident)
        time.sleep(open_settle)
        actual = geometry(session.lookup(ident))
        warmup_geometry.append(actual)
        if actual != GEOMETRY:
            raise RuntimeError(('warmup geometry mismatch', actual, GEOMETRY))
        session.close(ident)
        time.sleep(settle)
    if phase == 'close':
        session.open(ident)
        time.sleep(open_settle)
        actual = geometry(session.lookup(ident))
        if actual != GEOMETRY:
            raise RuntimeError(('close source geometry mismatch', actual, GEOMETRY))
    log_start = session.instance_log.stat().st_size
    stderr_log = session.out / 'hyprland.log'
    stderr_start = stderr_log.stat().st_size
    session.hc('hyprimate:profile', 'start')
    request_ns = time.monotonic_ns()
    if phase == 'open':
        session.send('open', ident, width=440, height=300, construction='light')
    else:
        session.send('close', ident)
    time.sleep(max(0, request_ns / 1e9 + settle - time.monotonic()))
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    stopped_ns = time.monotonic_ns()
    profile_path = out / 'profile.json'
    evidence.save(profile_path, report)
    actual = geometry(session.lookup(ident))
    if actual != (GEOMETRY if phase == 'open' else None):
        raise RuntimeError(('measured client state mismatch', phase, actual))
    with session.instance_log.open(errors='replace') as stream:
        stream.seek(log_start)
        log = stream.read()
    fallback = [line for line in log.splitlines() if 'fallback' in line.lower()]
    if fallback:
        raise RuntimeError(('fallback during measured transition', fallback))
    if any(report.get(key, 0) for key in ('dropped_style_samples', 'dropped_monitor_samples',
                                          'dropped_frame_aggregates')):
        raise RuntimeError('profiler dropped observations')
    key = style if route == 'native' else 'shader'
    operation = 'close' if phase == 'close' else 'shared'
    rows = [row for row in report.get('styles', []) if row.get('domain') == 'window'
            and row.get('style') == key and row.get('operation') == operation]
    others = [row for row in report.get('styles', []) if row.get('domain') == 'window'
              and row.get('style') in (style, 'shader') and row.get('style') != key
              and row.get('drawn_frames', 0)]
    if len(rows) != 1 or rows[0].get('drawn_frames', 0) < MIN_SAMPLES or others:
        raise RuntimeError(('incorrect or insufficient transition draws', phase, key, rows, others))
    row = rows[0]
    first, last = row.get('first_draw_monotonic_ns'), row.get('last_draw_monotonic_ns')
    ground = [item for item in report.get('styles', []) if item.get('domain') == 'window'
              and item.get('style') == 'burn' and item.get('operation') == 'ground']
    if not isinstance(first, int) or not isinstance(last, int) or not request_ns <= first < last < stopped_ns:
        raise RuntimeError(('missing or invalid draw boundaries', phase, first, last, request_ns, stopped_ns))
    receipts = {'draw': [], 'promoted': [], 'cost': []}
    if phase == 'close' and route == 'package':
        with stderr_log.open('rb') as stream:
            stream.seek(stderr_start)
            stderr = stream.read().decode(errors='replace')
        for line in stderr.splitlines():
            for name, marker in (('draw', 'continuation draw placement=post_windows '),
                                 ('draw', 'continuation draw placement=post_wallpaper '),
                                 ('promoted', 'continuation result promoted ')):
                if marker in line:
                    fields = dict(re.findall(r'(\w+)=(\d+)', line))
                    if 'monotonic_ns' in fields:
                        receipts[name].append({'fields': fields, 'line': line})
            if 'continuation cost ' in line:
                fields = dict(re.findall(r'(\w+)=(\w+)', line))
                if (all(key in fields for key in ('stage', 'submission', 'output', 'monotonic_ns',
                                                   'cpu_ns', 'wall_ns'))
                        and all(fields[key].isdigit() for key in ('submission', 'output', 'monotonic_ns',
                                                                  'cpu_ns', 'wall_ns'))):
                    receipts['cost'].append({'fields': fields, 'line': line})
    timing = report.get('output_timing', {})
    if not timing.get('enabled') or any(timing.get('drops', {}).get(name, 0) for name in DROPS):
        raise RuntimeError(('output timing unavailable or dropped', timing))
    monitors = timing.get('monitors', [])
    if len(monitors) != 1 or not isinstance(monitors[0].get('frames'), list):
        raise RuntimeError(('expected one output with raw timestamped frame samples', monitors))
    frames = monitors[0]['frames']
    if not frames or any(not all(isinstance(frame.get(k), int) and frame[k] >= 0
                                 for k in ('end_monotonic_ns', 'wall_ns', 'thread_cpu_ns',
                                           'terminal_finish_wall_ns')) for frame in frames):
        raise RuntimeError('invalid raw output timing samples')
    ends = [frame['end_monotonic_ns'] for frame in frames]
    if ends != sorted(set(ends)):
        raise RuntimeError('output frame timestamps are duplicate or unordered')
    # If the profiler ring wrapped, the beginning of the phase cannot be recovered.
    if (timing.get('dropped_frames', 0) or monitors[0].get('dropped_frames', 0)
            or ends[0] - frames[0]['wall_ns'] > first or ends[-1] < last):
        raise RuntimeError(('raw output samples do not cover draw boundaries', first, last, ends[0], ends[-1]))
    if session.lookup(ident):
        session.close(ident)
    return {'route': route, 'phase': phase, 'profile': str(profile_path), 'row': row,
            'monitor': monitor_evidence(session), 'output_monitor_id': monitors[0].get('id'),
            'output_frames': frames, 'output_timing_drops': timing.get('drops', {}),
            'request_monotonic_ns': request_ns, 'profile_stop_reply_monotonic_ns': stopped_ns,
            'first_draw_monotonic_ns': first, 'last_draw_monotonic_ns': last,
            'draw_span_ms': (last - first) / 1e6, 'warmup_geometry': warmup_geometry,
            'geometry_after': actual, 'fallback_lines': fallback,
            'gpu_status': report.get('gpu_status'),
            'gpu_disjoint_events': report.get('gpu_disjoint_events'),
            'gpu_dropped_samples': report.get('gpu_dropped_samples'),
            'rejected_presentation_events': report.get('rejected_presentation_events'),
            'continuation_receipts': receipts, 'continuation_log': str(stderr_log),
            'continuation_log_start_byte': stderr_start,
            'ground_row': ground[0] if len(ground) == 1 else None}


def run_pair(session, pair, style, manifest, warmup, duration_ms, phases):
    results = {}
    order = GROUPS if pair % 2 == 0 else GROUPS[::-1]
    for phase in phases:
        results[phase] = {}
        for name in order:
            route = 'package' if name == 'package' else 'native'
            out = session.out / phase / name
            out.mkdir(parents=True)
            result = trial(session, style, manifest, route, phase, warmup, duration_ms, out)
            result.update(pair=pair, group=name, route_order=list(order))
            evidence.save(out / 'result.json', result)
            results[phase][name] = result
    return results


def summarize(values):
    ordered = sorted(values)
    return {'count': len(values), 'raw_ns': values,
            **{f'p{p}_ms': ordered[(len(ordered) - 1) * p // 100] / 1e6
               for p in (50, 95)} } if ordered else {'count': 0, 'raw_ns': []}


def matched_pair(items, duration_ms):
    monitors = [item['monitor'] for item in items.values()]
    if (any(not monitor or any(monitor.get(field) is None for field in
                              ('physical_width', 'physical_height', 'scale', 'transform',
                               'refresh_rate', 'evidence_backend')) for monitor in monitors)
            or any(monitor != monitors[0] for monitor in monitors[1:])):
        return {'admitted': False, 'reason': 'output mode or identity differs', 'monitors': monitors}
    # A common elapsed interval after each observed first draw avoids comparing
    # different amounts of the effect when terminal draw times differ.
    span = min(item['last_draw_monotonic_ns'] - item['first_draw_monotonic_ns']
               for item in items.values())
    span = min(span, duration_ms * 800_000)
    if span < duration_ms * 500_000:
        return {'admitted': False, 'reason': 'common draw span shorter than half requested duration',
                'common_span_ns': span}
    groups = {}
    for name, item in items.items():
        start = item['first_draw_monotonic_ns']
        end = start + span
        # Exclude the boundary frame: its callback may have started before the
        # first observed draw. Each retained frame must start after that draw.
        frames = [frame for frame in item['output_frames']
                  if frame['end_monotonic_ns'] - frame['wall_ns'] >= start
                  and frame['end_monotonic_ns'] <= end]
        ends = [frame['end_monotonic_ns'] for frame in frames]
        values = {key: [frame[key] for frame in frames] for key in METRICS[:-1]}
        values['cadence_ns'] = [b - a for a, b in zip(ends, ends[1:])]
        groups[name] = {'start_monotonic_ns': start, 'end_monotonic_ns': end,
                        'frames': frames, 'metrics': {key: summarize(value) for key, value in values.items()},
                        'profile': item['profile']}
    if any(group['metrics'][metric]['count'] < MIN_SAMPLES
           for group in groups.values() for metric in METRICS):
        return {'admitted': False, 'reason': 'insufficient bounded samples',
                'common_span_ns': span, 'groups': groups}
    ratios = {}
    for metric in METRICS:
        ratios[metric] = {}
        for percentile in ('p50_ms', 'p95_ms'):
            native = groups['native']['metrics'][metric][percentile]
            package = groups['package']['metrics'][metric][percentile]
            ratios[metric][percentile] = package / native if native > 0 else None
    return {'admitted': True, 'common_span_ns': span, 'groups': groups,
            'package_over_native': ratios,
            'note': 'Draw-bounded output callback span only; unknown seeds and unmeasured phases prevent qualification.'}


def aftermath_pair(items):
    keys = ('output', 'incarnation', 'submission', 'generation', 'declaration')
    boundaries = {}
    for name, item in items.items():
        body_end = item['last_draw_monotonic_ns']
        if item['route'] == 'native':
            ground = item.get('ground_row') or {}
            first = ground.get('first_draw_monotonic_ns')
            last = ground.get('last_draw_monotonic_ns')
        else:
            receipts = item['continuation_receipts']
            promoted = {tuple(entry['fields'][key] for key in keys)
                        for entry in receipts['promoted']
                        if all(key in entry['fields'] for key in keys)}
            stamps = sorted(int(entry['fields']['monotonic_ns']) for entry in receipts['draw']
                            if all(key in entry['fields'] for key in keys)
                            and tuple(entry['fields'][key] for key in keys) in promoted
                            and item['request_monotonic_ns'] <= int(entry['fields']['monotonic_ns'])
                            <= item['profile_stop_reply_monotonic_ns'])
            first, last = (stamps[0], stamps[-1]) if stamps else (None, None)
        if not isinstance(first, int) or not isinstance(last, int) or first > last:
            return {'admitted': False, 'reason': 'missing native ground or correlated package draw/promotion receipts',
                    'group': name, 'first': first, 'last': last}
        start = max(body_end, first)
        boundaries[name] = {'body_last_draw_monotonic_ns': body_end,
                            'tail_first_receipt_monotonic_ns': first,
                            'tail_last_receipt_monotonic_ns': last,
                            'start_monotonic_ns': start}
    span = min(boundary['tail_last_receipt_monotonic_ns'] - boundary['start_monotonic_ns']
               for boundary in boundaries.values())
    if span <= 0:
        return {'admitted': False, 'reason': 'no common tail after observed close body',
                'boundaries': boundaries}
    groups = {}
    for name, item in items.items():
        start = boundaries[name]['start_monotonic_ns']
        end = start + span
        all_frames = item['output_frames']
        if all_frames[0]['end_monotonic_ns'] - all_frames[0]['wall_ns'] > start or all_frames[-1]['end_monotonic_ns'] < end:
            return {'admitted': False, 'reason': 'raw output frames do not cover tail boundaries',
                    'group': name, 'boundaries': boundaries}
        frames = [frame for frame in all_frames
                  if frame['end_monotonic_ns'] - frame['wall_ns'] >= start
                  and frame['end_monotonic_ns'] <= end]
        timestamps = [frame['end_monotonic_ns'] for frame in frames]
        values = {metric: [frame[metric] for frame in frames] for metric in METRICS[:-1]}
        values['cadence_ns'] = [b - a for a, b in zip(timestamps, timestamps[1:])]
        groups[name] = {'frames': frames, 'metrics': {key: summarize(value) for key, value in values.items()},
                        'profile': item['profile']}
        if item['route'] == 'native':
            groups[name]['native_cpu_scopes'] = {
                'status': 'not temporally matched',
                'note': 'Profiler distributions cover whole style operations, not the common tail span.',
                'burn_close': item['row'].get('cpu'),
                'burn_ground': (item.get('ground_row') or {}).get('cpu')}
        else:
            receipts = item['continuation_receipts']
            promoted = {tuple(entry['fields'][key] for key in keys)
                        for entry in receipts['promoted'] if all(key in entry['fields'] for key in keys)}
            promoted_updates = {(witness[0], witness[2], witness[1]) for witness in promoted}
            draws = {(entry['fields']['output'], entry['fields']['submission'],
                      entry['fields']['incarnation'])
                     for entry in receipts['draw']
                     if all(key in entry['fields'] for key in keys)
                     and tuple(entry['fields'][key] for key in keys) in promoted
                     and start <= int(entry['fields']['monotonic_ns']) <= end}
            stages = {stage: {'cpu_ns': [], 'wall_ns': []}
                      for stage in ('consumer_update', 'consumer_buffer_update')}
            for entry in receipts['cost']:
                fields = entry['fields']
                witness = (fields['output'], fields['submission'])
                if fields['stage'] in ('consumer_update', 'consumer_buffer_update'):
                    matched = (fields['output'], fields['submission'], fields.get('incarnation')) in promoted_updates
                else:
                    matched = any(draw[:2] == witness and
                                  ('incarnation' not in fields or draw[2] == fields['incarnation'])
                                  for draw in draws)
                if not matched or not start <= int(fields['monotonic_ns']) <= end:
                    continue
                stage = stages.setdefault(fields['stage'], {'cpu_ns': [], 'wall_ns': []})
                for metric in stage:
                    stage[metric].append(int(fields[metric]))
            groups[name]['continuation_cost'] = {
                'stages': {stage: {metric: summarize(values) for metric, values in metrics.items()}
                           for stage, metrics in stages.items()},
                'note': 'Observational samples within the common tail span. Update stages are '
                        'restricted to promoted output/incarnation/submission witnesses, independently '
                        'of draw receipts; other stages require promoted draws in the span. '
                        'An absent stage does not establish which update path ran. '
                        'Instrumentation perturbs callback timing.'}
    if any(group['metrics'][metric]['count'] < MIN_SAMPLES
           for group in groups.values() for metric in METRICS):
        return {'admitted': False, 'reason': 'insufficient bounded tail samples',
                'boundaries': boundaries, 'common_span_ns': span, 'groups': groups}
    ratios = {}
    for metric in METRICS:
        ratios[metric] = {}
        for percentile in ('p50_ms', 'p95_ms'):
            native = groups['native']['metrics'][metric][percentile]
            package = groups['package']['metrics'][metric][percentile]
            ratios[metric][percentile] = package / native if native > 0 else None
    return {'admitted': True, 'boundaries': boundaries, 'common_span_ns': span, 'groups': groups,
            'package_over_native': ratios,
            'note': 'Output callback intervals between source receipts after the last close-body draw; '
                    'receipt endpoints do not establish continuous paint or terminal cleanup.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--style', choices=('burn', 'construction'), required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    parser.add_argument('--output', '--out', type=Path, required=True)
    parser.add_argument('--pairs', type=int, default=MIN_PAIRS)
    parser.add_argument('--warmup', type=int, default=1)
    parser.add_argument('--duration-ms', type=int, default=1400)
    parser.add_argument('--phase', choices=('open', 'close', 'all'), default='all')
    parser.add_argument('--cpu-affinity', metavar='CPU_LIST')
    parser.add_argument('--es30', action='store_true', help='use the existing Mesa GLES 3.0 nested environment')
    parser.add_argument('--after-cost', action='store_true',
                        help='collect observational continuation stage cost samples')
    parser.add_argument('--continuation-update', choices=('buffer', 'framebuffer'), default='framebuffer',
                        help='select the continuation update path (default: framebuffer)')
    parser.add_argument('--timing-lock-fd', type=int,
                        help='reuse an inherited descriptor for the shared timing lock')
    args = parser.parse_args()
    if args.pairs < 1 or args.warmup < 1 or not 200 <= args.duration_ms <= 10000:
        parser.error('pairs and warmup must be positive; duration must be 200–10000 ms')
    plugin = args.plugin.resolve(strict=True)
    manifest = args.manifest.resolve(strict=True)
    node = evidence.resolve_render_node(args.render_node)
    if not node.is_char_device():
        parser.error('--render-node must be a DRM character device')
    phases = ('open', 'close') if args.phase == 'all' else (args.phase,)
    if not set(phases).issubset(json.loads(manifest.read_text()).get('events', [])):
        parser.error('--manifest must declare each selected event')
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    evidence.save(out / 'provenance.json', {
        'command': sys.argv, 'style': args.style, 'plugin': str(plugin),
        'plugin_sha256': evidence.construction.digest(plugin), 'manifest': str(manifest),
        'package_files_sha256': {str(p): evidence.construction.digest(p)
                                 for p in sorted(manifest.parent.iterdir()) if p.is_file()},
        'render_node': str(node), 'duration_ms': args.duration_ms, 'phases': phases,
        'geometry': GEOMETRY, 'workload': 'one 440x300 light fixture; blur and shadow disabled',
        'seed': 'production seed uncontrolled and unobserved; identical seed not established',
        'pairs': args.pairs, 'warmup_per_phase_and_group': args.warmup,
        'schedule': 'one private compositor per pair; native/native controls and native/package, reversed each pair',
        'cpu_affinity': args.cpu_affinity, 'es30': args.es30, 'after_cost': args.after_cost,
        'continuation_update': args.continuation_update,
        'HYPRIMATE_CONTINUATION_BUFFER_UPDATE': '1' if args.continuation_update == 'buffer' else '0',
        'minimum_bounded_samples': MIN_SAMPLES,
        'timing': 'stock render.pre after initial glFinish through RENDER_POST terminal glFinish; '
                  'not whole-frame, GPU-only, physical presentation, or unperturbed',
        'boundaries': 'first and last observed style draws, common elapsed span capped at 80% of duration; '
                      'frames crossing either cutoff excluded',
        'limitations': 'No raw GPU query times or complete CPU/GPU frame times. Seed matching, '
                       'terminal aftermath boundaries, perceptual parity and other cases are unverified.'})
    pairs = []
    lock = '/tmp/hyprimate-compute-timing.lock'
    if args.timing_lock_fd is not None:
        try:
            inherited = os.fstat(args.timing_lock_fd)
            expected = os.stat(lock)
            if (inherited.st_dev, inherited.st_ino) != (expected.st_dev, expected.st_ino):
                parser.error('--timing-lock-fd must refer to the shared timing lock')
        except OSError as error:
            parser.error(f'invalid --timing-lock-fd: {error}')
    lane = open(lock, 'a') if args.timing_lock_fd is None else os.fdopen(os.dup(args.timing_lock_fd), 'r')
    with lane:
        fcntl.flock(lane, fcntl.LOCK_EX | fcntl.LOCK_NB)
        evidence.quiet_environment(out, node=node)
        for pair in range(args.pairs):
            path = out / f'{pair:03d}'
            result = evidence.session_run(
                path, plugin, node, 'native',
                lambda session: run_pair(session, pair, args.style, manifest, args.warmup,
                                         args.duration_ms, phases),
                cpu_affinity=args.cpu_affinity, es30=args.es30,
                child_env={'HYPRIMATE_OUTPUT_TIMING': '1',
                           'HYPRIMATE_CONTINUATION_BUFFER_UPDATE': '1' if args.continuation_update == 'buffer' else '0',
                           **({'HYPRIMATE_BURN_TAIL_COST': '1'} if args.after_cost else {})})
            evidence.save(path / 'paired-result.json', result)
            phase_results = {phase: matched_pair(result[phase], args.duration_ms) for phase in phases}
            if 'close' in phases:
                body = phase_results['close']
                # Tail samples are measured in a disjoint span. A short or dropped body
                # sample count does not spoil them, but a mismatched output profile does.
                body['aftermath'] = (aftermath_pair(result['close'])
                    if 'groups' in body else {'admitted': False, 'reason': body['reason']})
            pairs.append({'pair': pair, 'phases': phase_results})
    evidence.save(out / 'summary.json', {
        'pairs': pairs, 'qualification': False,
        'qualification_note': 'Unknown seed; stock callback span is not complete frame CPU/GPU; '
                              'no perceptual or lifecycle qualification.',
        'aftermath': {'status': 'see per-pair admission and bounded observations',
                      'note': 'Native ground draw bounds and correlated package draw/promotion receipts '
                              'bound a common span after the observed close body; not terminal cleanup proof.'},
        'gpu': {'status': 'unmeasured for bounded output frames',
                'note': 'terminal glFinish wall is a synchronization proxy, not GPU execution time; '
                        'uncropped style GPU distributions remain in raw profiles'},
        'cadence': 'output callback completion intervals, not hardware presentation cadence',
    })
    print(f'{args.style} bounded timing diagnostics written to {out}; not qualification.')


if __name__ == '__main__':
    main()
