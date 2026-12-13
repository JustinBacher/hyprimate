#!/usr/bin/env python3
"""Exercise the installed Cube default on the isolated hardware-headless compositor.

Each invocation runs one case and variant in a fresh private compositor. The
headless output is not a physical display or an HDR/presentation measurement.
"""
import argparse
import json
import shutil
import tempfile
import time
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

import compute_evidence as evidence
import cube_coverage_evidence as coverage
from bundled_manifest_audit import manifest_open_audit
from cube_package_evidence import configure, difference
import smoke_gpu_session
from workspace_swipe_evidence import PRESENTED as FRAME_TIMESTAMP
import workspace_revocation_evidence as revocation
import workspace_late_fault_witness as late_fault

MANIFEST = '/usr/local/share/hyprimate/shaders/cube/effect.json'


def require(value, message):
    if not value:
        raise RuntimeError(message)


def configure_default(session, variant, duration=1900):
    configure(session, 'window={enabled=false,movement={enabled=false}},'
              'workspace={enabled=true,style="cube",options={cube={duration=' + str(duration) + ','
              'curve="linear",variant=' + json.dumps(variant) + '}}}')
    option = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:workspace:effect'))
    require(not option.get('str', ''), ('explicit workspace effect is set', option))
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"})')


def frames(report, style):
    return sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
               if row.get('domain') == 'workspace' and row.get('style') == style)


def profile(session, command):
    value = session.hc('hyprimate:profile', command)
    return json.loads(value) if command != 'start' else None


def assert_no_native(report):
    require(frames(report, 'cube') == 0, ('native Cube rendered', report))


def fenced_capture(session, label, newer_than):
    path = session.out / f'{label}.png'
    result = session.run_capture(['grim', '-l', '1', '-o', session.output, str(path)],
                                 extra={'WAYLAND_DEBUG': 'client'},
                                 capture_output=True, text=True, check=True, timeout=10)
    matches = FRAME_TIMESTAMP.findall(result.stderr)
    require(matches, 'capture has no compositor presentation timestamp')
    hi, lo, ns = map(int, matches[-1])
    stamp = ((hi << 32) | lo) * 1_000_000_000 + ns
    require(stamp > newer_than, ('capture did not advance', stamp, newer_than))
    with Image.open(path) as image:
        return image.convert('RGB'), stamp


def setup_controls(session, entries, background_min=20):
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false}); '
               'hl.animation({leaf="workspacesOut",enabled=false}); '
               'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false})')
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    stamp, baseline, stable = -1, None, 0
    deadline = time.monotonic() + 10
    while stable < 3:
        image, stamp = fenced_capture(session, 'fixture-background', stamp)
        samples = [image.getpixel((image.width * x // 4, image.height * y // 4))
                   for x in (1, 2, 3) for y in (1, 2, 3)]
        ready = all(max(pixel) > background_min for pixel in samples)
        stable = stable + 1 if ready and baseline is not None and difference(image, baseline) < .1 else 0
        baseline = image
        require(time.monotonic() < deadline, ('fixture background did not settle', samples))
        time.sleep(.1)
    endpoints, owners, previous_box = {}, {}, None
    scale = session.monitor()['scale']
    for number, name, position in entries:
        coverage.switch(session, number)
        coverage.wait_active(session, number)
        item = session.open(name)
        require(item['workspace']['id'] == number, ('fixture mapped on wrong workspace', number, item))
        owners[number] = item['address']
        session.move(item, *position)
        item = evidence.until(lambda: (w if (w := session.lookup(name)) and tuple(w['at']) == position else None), session.hypr)
        x, y = item['at']
        width, height = item['size']
        box = tuple(round(v * scale) for v in (x, y, x + width, y + height))
        bands = []
        if previous_box:
            l, t, r, b = previous_box
            cl, ct, cr, cb = box
            bands = [(l, t, min(r, cl), b), (max(l, cr), t, r, b),
                     (max(l, cl), t, min(r, cr), min(b, ct)),
                     (max(l, cl), max(t, cb), min(r, cr), b)]
            bands = [band for band in bands if band[2] > band[0] and band[3] > band[1]]
            require(bands, 'outgoing client has no independently testable area')
        deadline = time.monotonic() + 10
        last = None
        while True:
            image, stamp = fenced_capture(session, f'endpoint-{number}', stamp)
            visible = difference(image.crop(box), baseline.crop(box)) > 10
            erased = all(difference(image.crop(band), baseline.crop(band)) < 3 for band in bands)
            if visible and erased and last is not None and difference(image, last) < .1:
                break
            if time.monotonic() >= deadline:
                evidence.save(session.out / 'fixture-failure-state.json', {
                    'monitors': json.loads(session.hc('-j', 'monitors')),
                    'workspaces': json.loads(session.hc('-j', 'workspaces')),
                    'clients': json.loads(session.hc('-j', 'clients')),
                    'number': number, 'visible': visible, 'erased': erased,
                    'box': box, 'previous_box': previous_box, 'bands': bands})
                raise RuntimeError(('fixture failed visible/erased frame fence', number, visible, erased))
            last = image
            time.sleep(.05)
        endpoints[number] = image
        previous_box = box
    keys = list(endpoints)
    for index, a in enumerate(keys):
        for b in keys[index + 1:]:
            require(difference(endpoints[a], endpoints[b]) >= 10, ('indistinguishable endpoints', a, b))
    return endpoints, owners


def setup_scene(session):
    return setup_controls(session, [(n, coverage.NAMES[n], coverage.POSITIONS[n]) for n in (2, 3, 1)])[0]


def queued(session, variant):
    endpoints, owners = setup_controls(session, [(12, 'cube-queue-12', (440, 390)),
                                                  (13, 'cube-queue-13', (240, 210)),
                                                  (11, 'cube-queue-11', (90, 90))])
    def verify_owners():
        monitor = session.monitor()
        require(monitor['name'] == session.output and monitor['focused'] and
                not monitor['specialWorkspace']['address'], ('unexpected queue output or special workspace', monitor))
        for number, address in owners.items():
            item = session.lookup(f'cube-queue-{number}')
            require(item is not None and item['address'] == address and item['workspace']['id'] == number,
                    ('queue workspace owner changed', number, address, item))

    verify_owners()
    # Let disabled setup transitions retire before enabling the tested route.
    time.sleep(2)
    require(coverage.active(session) == 11, 'queue origin did not settle')
    # Receipt IDs are compositor-owned composition identities, not workspace
    # numbers. Calibrate them using three independently settled turns.
    configure_default(session, variant, 600)
    profile(session, 'start')
    for destination in (12, 13, 11):
        coverage.switch(session, destination)
        coverage.wait_active(session, destination)
        deadline = time.monotonic() + 10
        while True:
            image = session.snap(f'calibration-{destination}')
            if difference(image, endpoints[destination]) < 3:
                break
            require(time.monotonic() < deadline, ('calibration did not settle', destination))
            time.sleep(.2)
    calibration = profile(session, 'stop')
    assert_no_native(calibration)
    require(frames(calibration, 'shader') > 0, 'no calibration package draws')
    verify_owners()
    configure_default(session, variant, 4000)
    time.sleep(.5)
    require(coverage.active(session) == 11, 'queue origin changed during configuration')
    profile(session, 'start')
    start = time.monotonic()
    coverage.switch(session, 12)
    evidence.until(lambda: frames(profile(session, 'report'), 'shader') > 0, session.hypr)
    while True:
        first = session.snap('queue-leg-11-12')
        if min(difference(first, endpoints[11]), difference(first, endpoints[12])) >= 4:
            break
        require(time.monotonic() - start < 3.5, 'first queue leg never became visibly transitional in time')
        time.sleep(.05)
    require(time.monotonic() - start < 3.8, 'third destination was not requested during the first leg')
    coverage.switch(session, 13)
    # The second request occurs during leg one. Sample leg two only after the
    # first leg's configured four seconds, then check actual route receipts.
    time.sleep(max(0, start + 4.2 - time.monotonic()))
    while True:
        second = session.snap('queue-leg-12-13')
        if (min(difference(second, endpoints[12]), difference(second, endpoints[13])) >= 4 and
                difference(first, second) >= 4):
            break
        require(time.monotonic() - start < 7.5, 'second queue leg never became visibly distinct')
        time.sleep(.05)
    coverage.wait_active(session, 13)
    deadline = time.monotonic() + 12
    while True:
        final = session.snap('queue-final')
        if difference(final, endpoints[13]) < 3:
            break
        require(time.monotonic() < deadline, 'queue did not settle on destination 13')
        time.sleep(.25)
    report = profile(session, 'stop')
    assert_no_native(report)
    require(frames(report, 'shader') > 0, 'no queue package draws')
    verify_owners()
    return {'profile': report, 'calibration_profile': calibration, 'monitor': session.output, 'owners': owners,
            'expected_legs': [[11, 12], [12, 13]],
            'first_distance': [difference(first, endpoints[n]) for n in (11, 12)],
            'second_distance': [difference(second, endpoints[n]) for n in (12, 13)],
            'settled_distance': difference(final, endpoints[13])}


def protected(session, variant):
    endpoints = setup_scene(session)
    target = session.lookup(coverage.NAMES[2])
    selector = 'address:' + target['address']
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value="1",window='
               + json.dumps(selector) + '})).ok)')
    require(session.hc('getprop', selector, 'no_screen_share').strip() == 'true', 'protection did not apply')
    configure_default(session, variant)
    profile(session, 'start')
    coverage.switch(session, 2)
    coverage.wait_active(session, 2)
    time.sleep(2.2)
    image = session.snap('protected-settled')
    report = profile(session, 'stop')
    assert_no_native(report)
    require(frames(report, 'shader') == 0, ('protected workspace was captured', report))
    require(session.lookup(coverage.NAMES[2]) is not None, 'destination window disappeared')
    scale = session.monitor()['scale']
    x, y = target['at']
    width, height = target['size']
    box = tuple(round(v * scale) for v in (x + 10, y + 10, x + width - 10, y + height - 10))
    redacted = image.crop(box)
    require(max(high for _, high in redacted.getextrema()) <= 3,
            ('protected client pixels were not redacted', box, redacted.getextrema()))
    require(max(ImageStat.Stat(endpoints[2].crop(box)).mean) > 20,
            'unprotected destination control has no visible content')
    # Compare outside the protected box, excluding a small boundary around it.
    left, top, right, bottom = box
    bands = [(0, 0, image.width, max(0, top - 20)),
             (0, min(image.height, bottom + 20), image.width, image.height),
             (0, top, max(0, left - 20), bottom),
             (min(image.width, right + 20), top, image.width, bottom)]
    background = [sum(ImageStat.Stat(ImageChops.difference(image.crop(b), endpoints[2].crop(b))).mean) / 3
                  for b in bands if b[2] > b[0] and b[3] > b[1]]
    require(background and max(background) < 3, ('ordinary destination outside protected client differs', background))
    return {'profile': report, 'protected_address': selector, 'redacted_box': box,
            'redacted_extrema': redacted.getextrema(), 'outside_differences': background}


def late_revocation(session, variant, probe):
    session.hc('plugin', 'load', str(probe))
    try:
        setup_scene(session)
        # The existing probe identifies this title exactly.
        coverage.switch(session, 2)
        target = session.open('workspace-revocation')
        session.move(target, 420, 320)
        coverage.switch(session, 1)
        configure_default(session, variant)
        profile(session, 'start')
        coverage.switch(session, 2)
        evidence.until(lambda: frames(profile(session, 'report'), 'shader') > 0, session.hypr)
        session.hc('eval', 'assert(hl.plugin.workspace_revocation_test.arm())')
        evidence.until(lambda: 'workspace-revocation-probe recovery ready' in
                       (session.out / 'hyprland.log').read_text(errors='replace'), session.hypr)
        report = profile(session, 'stop')
        assert_no_native(report)
        require(frames(report, 'shader') > 0, 'no package draw before revocation')
        require(session.hc('getprop', 'address:' + target['address'], 'no_screen_share').strip() == 'false',
                'probe did not restore protection')
        return {'profile': report, 'target': target['address']}
    finally:
        if session.hypr.poll() is None:
            session.hc('plugin', 'unload', str(probe))


def swipe(session, variant, probe):
    session.hc('plugin', 'load', str(probe))
    try:
        setup_scene(session)
        configure_default(session, variant)
        session.hc('eval', 'hl.config({gestures={workspace_swipe_distance=300,workspace_swipe_cancel_ratio=0.5,'
                   'workspace_swipe_min_speed_to_force=0,workspace_swipe_invert=false,workspace_swipe_create_new=false}}); '
                   'hl.gesture({fingers=3,direction="horizontal",action="workspace"})')
        profile(session, 'start')
        results = []
        for phase, dx, count in [('end', 20, 10), ('end', -20, 10), ('cancel', 20, 2)]:
            before = coverage.active(session)
            session.hc('eval', 'hl.plugin.workspace_swipe_test.event("begin",0,0)')
            for _ in range(count):
                session.hc('eval', f'hl.plugin.workspace_swipe_test.event("update",{dx},0)')
                time.sleep(.016)
            session.hc('eval', f'hl.plugin.workspace_swipe_test.event("{phase}",0,0)')
            time.sleep(2.2)
            after = coverage.active(session)
            require((after == before) if phase == 'cancel' else (after != before),
                    ('gesture destination incorrect', phase, before, after))
            results.append({'phase': phase, 'before': before, 'after': after})
        report = profile(session, 'stop')
        assert_no_native(report)
        require(frames(report, 'shader') > 0, 'gestures produced no Cube package draw')
        return {'gestures': results, 'profile': report}
    finally:
        if session.hypr.poll() is None:
            session.hc('plugin', 'unload', str(probe))


def output_recreation(session, variant):
    endpoints = setup_scene(session)
    original = session.output
    control = 'cube-output-control'
    require(session.hc('output', 'create', 'headless', control) == 'ok', 'control output creation failed')
    session.hc('eval', f'hl.monitor({{output="{control}",mode="1280x960@60",position="1280x0",scale=1}})')
    evidence.until(lambda: any(m['name'] == control for m in json.loads(session.hc('-j', 'monitors'))), session.hypr)
    configure_default(session, variant)
    profile(session, 'start')
    coverage.switch(session, 2)
    evidence.until(lambda: frames(profile(session, 'report'), 'shader') > 0, session.hypr)
    require(session.hc('output', 'remove', original) == 'ok', 'active output removal failed')
    evidence.until(lambda: all(m['name'] != original for m in json.loads(session.hc('-j', 'monitors'))), session.hypr)
    session.output = control
    session.snap('surviving-output')
    require(session.hc('output', 'create', 'headless', original) == 'ok', 'output recreation failed')
    session.hc('eval', f'hl.monitor({{output="{original}",mode="1280x960@60",position="0x0",scale=1}})')
    evidence.until(lambda: any(m['name'] == original for m in json.loads(session.hc('-j', 'monitors'))), session.hypr)
    session.output = original
    time.sleep(2.2)
    image, stamp = fenced_capture(session, 'recreated-output', -1)
    target = session.lookup(coverage.NAMES[2])
    monitor = session.monitor()
    require(target is not None and target['workspace']['id'] == 2 and target['monitor'] == monitor['id'],
            ('recreated output does not own destination client', target, monitor))
    x, y = target['at']
    width, height = target['size']
    box = (x + 10, y + 10, x + width - 10, y + height - 10)
    error = difference(image.crop(box), endpoints[2].crop(box))
    require(error < 3, ('recreated output did not show ordinary destination client', box, error))
    report = profile(session, 'stop')
    assert_no_native(report)
    require(frames(report, 'shader') > 0, 'no package draw before output removal')
    # Start a new turn only after the old output was destroyed and recreated.
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false}); '
               'hl.animation({leaf="workspacesOut",enabled=false})')
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    session.hc('dispatch', f'hl.dsp.focus({{monitor="{original}"}})')
    coverage.switch(session, 21)
    coverage.wait_active(session, 21)
    fresh, owners = setup_controls(session, [(22, 'cube-recreated-destination', (440, 390)),
                                              (21, 'cube-recreated-source', (90, 90))], background_min=10)
    recreated_id = session.monitor()['id']
    for number, name in ((21, 'cube-recreated-source'), (22, 'cube-recreated-destination')):
        item = session.lookup(name)
        require(item and item['address'] == owners[number] and item['monitor'] == recreated_id,
                ('fresh workspace client is not on recreated output', number, item))
    configure_default(session, variant)
    profile(session, 'start')
    coverage.switch(session, 22)
    evidence.until(lambda: frames(profile(session, 'report'), 'shader') > 0, session.hypr)
    deadline = time.monotonic() + 8
    while True:
        mid = session.snap('recreated-healthy-midturn')
        if min(difference(mid, fresh[21]), difference(mid, fresh[22])) >= 4:
            break
        require(time.monotonic() < deadline, 'recreated output produced no visible new turn')
        time.sleep(.05)
    coverage.wait_active(session, 22)
    deadline = time.monotonic() + 10
    while True:
        final = session.snap('recreated-healthy-endpoint')
        if difference(final, fresh[22]) < 3:
            break
        require(time.monotonic() < deadline, 'fresh recreated turn did not settle on destination')
        time.sleep(.2)
    fresh_report = profile(session, 'stop')
    assert_no_native(fresh_report)
    require(frames(fresh_report, 'shader') > 0 and session.monitor()['id'] == recreated_id,
            ('fresh recreated-output shader frames missing', fresh_report))
    return {'profile': report, 'fresh_profile': fresh_report, 'removed': original, 'surviving': control,
            'recreated_client_crop': box, 'recreated_client_difference': error, 'frame_timestamp_ns': stamp,
            'fresh_destination_difference': difference(final, fresh[22]), 'recreated_monitor_id': recreated_id,
            'scope': 'active removal, recreated ordinary output and fresh package turn; no reusable-buffer leak claim'}


def missing(session, variant):
    endpoints = setup_scene(session)
    configure_default(session, variant)
    profile(session, 'start')
    coverage.switch(session, 2)
    coverage.wait_active(session, 2)
    time.sleep(2.2)
    image = session.snap('missing-bundle-settled')
    report = profile(session, 'stop')
    assert_no_native(report)
    require(frames(report, 'shader') == 0, ('missing bundle drew a stale shader', report))
    require(difference(image, endpoints[2]) < 3, 'ordinary destination did not recover')
    return {'profile': report, 'destination_difference': difference(image, endpoints[2])}


def fault(session, variant):
    endpoints = setup_scene(session)
    configure_default(session, variant, duration=4000)
    profile(session, 'start')
    coverage.switch(session, 2)
    evidence.until(lambda: frames(profile(session, 'report'), 'shader') > 0, session.hypr)
    coverage.wait_active(session, 2)
    deadline = time.monotonic() + 12
    while True:
        image = session.snap('fault-settled')
        if difference(image, endpoints[2]) < 3:
            break
        require(time.monotonic() < deadline, 'ordinary destination did not settle after fault')
        time.sleep(.2)
    report = profile(session, 'stop')
    assert_no_native(report)
    require(frames(report, 'shader') > 0, ('fault happened before any successful package draw', report))
    require(difference(image, endpoints[2]) < 3, 'ordinary destination did not recover after fault')
    return {'profile': report, 'destination_difference': difference(image, endpoints[2])}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--bundle-root', required=True, type=Path)
    parser.add_argument('--gpu-private-libs', required=True, type=Path)
    parser.add_argument('--variant', required=True, choices=('solid', 'inside_out'))
    parser.add_argument('--case', required=True, choices=('queued', 'protected', 'late-revocation', 'swipe', 'output-recreation', 'missing', 'fault'))
    parser.add_argument('--probe', type=Path)
    parser.add_argument('--scale', type=float, choices=(1, 1.5), default=1)
    args = parser.parse_args()
    if args.case in ('late-revocation', 'swipe') and args.probe is None:
        parser.error('--probe is required for this case')
    plugin = args.plugin.resolve(strict=True)
    root = args.bundle_root.resolve(strict=True)
    require((root / 'cube' / 'effect.json').is_file(), 'installed Cube bundle is missing')
    probe = args.probe.resolve(strict=True) if args.probe else None
    args.out.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(prefix='cube-default-') as temp:
        temp = Path(temp)
        if args.case in ('missing', 'fault'):
            private_root = temp / 'bundles'
            shutil.copytree(root, private_root)
            if args.case == 'missing':
                shutil.rmtree(private_root / 'cube')
            else:
                bundle = private_root / 'cube'
                late_fault.fixture(temp / 'fault-fixture')
                shutil.copyfile(temp / 'fault-fixture' / 'simulation.wasm', bundle / 'simulation.wasm')
                manifest = json.loads((bundle / 'effect.json').read_text())
                manifest['wasm'] = {'path': 'simulation.wasm', 'abi': 1}
                manifest['passes'].insert(0, {'name': 'fault', 'phase': 'update', 'cpu': 'step'})
                (bundle / 'effect.json').write_text(json.dumps(manifest))
        else:
            private_root = root
        audit_env, count_opens = manifest_open_audit(temp / 'audit', [MANIFEST])

        def run(session):
            if args.scale != 1:
                session.hc('eval', f'hl.monitor({{output="{session.output}",mode="1440x1080@60",position="0x0",scale={args.scale}}})')
                evidence.until(lambda: session.monitor()['scale'] == args.scale, session.hypr)
            cases = {'queued': lambda: queued(session, args.variant),
                     'protected': lambda: protected(session, args.variant),
                     'late-revocation': lambda: late_revocation(session, args.variant, probe),
                     'swipe': lambda: swipe(session, args.variant, probe),
                     'output-recreation': lambda: output_recreation(session, args.variant),
                     'missing': lambda: missing(session, args.variant),
                     'fault': lambda: fault(session, args.variant)}
            return cases[args.case]()

        result = smoke_gpu_session.session_run(args.out / 'session', plugin, run,
                    private_lib=args.gpu_private_libs, child_env={}, hyprland_env=audit_env, bundle_root=private_root)
        if args.case not in ('missing', 'protected'):
            require(count_opens() > 0, 'installed Cube manifest was not opened')
        result['manifest_open_attempts'] = count_opens()
    if args.case == 'queued':
        log = (args.out / 'session' / 'private-hyprland.log').read_text(errors='replace')
        pairs = [(m[0], m[1], m[2]) for m in coverage.PRESENTED.findall(log) if m[3] == 'shader']
        require(len(pairs) >= 5, ('missing calibration or queued route receipts', pairs))
        a, b, c, first, second = pairs[-5:]
        require(all(p[0] == result['monitor'] for p in (a, b, c, first, second)) and
                len({a[1], a[2], b[2]}) == 3 and a[2] == b[1] and
                c[1:] == (b[2], a[1]) and first == a and second == b,
                ('calibration and queued route identities disagree', pairs[-5:]))
        result['calibrated_and_queued_legs'] = pairs[-5:]
    if args.case == 'late-revocation':
        result['revocation'] = revocation.finalized_trace(args.out / 'session' / 'private-hyprland.log')
    if args.case == 'output-recreation':
        log = (args.out / 'session' / 'private-hyprland.log').read_text(errors='replace')
        pairs = [(m[0], m[1], m[2]) for m in coverage.PRESENTED.findall(log) if m[3] == 'shader']
        require(len(pairs) >= 2 and pairs[-1][0] == result['removed'] and
                pairs[-1][1:] != pairs[-2][1:], ('missing fresh recreated-output route receipt', pairs))
        result['recreated_route'] = pairs[-1]
    if args.case == 'missing':
        log = (args.out / 'session' / 'private-hyprland.log').read_text(errors='replace')
        receipt = 'bundled shader not found or outside its directory: bundled:cube'
        require(receipt in log, 'missing Cube package resolution receipt')
        result['missing_receipt'] = receipt
    if args.case == 'fault':
        log = (args.out / 'session' / 'private-hyprland.log').read_text(errors='replace')
        presented = log.find('workspace presented monitor=')
        declined = log.find('workspace shader declined', presented + 1)
        trap = log.lower().find('wasm trap', declined + 1)
        require(presented >= 0 and declined > presented and trap > declined,
                'missing ordered package presentation and WASM trap receipt')
        result['fault_receipt'] = log[declined:trap + 200]
    result.update(case=args.case, variant=args.variant, scale=args.scale,
                  scope='hardware-rendered headless; not physical HDR or presentation')
    evidence.save(args.out / 'result.json', result)
    print('CUBE_DEFAULT_WITNESS_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
