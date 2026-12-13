#!/usr/bin/env python3
"""Witness installed Planet Hop defaults in an isolated GPU headless session."""
import argparse
import json
from pathlib import Path
import shutil
import tempfile
import time

from PIL import ImageChops

from bundled_manifest_audit import manifest_open_audit
import compute_evidence as evidence
from construction_evidence import digest
import cube_coverage_evidence as coverage
from cube_default_witness import fenced_capture, frames, profile, require, setup_scene
from cube_package_evidence import configure, difference
import smoke_gpu_session as gpu
import workspace_late_fault_witness as late_fault

PLANET = Path('planet-hop')
MOUNT = Path('/usr/local/share/hyprimate/shaders')
MANIFESTS = ('effect.json', 'effect-wide.json', 'effect-live-layers.json', 'effect-wide-live-layers.json')


def configure_default(session, layout, window_mode, overlay_mode, duration):
    configure(session, 'window={enabled=false,movement={enabled=false}},'
              'workspace={enabled=true,style="planet_hop",options={planet_hop={'
              f'duration={duration},curve="linear",planet_layout={json.dumps(layout)},'
              f'window_mode={json.dumps(window_mode)},overlay_mode={json.dumps(overlay_mode)}' + '}}}')
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"}); '
               'hl.animation({leaf="workspacesOut",enabled=true,speed=14,bezier="default"})')
    expected = {'enabled': True, 'style': 'planet_hop', 'effect': '',
                'options:planet_hop:duration': duration, 'options:planet_hop:curve': 'linear',
                'options:planet_hop:overlay_mode': overlay_mode,
                'options:planet_hop:planet_layout': layout,
                'options:planet_hop:window_mode': window_mode}
    config = {key: json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:workspace:' + key))
              for key in expected}
    evidence.save(session.out / 'effective-config.json', config)
    actual = {key: next((row[k] for k in ('str', 'bool', 'int', 'float') if k in row), None)
              for key, row in config.items()}
    require(actual == expected, ('effective Planet default options do not match', expected, actual))
    return actual


def assert_no_native(report):
    require(frames(report, 'planet_hop') == 0, ('native Planet Hop rendered', report))


def sample_motion(session, endpoints, started, duration):
    time.sleep(max(0, started + .30 - time.monotonic()))
    stamp, previous, samples = -1, None, []
    for index in range(6):
        if time.monotonic() >= started + duration / 1000:
            break
        label = f'motion-{index}'
        image, stamp = fenced_capture(session, label, stamp)
        distances = {n: difference(image, endpoint) for n, endpoint in endpoints.items()}
        report = profile(session, 'report') if min(distances.values()) > 3 else None
        drawn = frames(report, 'shader') if report is not None else 0
        if not drawn:
            previous = None
            time.sleep(.12)
            continue
        change = difference(image, previous) if previous is not None else None
        samples.append({'image': label + '.png', 'presentation_ns': stamp,
                        'endpoint_differences': distances, 'motion_difference': change,
                        'shader_drawn_frames': drawn})
        if change is not None and change > 1:
            evidence.save(session.out / 'motion-profile.json', report)
            assert_no_native(report)
            return samples, stamp, report
        previous = image
        time.sleep(.12)
    raise RuntimeError(('no distinct, moving non-endpoint Planet frames', samples))


def observe_destination(session, destination, stamp):
    deadline = time.monotonic() + 6
    exact_stamps = []
    while time.monotonic() < deadline:
        image, stamp = fenced_capture(session, f'settled-{len(exact_stamps)}', stamp)
        delta = ImageChops.difference(image, destination)
        if delta.getbbox() is None:
            exact_stamps.append(stamp)
            if len(exact_stamps) == 2:
                return exact_stamps
        else:
            exact_stamps.clear()
        time.sleep(.10)
    raise RuntimeError('ordinary destination did not settle to the exact endpoint pixels')


def run(session, args):
    endpoints = setup_scene(session)
    require(coverage.active(session) == 1, 'ordinary source workspace is not active')
    duration = 4000 if args.case == 'fault' else 2000
    config = configure_default(session, args.layout, args.window_mode, args.overlay_mode, duration)
    profile(session, 'start')
    started = time.monotonic()
    coverage.switch(session, 2)
    motion, stamp, motion_report = [], -1, None
    if args.case != 'missing':
        motion, stamp, motion_report = sample_motion(session, endpoints, started, duration)
    coverage.wait_active(session, 2)
    time.sleep(max(0, started + duration / 1000 + .2 - time.monotonic()))
    settled = observe_destination(session, endpoints[2], stamp)
    report = profile(session, 'stop')
    evidence.save(session.out / 'turn-profile.json', report)
    assert_no_native(report)
    drawn = {row['style'] for row in report['styles']
             if row['domain'] == 'workspace' and row['drawn_frames'] > 0}
    expected = set() if args.case == 'missing' else {'shader'}
    require(drawn == expected, ('wrong workspace render owner', expected, drawn, report))
    active = coverage.active(session)
    require(active == 2, ('wrong settled active workspace', active))
    return {'effective_config': config, 'source_workspace': 1, 'destination_workspace': active,
            'topology': {'monitor': session.monitor(), 'clients': json.loads(session.hc('-j', 'clients')),
                         'workspaces': json.loads(session.hc('-j', 'workspaces'))},
            'version': json.loads(session.hc('-j', 'version')),
            'motion': motion, 'motion_profile': motion_report, 'profile': report,
            'exact_endpoint': True, 'settled_presentation_ns': settled}


def private_bundle(root, temp, case, selected):
    if case == 'healthy':
        return root
    private_root = temp / 'bundles'
    if case == 'missing':
        shutil.copytree(root, private_root, ignore=lambda directory, _: {PLANET.name}
                        if Path(directory) == root else set())
        return private_root
    shutil.copytree(root, private_root)
    late_fault.fixture(temp / 'fault-fixture')
    manifest_path = private_root / selected
    shutil.copyfile(temp / 'fault-fixture' / 'simulation.wasm', manifest_path.parent / 'simulation.wasm')
    manifest = json.loads(manifest_path.read_text())
    manifest['wasm'] = {'path': 'simulation.wasm', 'abi': 1}
    manifest['passes'].insert(0, {'name': 'fault', 'phase': 'update', 'cpu': 'step'})
    manifest_path.write_text(json.dumps(manifest))
    return private_root


def verify_log(log, case, monitor, selector):
    presented = next((match for match in coverage.PRESENTED.finditer(log)
                      if match[1] == monitor and match[4] == 'shader'), None)
    decline = f'[hyprimate] workspace shader declined monitor={monitor}: '
    if case == 'missing':
        receipt = f'bundled shader not found or outside its directory: {selector}'
        require(receipt in log and presented is None, 'missing package resolution or unexpected shader presentation')
        return {'missing_receipt': receipt}
    require(presented is not None, 'no successful workspace shader presentation receipt')
    result = {'presentation_receipt': presented[0]}
    if case == 'fault':
        start = log.find(decline)
        require(start > presented.end(), 'shader decline did not follow successful presentation')
        end = log.find('[hyprimate]', start + len(decline))
        fault = log[start:end if end != -1 else len(log)].rstrip()
        require('wasm trap' in fault.lower() and 'unreachable' in fault.lower(), 'missing injected WASM trap receipt')
        result['fault_receipt'] = fault
    else:
        require(decline not in log, 'healthy workspace shader declined')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--case', choices=('healthy', 'missing', 'fault'), required=True)
    parser.add_argument('--layout', choices=('focused', 'monitor', 'all', 'solar_system'), required=True)
    parser.add_argument('--window-mode', choices=('surface', 'floating', 'fade'), required=True)
    parser.add_argument('--overlay-mode', choices=('fade', 'hud'), default='fade',
                        help='Planet overlay mode (default: fade)')
    parser.add_argument('--out', type=Path, required=True, help='new evidence directory')
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--bundle-root', type=Path, required=True, help='installed shaders directory')
    parser.add_argument('--gpu-private-libs', type=Path, required=True)
    parser.add_argument('--pci', type=str.lower, default=gpu.DEFAULT_PCI, help=f'approved GPU ({gpu.DEFAULT_PCI})')
    args = parser.parse_args()
    if args.layout == 'focused' and args.window_mode == 'floating':
        parser.error('focused layout does not support floating windows')
    if args.pci != gpu.DEFAULT_PCI:
        parser.error(f'only approved PCI device {gpu.DEFAULT_PCI} is allowed')
    stem = 'effect' if args.layout == 'focused' else 'effect-wide'
    if args.overlay_mode == 'hud':
        stem += '-live-layers'
    selected = PLANET / f'{stem}.json'
    selector = 'bundled:planet-hop' if stem == 'effect' else f'bundled:planet-hop/{stem}'
    root = args.bundle_root.resolve()
    manifest = root / selected
    if not manifest.is_file() or manifest.resolve() != manifest:
        parser.error(f'--bundle-root must contain the installed regular manifest {selected}')
    plugin = args.plugin.resolve()
    if not plugin.is_file():
        parser.error('--plugin must be an existing file')
    private_lib = args.gpu_private_libs.resolve()
    if not private_lib.is_dir():
        parser.error('--gpu-private-libs must be an existing directory')
    out = args.out.resolve()
    if out.is_relative_to(root):
        parser.error('--out must be outside the installed bundle root')
    try:
        out.mkdir(parents=True, exist_ok=False)
    except OSError as error:
        parser.error(f'cannot create fresh --out directory: {error}')

    plugin_hash = digest(plugin)
    paths = [MOUNT / PLANET / name for name in MANIFESTS]
    audit_env, count_opens = manifest_open_audit(out / 'manifest-audit', paths)
    with tempfile.TemporaryDirectory(prefix='planet-default-', dir='/tmp') as temp:
        bundle = private_bundle(root, Path(temp), args.case, selected)
        result = gpu.session_run(out / 'session', plugin, lambda session: run(session, args),
                                 private_lib=private_lib, child_env={}, hyprland_env=audit_env,
                                 bundle_root=bundle, pci=args.pci)
    opens = {str(path): count_opens(path) for path in paths}
    opened = {path for path, count in opens.items() if count}
    expected_opens = set() if args.case == 'missing' else {str(MOUNT / selected)}
    require(opened == expected_opens, ('wrong installed Planet manifest opened', expected_opens, opens))
    log = (out / 'session' / 'private-hyprland.log').read_text(errors='replace')
    result.update(verify_log(log, args.case, result['topology']['monitor']['name'], selector))
    result.update(case=args.case, layout=args.layout, window_mode=args.window_mode,
                  overlay_mode=args.overlay_mode,
                  plugin=str(plugin), plugin_sha256=plugin_hash, bundle_root=str(root),
                  selected_manifest=str(MOUNT / selected), selector=selector, manifest_open_attempts=opens,
                  unload=json.loads((out / 'session' / 'unload-receipt.json').read_text()),
                  scope='hardware-rendered headless workspace turn; not physical presentation')
    evidence.save(out / 'result.json', result)
    print('PLANET_DEFAULT_WITNESS_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
