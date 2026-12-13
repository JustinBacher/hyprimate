#!/usr/bin/env python3
"""Record the installed, unmarked Smoke default in an isolated GPU session."""
import argparse
import json
from pathlib import Path
import tempfile
import time

import construction_evidence as construction
from bundled_manifest_audit import manifest_open_audit
import compute_evidence as evidence
import smoke_gpu_session
from cube_package_evidence import configure
from smoke_live_phase_evidence import digest, run


def protected_source(session):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",'
              'movement={enabled=true},open={enabled=false},close={enabled=true}}')
    owner = session.open(173)
    time.sleep(1)
    selector = 'address:' + owner['address']
    diagnostic_log = session.out / 'hyprland.log'
    diagnostic_start = diagnostic_log.stat().st_size
    instance_start = session.instance_log.stat().st_size
    session.hc('hyprimate:profile', 'start')
    session.move(owner, 260, 190)
    time.sleep(.2)
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value="1",window=' +
               json.dumps(selector) + '})).ok)')
    if session.hc('getprop', selector, 'no_screen_share').strip() != 'true':
        raise RuntimeError('protected-source property did not apply')
    time.sleep(1)
    before = json.loads(session.hc('hyprimate:profile', 'stop'))
    session.hc('hyprimate:profile', 'start')
    session.move(owner, 340, 230)
    time.sleep(1)
    session.send('close', 173)
    time.sleep(2)
    after = json.loads(session.hc('hyprimate:profile', 'stop'))
    rows = lambda report: [row for row in report.get('styles', []) if row.get('domain') == 'window'
                           and row.get('drawn_frames', 0)]
    if not any(row.get('style') == 'shader' for row in rows(before)):
        raise RuntimeError(('no authorized shader draw before protection', before))
    if rows(after) or session.lookup(173) is not None:
        raise RuntimeError(('protected source drew or did not close', after))
    with diagnostic_log.open(errors='replace') as stream:
        stream.seek(diagnostic_start)
        log = stream.read()
    with session.instance_log.open(errors='replace') as stream:
        stream.seek(instance_start)
        instance_log = stream.read()
    if 'reason=protected' not in log or 'using native fallback' in instance_log:
        raise RuntimeError('protected source denial receipt missing or native fallback observed')
    return {'property': 'no_screen_share', 'authorized_profile': before,
            'protected_profile': after, 'denial_receipt': 'reason=protected'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--bundle-root', type=Path, required=True,
                        help='normal installed shaders directory, mounted read-only at the compiled root')
    parser.add_argument('--gpu-private-libs', type=Path, required=True)
    parser.add_argument('--recorder', type=Path)
    parser.add_argument('--receipts', action='store_true')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    root = args.bundle_root.resolve(strict=True)
    manifest = root / 'wasm-smoke' / 'effect.json'
    if not manifest.is_file() or not (manifest.parent / 'simulation.wasm').is_file():
        parser.error('bundle root must contain installed wasm-smoke/effect.json and simulation.wasm')
    recorder = construction.recorder_path(args.recorder)
    with tempfile.TemporaryDirectory(prefix='smoke-manifest-audit-') as audit_dir:
        audit_env, count_opens = manifest_open_audit(
            audit_dir, ['/usr/local/share/hyprimate/shaders/wasm-smoke/effect.json'])
        hyprland_env = audit_env | {'HYPRIMATE_SMOKE_SYNCHRONOUS_EVIDENCE': '1'}
        result = smoke_gpu_session.session_run(
            args.out, plugin, lambda session: (run(session, None, recorder, True, 'default') |
                                              {'protected_source': protected_source(session)}),
            private_lib=args.gpu_private_libs, child_env={}, hyprland_env=hyprland_env, bundle_root=root)
        opens = count_opens()
        if not opens:
            raise RuntimeError('installed Smoke manifest was never opened')
        result['installed_manifest_open_attempts'] = opens
    result['plugin_sha256'] = digest(plugin)
    result['bundle_root'] = str(root)
    result['package_files_sha256'] = {p.name: digest(p) for p in sorted(manifest.parent.iterdir()) if p.is_file()}
    evidence.save(args.out / 'result.json', result)
    print('HYPR_SMOKE_DEFAULT_WITNESS_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
