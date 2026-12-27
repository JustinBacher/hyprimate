#!/usr/bin/env python3
"""Record a private native/package Smoke lifecycle for chronological visual review.

Screencopy ready times are capture times, not physical presentation times. Each
phase has its own recording, request/reply timestamps, profiler and owner receipt.
"""
import argparse
import hashlib
import json
from pathlib import Path
import signal
import time

import compute_evidence as evidence
import construction_evidence as construction
from cube_package_evidence import configure
from smoke_evidence import scaled_monitor, smoke_settings
from smoke_package_bench import native_smoke_settings


PHASES = ('open', 'move', 'resize', 'close')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(session, manifest, recorder, receipts, route):
    if receipts and '[hyprimate] window-evidence ready' not in (session.out / 'hyprland.log').read_text(errors='replace'):
        raise RuntimeError('diagnostic receipts requested but plugin lacks HYPRIMATE_DIAGNOSTICS')
    monitor = scaled_monitor(session, 1)
    result = {'monitor': monitor, 'output': session.output, 'routes': [],
              'capture_clock': 'screencopy ready CLOCK_MONOTONIC; not presentation',
              'limitations': ['Close fixture is fully onscreen; offscreen or unproved crops are not qualified.',
                              'RGB screencopy comparison does not establish exact alpha parity.']}
    # Match the historical animated single-dispatch reference in the private session.
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=true,speed=5,bezier="default"})')
    session.hc('eval', 'hl.window_rule({name="smoke-live-tiled-open",'
               'match={title="^PaperEvidence-(71|72)$"},float=false})')
    for route, ident in ((route, 71 if route == 'native' else 72),):
        settings = (native_smoke_settings() if route == 'native'
                    else smoke_settings(manifest) if route != 'default' else
                    'options={smoke={variation=0}},movement={enabled=true},'
                    'open={enabled=true,options={smoke={duration=1400,direction="inside"}}},'
                    'close={enabled=true,options={smoke={duration=1600,direction="bottom"}}}')
        if route == 'package':
            parameters = json.dumps(json.dumps({'cfg_variation': 0}))
            selection = 'effect=' + json.dumps(str(manifest)) + ',effect_parameters=' + parameters
            settings = ('movement={enabled=true},open={enabled=true,effect_duration=1400,' + selection +
                        '},close={enabled=true,effect_duration=1600,' + selection +
                        '},move={effect_duration=1400,' + selection +
                        '},resize={effect_duration=1400,' + selection + '}')
        configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",' + settings + '}')
        if route == 'default':
            for event in PHASES:
                value = json.loads(session.hc('-j', 'getoption',
                                              f'plugin:hyprimate:window:{event}:effect'))
                if value.get('str', ''):
                    raise RuntimeError(('default route has explicit effect', event, value))
            for key, wanted in (('options:smoke:variation', 0),
                                ('open:options:smoke:duration', 1400),
                                ('close:options:smoke:duration', 1600),
                                ('open:options:smoke:direction', 'inside'),
                                ('close:options:smoke:direction', 'bottom')):
                value = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:window:' + key))
                actual = value.get('str') if isinstance(wanted, str) else value.get('float', value.get('int'))
                if actual != wanted:
                    raise RuntimeError(('default route setting mismatch', key, wanted, value))
        folder = session.out / route
        folder.mkdir()
        entry = {'route': route, 'open_ident': ident, 'motion_ident': ident + 100,
                 'scope': 'tiled Open owner; separate floating Move/Resize/Close owner', 'phases': {}}
        owner = None
        for phase in PHASES:
            if phase == 'move':
                session.close(ident)
                time.sleep(3.4)
                ident += 100
                owner = session.open(ident)
                time.sleep(3.4)
                current = session.lookup(ident)
                if (not current or current['address'] != owner['address'] or
                        not current.get('floating') or current['size'] != [440, 300]):
                    raise RuntimeError(('floating motion fixture mismatch', current))
                entry['motion_start'] = {'at': current['at'], 'size': current['size'],
                                         'address': current['address']}
            case = folder / phase
            case.mkdir()
            if owner is not None:
                current = session.lookup(ident)
                if not current or current['address'] != owner['address'] or session.hc(
                        'getprop', 'address:' + owner['address'], 'no_screen_share') != 'false':
                    raise RuntimeError(('owner or capture protection changed before phase', phase, current))
            log_start = session.instance_log.stat().st_size
            session.hc('hyprimate:profile', 'start')
            recording = session.start(case / 'recorder.log', [
                str(recorder), '-y', '-D', '-o', session.output, '-c', 'libx264rgb',
                '-p', 'crf=0', '-p', 'preset=ultrafast', '-p', 'threads=2',
                '-f', str(case / 'output.mkv')], extra={'WAYLAND_DEBUG': 'client'})
            try:
                evidence.until(lambda: construction.READY.search(
                    (case / 'recorder.log').read_text(errors='replace')), recording)
                time.sleep(.16)
                request = time.monotonic_ns()
                if phase == 'open':
                    owner = session.open(ident)
                elif phase == 'move':
                    session.move(owner, 260, 190)
                elif phase == 'resize':
                    session.resize_item(owner, 690, 385)
                else:
                    session.send('close', ident)
                reply = time.monotonic_ns()
                time.sleep(5 if phase in ('move', 'resize') else 3.4)
            finally:
                construction.stop(recording, signal.SIGINT)
            if recording.returncode != 0:
                raise RuntimeError(('recorder failed', case, recording.returncode))
            report = json.loads(session.hc('hyprimate:profile', 'stop'))
            evidence.save(case / 'profile.json', report)
            rows = [row for row in report.get('styles', []) if row.get('domain') == 'window'
                    and row.get('drawn_frames', 0)]
            expected = 'smoke' if route == 'native' else 'shader'
            if not rows or any(row.get('style') != expected for row in rows):
                raise RuntimeError(('wrong or missing route', route, phase, rows))
            if report.get('dropped_style_samples', 0) or report.get('dropped_monitor_samples', 0):
                raise RuntimeError(('dropped profile samples', route, phase))
            with session.instance_log.open(errors='replace') as stream:
                stream.seek(log_start)
                log = stream.read()
            if 'using native fallback' in log:
                raise RuntimeError(('native fallback', route, phase))
            failures = [line for line in log.splitlines() if any(token in line.lower() for token in
                        ('using native fallback', 'wasm trap', 'instance fault:'))]
            if failures:
                raise RuntimeError(('runtime failure', route, phase, failures))
            current = session.lookup(ident)
            observed = time.monotonic_ns()
            if phase == 'close':
                if current is not None:
                    raise RuntimeError(('owner did not close', current))
                protection = None
            else:
                if not current or current['address'] != owner['address']:
                    raise RuntimeError(('owner changed', phase, current))
                if phase == 'open' and current.get('floating', True):
                    raise RuntimeError(('Open fixture is not tiled', current))
                if phase == 'move' and (current['at'] != [260, 190] or current['size'] != [440, 300]):
                    raise RuntimeError(('move geometry mismatch', current))
                if phase == 'resize' and current['size'] != [690, 385]:
                    raise RuntimeError(('resize geometry mismatch', current))
                if phase == 'resize':
                    x, y = current['at']
                    width, height = current['size']
                    if x < 8 or y < 8 or x + width + 8 > monitor['width'] or y + height + 8 > monitor['height']:
                        raise RuntimeError(('resized close source is not fully inside output', current, monitor))
                protection = session.hc('getprop', 'address:' + owner['address'], 'no_screen_share')
                if protection != 'false':
                    raise RuntimeError(('unexpected capture protection', phase, protection))
            _, capture_times, _ = construction.timing(case)
            entry['phases'][phase] = {
                'owner_address': owner['address'], 'request_monotonic_ns': request,
                'reply_monotonic_ns': reply, 'settled_observation_monotonic_ns': observed,
                'settled_client': current, 'no_screen_share': protection,
                'capture_alignment_unique': bool(capture_times),
                'draws': [{'style': row.get('style'), 'operation': row.get('operation'),
                           'drawn_frames': row.get('drawn_frames'),
                           'late_draw_intervals': row.get('late_draw_intervals'),
                           'presentation_intervals': row.get('presentation_intervals')}
                          for row in rows]}
            evidence.save(folder / 'partial.json', entry)
        result['routes'].append(entry)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, required=True,
                        help='frozen native Smoke reference plugin; separate from candidate')
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--render-node')
    parser.add_argument('--recorder', type=Path)
    parser.add_argument('--mesa-es30', action='store_true')
    parser.add_argument('--receipts', action='store_true',
                        help='request diagnostic owner/output receipts (not capture association)')
    parser.add_argument('--phase-marker', action='store_true',
                        help='enable the private native shader marker; package must also be marked')
    parser.add_argument('--gpu-pci', metavar='PCI',
                        help='use isolated selected NVIDIA GPU for a private headless output')
    parser.add_argument('--gpu-private-libs', type=Path,
                        help='matching NVIDIA userspace library directory, required with --gpu-pci')
    parser.add_argument('--gpu-preflight', action='store_true',
                        help='verify isolated GPU startup without loading the plugin or running Smoke')
    args = parser.parse_args()
    plugin, native_plugin, manifest = (args.plugin.resolve(strict=True),
                                       args.native_plugin.resolve(strict=True),
                                       args.package.resolve(strict=True))
    if digest(native_plugin) != '8c08ab32f8f2a5074e098eb137ed87884e38df1c32b70a208be741c9e10bbaa3':
        parser.error('--native-plugin is not the frozen native Smoke reference')
    if digest(plugin) == digest(native_plugin):
        parser.error('candidate plugin must differ from the frozen reference')
    recorder = construction.recorder_path(args.recorder)
    if manifest.name != 'effect.json' or not (manifest.parent / 'simulation.wasm').is_file():
        raise ValueError('package must be a built Smoke effect.json with simulation.wasm')
    child_env = ({'HYPRIMATE_WINDOW_SYNCHRONOUS_EVIDENCE': '1'} if args.receipts else {}) | (
        {'HYPRIMATE_SMOKE_PHASE_MARKER': '1'} if args.phase_marker else {})
    if args.gpu_preflight and not args.gpu_pci:
        parser.error('--gpu-preflight requires --gpu-pci')
    if bool(args.gpu_private_libs) != bool(args.gpu_pci):
        parser.error('--gpu-private-libs is required with --gpu-pci and only valid in that mode')
    args.out.mkdir(parents=True)
    results = {}
    for route, selected_plugin in (('native', native_plugin), ('package', plugin)):
        out = args.out / route
        callback = lambda session: run(session, manifest, recorder, args.receipts, route)
        if args.gpu_pci:
            if args.mesa_es30 or args.render_node:
                parser.error('--gpu-pci is incompatible with --mesa-es30 and --render-node')
            import smoke_gpu_session
            result = smoke_gpu_session.session_run(
                out, selected_plugin, callback, private_lib=args.gpu_private_libs,
                child_env=child_env, preflight=args.gpu_preflight, pci=args.gpu_pci)
        else:
            result = evidence.session_run(out, selected_plugin, args.render_node, 'native',
                                          callback, es30=args.mesa_es30,
                                          parent_mode=(1440, 900), child_env=child_env)
        results[route] = result
        if args.gpu_preflight:
            break
    if args.gpu_preflight:
        evidence.save(args.out / 'result.json', results)
        print('HYPR_SMOKE_GPU_PREFLIGHT_COMPLETE', flush=True)
        return
    result = {'sessions': results}
    result['receipt_scope'] = ('owner and output draw diagnostics in hyprland.log; '
                               'not linked to screencopy or native model phase') if args.receipts else None
    result['plugin_sha256'] = digest(plugin)
    result['native_plugin_sha256'] = digest(native_plugin)
    result['package_files_sha256'] = {str(path.relative_to(manifest.parent)): digest(path)
                                      for path in sorted(manifest.parent.iterdir()) if path.is_file()}
    evidence.save(args.out / 'result.json', result)
    print('HYPR_SMOKE_LIVE_PHASE_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
