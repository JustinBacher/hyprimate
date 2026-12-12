#!/usr/bin/env python3
"""Witness one instance-only guest fault on the shipping bundled Liquid route.
``--bundled-dir`` is the disposable compiled-in shaders directory (read-only
here). No selector is set: effects asserted unset via getoption, style=
"liquid" alone selects bundled:wasm-liquid; durations follow
window_backend_duration_ms. Ordering comes from the single process log:
smoke-lifecycle observe-failed names target handle/fadeout, close/mapped
receipts are split by line position around it, and the one instance-fault
warning is counted in the instance log. Fault scope is per-instance only.
Limitations: windowsIn is disabled, so no Open shader proof is expected or
claimed; the fallback-only backend-wide latch branch is unreachable from
supported automatic selector styles and is not exercised or claimed here.
"""
import argparse
import hashlib
import json
import re
import shutil
import tempfile
import time
from pathlib import Path

from PIL import ImageChops

import compute_evidence as evidence
from bundled_manifest_audit import AuditPreparationError, manifest_open_audit
from cube_package_evidence import configure
from retained_close_recenter_witness import MARKS, mean, patch
from swarm_close_evidence import count_frames, require
from swarm_open_evidence import stable_wallpaper
DURATION_MS = 2400
SIZE = (440, 300)
FAULT_AT, SIBLING_AT = (32, 96), (560, 96)
HEALTHY_AT, RELOADED_AT = (72, 300), (72, 96)
MOVER_START, MOVER_POST = (72, 620), (340, 620)
DIAG_ENV = {'HYPRIMATE_SMOKE_SYNCHRONOUS_EVIDENCE': '1',
            'HYPRIMATE_SMOKE_PRIVATE_DIAGNOSTICS': 'lifecycle'}
WARNING = '[hyprimate] shader close instance fault:'
FIELD_RE = re.compile(r'(\w+)=([^\s]+)')

def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def option(session, name):
    return json.loads(session.hc('-j', 'getoption', name))

def require_unset(session):
    for event in ('open', 'close', 'move', 'resize'):
        value = option(session, f'plugin:hyprimate:window:{event}:effect')
        require(value.get('str', '') == '', ('effect not unset', event, value))
    require(option(session, 'plugin:hyprimate:window:style').get('str') == 'liquid',
            'style is not liquid')

def configure_bundled(session):
    settings = (
        'workspace={enabled=false},window={enabled=true,style="liquid",'
        'movement={enabled=true},'
        'open={enabled=true,effect_duration=1600,options={liquid={duration=1600}}},'
        'close={enabled=true,effect_duration=' + str(DURATION_MS)
        + ',options={liquid={duration=' + str(DURATION_MS) + '}}},'
        'move={effect_duration=' + str(DURATION_MS) + '},'
        'resize={effect_duration=' + str(DURATION_MS) + '}}')
    configure(session, settings)
    session.hc('eval',
               'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="fadeIn",enabled=false}); '
               'hl.animation({leaf="fadeOut",enabled=true,speed=40,bezier="default"})')
    require_unset(session)
    for name in ('close:effect_duration', 'close:options:liquid:duration',
                 'move:effect_duration'):
        value = option(session, 'plugin:hyprimate:window:' + name)
        require(value.get('int', value.get('float')) == DURATION_MS,
                ('duration did not stick', name, value))
    mon = session.monitor()
    require((mon['width'], mon['height'], mon['scale'], mon['transform'])
            == (1280, 960, 1, 0), ('unexpected monitor', mon))


def profile(session, command):
    r = session.hc('hyprimate:profile', command)
    return r if command == 'start' else json.loads(r)

def frames_any(report, route):
    return sum(r.get('drawn_frames', 0) for r in report.get('styles', [])
               if r.get('domain') == 'window' and r.get('style') == route)

def box(origin):
    return (origin[0], origin[1], origin[0] + SIZE[0], origin[1] + SIZE[1])

def erased(image, background, origin):
    return ImageChops.difference(image.crop(box(origin)), background.crop(box(origin))).getbbox() is None

def wait_erased(session, background, origins, label, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        image = session.snap(label)
        if all(erased(image, background, o) for o in origins):
            return image
        time.sleep(.25)
    raise RuntimeError(('boxes never erased', label, origins))

def mark_hits(image, origin, samples, swapped):
    hits = 0
    for sample, (_, u, v) in zip(samples, MARKS):
        expected = ([sample[2], sample[1], sample[0]] if swapped
                    else sample)
        actual = mean(image, patch(origin[0], origin[1], SIZE[0], SIZE[1], u, v))
        if max(abs(a - b) for a, b in zip(actual, expected)) < 45:
            hits += 1
    return hits


def same_address(left, right):
    try:
        return int(str(left), 16) == int(str(right), 16)
    except ValueError:
        return str(left).lower() == str(right).lower()

def samples_at(image, origin):
    return [mean(image, patch(origin[0], origin[1], SIZE[0], SIZE[1], u, v)) for _, u, v in MARKS]

def place(session, ident, origin):
    # Rule placement at map time: no session.move, so no Move event starts.
    rule = ('hl.window_rule({name="bundled-fault-' + ident
            + '",match={title="^PaperEvidence-' + ident + '$"},float=true,move="'
            + str(origin[0]) + ' ' + str(origin[1]) + '"})')
    session.hc('eval', rule)

def open_settled(session, ident, origin):
    place(session, ident, origin)
    session.open(ident, evidence_marks=MARKS)
    evidence.until(lambda: (i := session.lookup(ident))
                   and tuple(i['at']) == origin, session.hypr)
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        image = session.snap(f'flat-{ident}')
        # MARKS constants settle flat; swapped checks use sampled colors.
        if mark_hits(image, origin, [list(c) for c, _, _ in MARKS], False) >= 3:
            item = session.lookup(ident)
            require(tuple(item['size']) == SIZE, ('bad size', ident, item))
            return item
        time.sleep(.25)
    raise RuntimeError(('never settled flat', ident, origin))

def identity(session, ident):
    item = session.lookup(ident)
    require(item is not None, ('window missing', ident))
    return {'address': item['address'], 'at': list(item['at']), 'size': list(item['size'])}

def vec(fields, key):
    return [float(v) for v in fields[key].split(',')]

def parse_log(text):
    closes, mapped, life = [], [], []
    for pos, line in enumerate(text.splitlines()):
        if 'smoke-evidence ' not in line and 'smoke-lifecycle model ' not in line:
            continue
        f = dict(FIELD_RE.findall(line))
        if 'smoke-evidence close ' in line:
            closes.append(dict(pos=pos, fadeout=int(f['fadeout']), handle=f['handle'], route=f.get('route'), source=vec(f, 'source'), bounds=vec(f, 'bounds')))
        elif 'smoke-evidence mapped ' in line:
            mapped.append(dict(pos=pos, address=f['address'], handle=f['handle'], event=int(f['event']), source=vec(f, 'source'), bounds=vec(f, 'bounds')))
        elif 'smoke-lifecycle model ' in line:
            life.append(dict(pos=pos, branch=f['branch'], handle=f['handle'], fadeout=int(f['fadeout']), event=int(f['event'])))
    return closes, mapped, life

def read_parsed(session):
    return parse_log((session.out / 'hyprland.log').read_text(errors='replace'))

def warning_count(session):
    return session.instance_log.read_text(errors='replace').count(WARNING)

def padded(origin):
    return [origin[0] - 2, origin[1] - 2, SIZE[0] + 4, SIZE[1] + 4]

def check_close_rows(rows, origin, handle=None):
    require(rows, ('no close receipts', origin))
    for row in rows:
        require(row['route'] == 'lifecycle-pose-owner', ('route', row))
        require(handle is None or row['handle'] == handle, ('handle', row))
        require(all(abs(a - b) <= 1.5 for a, b in zip(row['source'], padded(origin))), ('source not padded box', row))
        require(all(abs(a - b) <= 1.5 for a, b in zip(row['bounds'], row['source'])), ('not fixed box', row))

def verify(session, ctx):
    configure_bundled(session)
    background = stable_wallpaper(session)
    obs = {'manifest': ctx['preflight'], 'audit_paths': ctx['audit_paths'],
           'limitations': [
               'per-instance fault scope only',
               'no Open shader proof: windowsIn disabled in this witness',
               'fallback-only backend-wide latch unreachable on supported '
               'automatic bundled selectors; not exercised or claimed']}
    for ident, origin in (('bundled-fault-target', FAULT_AT), ('bundled-fault-sibling', SIBLING_AT), ('bundled-fault-mover', MOVER_START)):
        open_settled(session, ident, origin)
    flat = session.snap('settled-flat')
    origins = (('target', FAULT_AT), ('sibling', SIBLING_AT), ('mover', MOVER_START))
    samples = {name: samples_at(flat, o) for name, o in origins}
    for name, origin in origins:
        flat_hits = mark_hits(flat, origin, samples[name], False)
        require(flat_hits >= 3 and mark_hits(flat, origin, samples[name], True) < flat_hits, ('not flat', name))
    mover_before = identity(session, 'bundled-fault-mover')
    baseline = ctx['count_opens']()
    require(baseline > 0, ('no baseline manifest opens', baseline))
    obs['manifest_opens_baseline'] = baseline
    # Independent Move active across the fault: start it just prior, no
    # second move until after the overlap verification below.
    profile(session, 'start')
    session.move(session.lookup('bundled-fault-mover'), *MOVER_POST)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        _, mapped, _ = read_parsed(session)
        if sum(same_address(r['address'], mover_before['address'])
               and r['event'] == 2 for r in mapped) >= 2:
            break
        time.sleep(.05)
    else:
        raise RuntimeError('mover Move never drew before closes')
    opens_before = ctx['count_opens']()
    session.send('close', 'bundled-fault-target')
    time.sleep(.09)
    session.send('close', 'bundled-fault-sibling')
    pre_best = 0
    for _ in range(5):
        image = session.snap('overlap-pre-fault')
        pre_best = max(pre_best, mark_hits(image, FAULT_AT, samples['target'], True))
        if mark_hits(image, FAULT_AT, samples['target'], True) >= 3:
            break
        time.sleep(.04)
    deadline = time.monotonic() + 10
    post_image = None
    while time.monotonic() < deadline:
        closes, mapped, life = read_parsed(session)
        failed = [r for r in life if r['branch'] == 'observe-failed']
        if failed and post_image is None:
            post_image = session.snap('overlap-post-fault')
            break
        time.sleep(.04)
    require(post_image is not None, 'observe-failed never appeared')
    wait_erased(session, background, [FAULT_AT, SIBLING_AT], 'overlap-erased')
    time.sleep(.35)
    overlap_profile = profile(session, 'stop')
    evidence.save(session.out / 'overlap-profile.json', overlap_profile)
    closes, mapped, life = read_parsed(session)
    failed = [r for r in life if r['branch'] == 'observe-failed'
              and r['event'] == 1 and r['fadeout'] > 0]
    require(len(failed) == 1,
            ('expected one Close observe-failed line', failed))
    failure = failed[0]
    entries = [r for r in life if r['branch'] == 'entry'
               and r['event'] == 1 and r['fadeout'] > 0]
    target_entry = [r for r in entries if r['fadeout'] == failure['fadeout']]
    sibling_entries = [r for r in entries if r['fadeout'] != failure['fadeout']]
    require(len(target_entry) == 1 and len(sibling_entries) == 1, ('close entries', entries))
    sibling_entry = sibling_entries[0]
    target_rows = [r for r in closes if r['fadeout'] == failure['fadeout']]
    sibling_rows = [r for r in closes if r['fadeout'] == sibling_entry['fadeout']]
    target_before = [r for r in target_rows if r['pos'] < failure['pos']]
    sibling_before = [r for r in sibling_rows if r['pos'] < failure['pos']]
    sibling_after = [r for r in sibling_rows if r['pos'] > failure['pos']]
    require(len(target_before) >= 2,
            ('target fadeout confirms before trap', failure, target_before))
    target_after = [r for r in target_rows if r['pos'] > failure['pos']]
    require(not target_after,
            ('target confirmed after observe-failed', target_after))
    instance_text = session.instance_log.read_text(errors='replace')
    process_text = (session.out / 'hyprland.log').read_text(errors='replace')
    require('wasm trap' in instance_text or 'wasm trap' in process_text,
            ('no wasm trap line in host logs',
             instance_text.count('wasm trap'),
             process_text.count('wasm trap')))
    require(sibling_before and sibling_after,
            ('sibling confirmations not across fault',
             len(sibling_before), len(sibling_after)))
    check_close_rows(target_rows, FAULT_AT, failure['handle'])
    check_close_rows(sibling_rows, SIBLING_AT, sibling_entry['handle'])
    mover_rows = [r for r in mapped
                  if same_address(r['address'], mover_before['address'])
                  and r['event'] == 2]
    both_sides = []
    for handle in {r['handle'] for r in mover_rows}:
        seq = [r for r in mover_rows if r['handle'] == handle]
        before = [r for r in seq if r['pos'] < failure['pos']]
        after = [r for r in seq if r['pos'] > failure['pos']]
        if before and after and len(seq) > 2:
            both_sides.append(handle)
    require(both_sides,
            ('no clean same-handle mover receipt sequence across fault',
             mover_before['address'], mover_rows[:2]))
    overlap_close = count_frames(overlap_profile, 'close', 'shader')
    overlap_mapped = count_frames(overlap_profile, 'shared', 'shader')
    overlap_liquid = frames_any(overlap_profile, 'liquid')
    require(overlap_close > 0 and overlap_mapped > 0 and overlap_liquid == 0,
            ('overlap profile frames', overlap_close, overlap_mapped,
             overlap_liquid))
    require(warning_count(session) == 1,
            ('expected exactly one instance-fault warning line',
             warning_count(session)))
    manifest_delta = ctx['count_opens']() - opens_before
    require(manifest_delta == 0,
            ('manifest opened during fault segment', opens_before,
             manifest_delta))
    require(pre_best >= 3, ('no pre-trap package pixels', pre_best))
    require(mark_hits(post_image, SIBLING_AT, samples['sibling'], True) >= 3, 'sibling pixels gone after fault')
    require(mark_hits(post_image, MOVER_POST, samples['mover'], True) >= 3, 'mover pixels gone after fault')
    mover_after = identity(session, 'bundled-fault-mover')
    require(same_address(mover_after['address'], mover_before['address'])
            and tuple(mover_after['at']) == MOVER_POST,
            ('mover identity changed across fault', mover_before, mover_after))
    obs['overlap'] = {
        'failure': failure,
        'target_confirmations_before': len(target_before),
        'target_confirmations_after': len(target_after),
        'sibling_fadeout': sibling_entry['fadeout'],
        'sibling_before': len(sibling_before),
        'sibling_after': len(sibling_after),
        'mover_handle': both_sides[0],
        'manifest_opens_delta': manifest_delta,
        'instance_warnings': warning_count(session),
        'shader_close_frames': overlap_close,
        'shader_mapped_frames': overlap_mapped,
        'liquid_frames': overlap_liquid,
        'wasm_trap_in_instance_log': instance_text.count('wasm trap'),
        'wasm_trap_in_process_log': process_text.count('wasm trap'),
    }
    # Fresh healthy same-event Close on a new fadeout.
    open_settled(session, 'bundled-fault-healthy', HEALTHY_AT)
    healthy_samples = samples_at(session.snap('healthy-flat'), HEALTHY_AT)
    profile(session, 'start')
    session.send('close', 'bundled-fault-healthy')
    best = 0
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline and best < 3:
        image = session.snap('healthy-close')
        best = max(best, mark_hits(image, HEALTHY_AT, healthy_samples, True))
        time.sleep(.08)
    wait_erased(session, background, [HEALTHY_AT], 'healthy-erased')
    healthy_profile = profile(session, 'stop')
    evidence.save(session.out / 'healthy-close-profile.json', healthy_profile)
    closes, mapped, life = read_parsed(session)
    healthy_entries = [r for r in life if r['branch'] == 'entry'
                       and r['event'] == 1 and r['fadeout'] > 0
                       and r['fadeout'] not in (failure['fadeout'],
                                                sibling_entry['fadeout'])]
    require(len(healthy_entries) == 1, ('healthy entries', healthy_entries))
    healthy_rows = [r for r in closes if r['fadeout'] == healthy_entries[0]['fadeout']]
    require(len(healthy_rows) >= 2, ('healthy confirms', healthy_rows))
    check_close_rows(healthy_rows, HEALTHY_AT, healthy_entries[0]['handle'])
    require(best >= 3, ('healthy package pixels', best))
    healthy_close = count_frames(healthy_profile, 'close', 'shader')
    healthy_liquid = frames_any(healthy_profile, 'liquid')
    require(healthy_close > 0 and healthy_liquid == 0,
            ('healthy Close profile frames', healthy_close, healthy_liquid))
    require(warning_count(session) == 1,
            ('instance-fault warning count changed after healthy Close',
             warning_count(session)))
    obs['healthy_close'] = {'fadeout': healthy_entries[0]['fadeout'], 'confirmations': len(healthy_rows), 'permuted_marks': best}
    session.close('bundled-fault-mover')
    wait_erased(session, background, [MOVER_POST], 'mover-erased')
    # Material check: ten unchanged props refreshes reopen nothing.
    opens_before_refresh = ctx['count_opens']()
    for _ in range(10):
        configure_bundled(session)
    refresh_delta = ctx['count_opens']() - opens_before_refresh
    require(refresh_delta == 0,
            ('unchanged props refreshes reopened the manifest',
             refresh_delta))
    require(warning_count(session) == 1,
            ('instance-fault warning count after props refreshes',
             warning_count(session)))
    obs['props_refresh'] = {'refreshes': 10,
                            'manifest_opens_delta': refresh_delta,
                            'warnings': warning_count(session)}
    # Genuine config reload as the audit tracer positive. Record readback;
    # reapply bundled settings + rules as a separate step only if reset.
    opens_before_reload = ctx['count_opens']()
    session.hc('reload')
    deadline = time.monotonic() + 8
    while ctx['count_opens']() <= opens_before_reload and time.monotonic() < deadline:
        time.sleep(.05)
    reload_delta = ctx['count_opens']() - opens_before_reload
    require(reload_delta > 0, ('reload never reopened manifest', reload_delta))
    style_after = option(session, 'plugin:hyprimate:window:style').get('str')
    reset = style_after != 'liquid' or any(option(session, f'plugin:hyprimate:window:{e}:effect').get('str', '') for e in ('open', 'close', 'move', 'resize'))
    if reset:
        configure_bundled(session)
        place(session, 'bundled-fault-reloaded', RELOADED_AT)
    require_unset(session)
    open_settled(session, 'bundled-fault-reloaded', RELOADED_AT)
    session.close('bundled-fault-reloaded')
    wait_erased(session, background, [RELOADED_AT], 'reloaded-erased')
    obs['forced_reload'] = {'manifest_opens_delta': reload_delta, 'style_after_reload': style_after, 'settings_reset_and_reapplied': reset, 'post_reload_close_erased': True}
    return obs

def preflight(bundled_dir):
    package = bundled_dir / 'wasm-liquid'
    manifest = package / 'effect.json'
    require(manifest.is_file(), ('staged manifest missing', str(manifest)))
    data = json.loads(manifest.read_text())
    life = data.get('window_lifecycle') or {}
    caps = ((data.get('event_capabilities') or {}).get('close') or {})
    declared = set(caps.get('required') or []) | set(caps.get('optional') or [])
    require(data.get('version') == 2 and set(data.get('events') or []) >= {'open', 'move', 'close'} and (data.get('wasm') or {}).get('abi') == 1 and life.get('version') == 1 and 'worker' not in life and life.get('close_placement') == 'fixed' and 'retained_close_recenter' not in declared, ('bad staged manifest', data))
    names = {(data.get('wasm') or {}).get('path')}
    for p in data.get('passes') or []:
        names.update(p[k] for k in ('fragment', 'vertex') if p.get(k))
    hashes = {}
    for name in sorted(n for n in names if n):
        path = package / name
        require(path.is_file(), ('staged member missing', name))
        hashes[name] = sha256(path)
    return {'bundled_dir': str(bundled_dir), 'manifest': str(manifest),
            'manifest_sha256': sha256(manifest), 'members_sha256': hashes}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--bundled-dir', type=Path, required=True, help='compiled-in shaders dir (wasm-liquid/); read-only')
    parser.add_argument('--runtime-root', type=Path, default=Path('/tmp'))
    args = parser.parse_args()
    output = args.output.resolve()
    bundled_dir = args.bundled_dir.resolve(strict=True)
    lexical = args.bundled_dir.absolute() / 'wasm-liquid' / 'effect.json'
    audit_paths = list(dict.fromkeys(str(c) for c in (bundled_dir / 'wasm-liquid' / 'effect.json', lexical)))
    ctx = {'preflight': preflight(bundled_dir), 'audit_paths': audit_paths}
    output.parent.mkdir(parents=True, exist_ok=True)
    audit_work = Path(tempfile.mkdtemp(prefix=f'.{output.name}.audit-',
                                       dir=str(output.parent)))
    copied = []
    try:
        child_env, count_opens = manifest_open_audit(audit_work, audit_paths)
    except AuditPreparationError:
        shutil.rmtree(audit_work, ignore_errors=True)
        raise
    ctx['count_opens'] = count_opens
    try:
        result = evidence.session_run(output, args.plugin.resolve(strict=True), args.render_node.resolve(strict=True), 'native', lambda session: verify(session, ctx), runtime_root=args.runtime_root.resolve(strict=True), child_env=DIAG_ENV | child_env)
    finally:
        if output.is_dir():
            dest = output / 'manifest-audit'
            for src in sorted(audit_work.rglob('*')):
                if src.is_file():
                    target = dest / src.relative_to(audit_work)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(src, target)
                    copied.append(str(target.relative_to(output)))
        shutil.rmtree(audit_work, ignore_errors=True)
    private_log = (output / 'private-hyprland.log').read_text(errors='replace')
    require(private_log.count(WARNING) == 1,
            ('drained instance-fault warning count', private_log.count(WARNING)))
    require('package backend faulted' not in private_log and
            'using native fallback' not in private_log,
            'unexpected native renderer substitution in drained log')
    result['drained_instance_fault_warnings'] = private_log.count(WARNING)
    result['plugin_sha256'] = sha256(args.plugin.resolve(strict=True))
    result['manifest_audit_files'] = copied
    evidence.save(output / 'observations.json', result)
    print('Bundled runtime fault evidence written to', output)
if __name__ == '__main__':
    main()
