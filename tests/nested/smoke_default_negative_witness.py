#!/usr/bin/env python3
"""Exercise missing and privately faulted installed Smoke bundles on the isolated GPU."""
import argparse
import json
import shutil
import tempfile
import time
from pathlib import Path

from PIL import ImageChops

import compute_evidence as evidence
import construction_evidence as construction
from bundled_manifest_audit import manifest_open_audit
from cube_package_evidence import configure
import smoke_gpu_session
from smoke_live_phase_evidence import digest, run


INSTALLED_MANIFEST = '/usr/local/share/hyprimate/shaders/wasm-smoke/effect.json'


def exercise_failure(session, kind, count_opens):
    before = count_opens()
    log_start = session.instance_log.stat().st_size
    diagnostic_path = session.out / 'hyprland.log'
    diagnostic_start = diagnostic_path.stat().st_size
    configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",'
              'movement={enabled=true},open={enabled=true},close={enabled=true}}')
    for event in ('open', 'move', 'resize', 'close'):
        option = json.loads(session.hc('-j', 'getoption', f'plugin:hyprimate:window:{event}:effect'))
        if option.get('str', ''):
            raise RuntimeError(('explicit effect in negative case', event, option))
    background = session.snap('ordinary-background')
    session.hc('hyprimate:profile', 'start')
    owner = session.open(174)
    time.sleep(2)
    ordinary = session.snap('ordinary-window')
    current = session.lookup(174)
    if not current or current['address'] != owner['address'] or ImageChops.difference(background, ordinary).getbbox() is None:
        raise RuntimeError(('ordinary window not presented after failure', current))
    session.move(owner, 260, 190)
    time.sleep(1)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    with session.instance_log.open(errors='replace') as stream:
        stream.seek(log_start)
        log = stream.read()
    with diagnostic_path.open(errors='replace') as stream:
        stream.seek(diagnostic_start)
        log += stream.read()
    if kind == 'fault' and count_opens() <= before:
        raise RuntimeError('faulted Smoke manifest was not opened')
    if kind == 'missing' and 'bundled shader not found or outside its directory: bundled:wasm-smoke' not in log:
        raise RuntimeError('missing bundled Smoke resolution receipt')
    if 'using native fallback' in log or any(row.get('domain') == 'window' and row.get('style') == 'smoke'
                                            and row.get('drawn_frames', 0) for row in report.get('styles', [])):
        raise RuntimeError(('native Smoke substitution', report))
    if kind == 'fault' and 'instance fault:' not in log:
        raise RuntimeError('faulted Smoke guest did not produce an instance-fault receipt')
    if kind == 'missing' and any(row.get('domain') == 'window' and row.get('drawn_frames', 0)
                                 for row in report.get('styles', [])):
        raise RuntimeError(('missing package drew a stale effect', report))
    session.hc('hyprimate:profile', 'start')
    session.move(owner, 340, 230)
    time.sleep(1)
    after_fault = json.loads(session.hc('hyprimate:profile', 'stop'))
    if any(row.get('domain') == 'window' and row.get('drawn_frames', 0)
           for row in after_fault.get('styles', [])):
        raise RuntimeError(('stale effect after bundle failure', after_fault))
    session.close(174)
    return {'profile': report, 'post_failure_profile': after_fault,
            'manifest_open_attempts': count_opens() - before,
            'ordinary_window_address': owner['address'], 'failure_log': log}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--bundle-root', type=Path, required=True)
    parser.add_argument('--fault-wasm', type=Path, required=True,
                        help='private Smoke update-trap simulation.wasm')
    parser.add_argument('--gpu-private-libs', type=Path, required=True)
    parser.add_argument('--recorder', type=Path)
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    source = args.bundle_root.resolve(strict=True)
    fault = args.fault_wasm.resolve(strict=True)
    normal = source / 'wasm-smoke' / 'simulation.wasm'
    if not normal.is_file() or not (normal.parent / 'effect.json').is_file():
        parser.error('bundle root must contain the normal installed Smoke bundle')
    if digest(normal) == digest(fault):
        parser.error('fault guest must differ from the normal Smoke guest')
    recorder = construction.recorder_path(args.recorder)
    args.out.mkdir(parents=True)
    results = {}
    with tempfile.TemporaryDirectory(prefix='smoke-negative-') as temp:
        work = Path(temp)
        for kind in ('missing', 'fault'):
            root = work / kind
            shutil.copytree(source, root)
            bundle = root / 'wasm-smoke'
            if kind == 'missing':
                shutil.rmtree(bundle)
            else:
                shutil.copyfile(fault, bundle / 'simulation.wasm')
            audit_env, count_opens = manifest_open_audit(work / (kind + '-audit'), [INSTALLED_MANIFEST])
            hyprland_env = audit_env | {'HYPRIMATE_SMOKE_SYNCHRONOUS_EVIDENCE': '1'}

            def callback(session):
                failure = exercise_failure(session, kind, count_opens)
                if kind == 'fault':
                    session.unload_plugin()
                    shutil.copyfile(normal, bundle / 'simulation.wasm')
                    session.hc('plugin', 'load', str(plugin))
                    session.plugin_loaded = True
                    baseline = count_opens()
                    recovery = run(session, None, recorder, True, 'default')
                    if count_opens() <= baseline:
                        raise RuntimeError('healthy bundle manifest not reopened after plugin reload')
                    failure['recovery'] = recovery
                    failure['recovery_scope'] = 'healthy bundle after owned plugin unload/reload'
                return failure

            results[kind] = smoke_gpu_session.session_run(
                args.out / kind, plugin, callback, private_lib=args.gpu_private_libs,
                child_env={}, hyprland_env=hyprland_env, bundle_root=root)
    results['plugin_sha256'] = digest(plugin)
    results['normal_guest_sha256'] = digest(normal)
    results['fault_guest_sha256'] = digest(fault)
    evidence.save(args.out / 'result.json', results)
    print('HYPR_SMOKE_DEFAULT_NEGATIVE_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
