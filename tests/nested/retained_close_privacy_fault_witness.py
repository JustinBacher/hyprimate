#!/usr/bin/env python3
"""Witness private stock window lifecycle cleanup, lock and WASM fuel isolation.

Uses the existing nested compositor, screenshot and real session-lock fixtures.
Mapped protection revocation is not a proof of post-unmap revocation or capture exclusion.
"""
import argparse
import json
import re
from pathlib import Path
import shutil
import subprocess
import sys
import time

import numpy as np

from bubble_backdrop_witness import BubbleDisplay
import burn_capture_exclusion as display
import compute_evidence as evidence
from cube_package_evidence import configure
from retained_close_recenter_witness import DEFAULT_PACKAGE, MARKS, mean, patch, require
from swarm_open_evidence import stable_wallpaper

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests/nested/fixtures/retained-close-lifecycle'
DURATION = 6000
REPEAT_CYCLES = 8


def setup(session, package, duration=DURATION):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=false},open={enabled=false,effect=""},'
              'close={enabled=true,effect=' + json.dumps(str(package)) +
              ',effect_duration=' + str(duration) + '},move={effect=""},resize={effect=""}}')
    selected = json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:window:close:effect'))
    require(selected.get('str') == str(package), ('package selection failed', selected))
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    monitor = session.monitor()
    require((monitor['width'], monitor['height'], monitor['scale'], monitor['transform']) ==
            (1280, 960, 1, 0), ('unexpected monitor', monitor))
    stable_wallpaper(session)


def open_at(session, name, x):
    client = session.open(name, evidence_marks=MARKS)
    session.move(client, x, 96)
    evidence.until(lambda: (item := session.lookup(name)) and tuple(item['at']) == (x, 96),
                   session.hypr)
    time.sleep(.5)
    return client


def close_visible(session, name):
    before = session.snap(name + '-mapped')
    sources = [mean(before, patch(72, 96, 440, 300, u, v)) for _, u, v in MARKS]
    for actual, (expected, _, _) in zip(sources, MARKS):
        require(max(abs(a - b) for a, b in zip(actual, expected)) < 30,
                ('mapped source marker missing', actual, expected))
    session.close(name)
    time.sleep(.4)
    image = session.snap(name + '-close')
    markers = []
    for source, (_, u, v) in zip(sources, MARKS):
        actual = mean(image, patch(420, 330, 440, 300, u, v))
        expected = [source[2], source[0], source[1]]
        require(max(abs(a - b) for a, b in zip(actual, expected)) < 45,
                ('retained Close marker missing', actual, expected))
        markers.append({'expected': expected, 'actual': actual})
    return markers


def lock_case(session):
    setup(session, DEFAULT_PACKAGE)
    client = open_at(session, 'privacy-close', 72)
    markers = close_visible(session, 'privacy-close')
    # An unmapped Close owner is no longer addressable by Hyprland's getprop.
    owner_property = session.hc('getprop', 'address:' + client['address'], 'no_screen_share')
    log = session.out / 'session-lock.log'
    lock = session.start(log, ['env', 'LD_PRELOAD=libgtk4-layer-shell.so.0', sys.executable,
                               str(ROOT / 'tests/nested/shader_evidence.py'), '--lock-fixture'],
                         stdin=subprocess.PIPE)
    evidence.until(lambda: 'LOCKED' in log.read_text(errors='replace'), lock)
    time.sleep(.3)
    image = session.snap('locked')
    extrema = image.getextrema()
    pixel = image.getpixel((240, 220))
    require(all(high - low <= 1 for low, high in extrema) and
            28 <= pixel[0] <= 38 and 42 <= pixel[1] <= 52 and 63 <= pixel[2] <= 73,
            ('lock surface not uniform or lock sentinel missing', extrema, pixel))
    lock.stdin.write(b'unlock\n')
    lock.stdin.flush()
    require(lock.wait(timeout=5) == 0, 'private lock client failed to unlock')
    return {'close_markers': markers, 'owner_property_after_unmap': owner_property,
            'lock_pixel': pixel, 'locked_extrema': extrema, 'lock_exit': lock.returncode,
            'scope': 'Private display lock surface only; screenshot does not prove capture exclusion.'}


def repeated_case(session):
    duration = 2500
    setup(session, DEFAULT_PACKAGE, duration)
    cycles = []

    def one_cycle(index):
        name = f'privacy-repeat-{index}'
        open_at(session, name, 72)
        markers = close_visible(session, name)
        gone = session.lookup(name) is None
        # Lookup-gone proves the client disappeared, not that a destroy callback fired.
        require(gone, ('window not gone after Close', name))
        settle = duration / 1000 + .6
        time.sleep(settle)
        require(session.lookup(name) is None, ('window reappeared', name))
        return {'index': index, 'name': name, 'close_markers': markers,
                'lookup_gone_after_close': gone,
                'dying_retained_marker_present': True,
                'settle_after_close_s': settle}

    for index in range(1, REPEAT_CYCLES // 2 + 1):
        cycles.append(one_cycle(index))
    session.hc('eval', 'hl.window_rule({name="privacy-protected",match={title="^PaperEvidence-privacy-protected$"},'
               'float=true,move="72 96",no_screen_share=1})')
    protected_name = 'privacy-protected'
    client = session.open(protected_name, evidence_marks=MARKS)
    session.move(client, 72, 96)
    evidence.until(lambda: (item := session.lookup(protected_name)) and tuple(item['at']) == (72, 96),
                   session.hypr)
    address = 'address:' + client['address']
    require(session.hc('getprop', address, 'no_screen_share') == 'true',
            'protected-from-birth rule did not apply')
    mapped = session.snap('privacy-protected-mapped')
    sources = [mean(mapped, patch(72, 96, 440, 300, u, v)) for _, u, v in MARKS]
    session.close(protected_name)
    time.sleep(.4)
    image = session.snap('privacy-protected-close')
    for source, (_, u, v) in zip(sources, MARKS):
        actual = mean(image, patch(420, 330, 440, 300, u, v))
        expected = [source[2], source[0], source[1]]
        require(max(abs(a - b) for a, b in zip(actual, expected)) >= 45,
                ('protected window retained a Close marker', actual, expected))
    time.sleep(duration / 1000 + .6)
    protected = {'name': protected_name, 'no_screen_share': True,
                 'retained_marker_absent': True,
                 'lookup_gone_after_close': session.lookup(protected_name) is None}
    for index in range(REPEAT_CYCLES // 2 + 1, REPEAT_CYCLES + 1):
        cycles.append(one_cycle(index))
    return {'cycles': cycles, 'protected': protected, 'cycle_count': len(cycles),
            'scope': ('Isolated sequential public Close cycles: each closes, waits lookup-gone '
                      'and settles past the Close duration before the next opens. Lookup-gone is '
                      'client disappearance only, never proof a destroy-final callback fired. '
                      'Dying-safe: lookup is gone yet the retained marker is still present at '
                      '+0.4s in close_visible. Protected-from-birth creates no privacy record, so '
                      'owner_privacy is Unknown for it; the observable denial is no retained marker '
                      'and no registry track for that Close. Per-cycle association, exact protected '
                      'exclusion and baseline convergence are checked from pre-track/track sizes in '
                      'privacy_registry_summary; destroy-final callbacks are recorded only if '
                      'observed (absence is not a failure).')}


def privacy_registry_summary(log, cycle_count, expect_convergence=True):
    # Log wording shared with CHyprWindowPort diagnostics in HyprWindowPort.cpp:
    #   owner privacy registry size=N event=bind
    #   owner privacy registry size=N event=pre-track before=M reclaimed=K owner=W
    #   owner privacy registry size=N event=track owner=W
    #   owner privacy registry size=N event=destroy-final owner=W (optional)
    # Event names are hyphenated, so the parser must accept '-' (a bare word pattern
    # silently drops destroy-final and pre-track association).
    pattern = re.compile(r'owner privacy registry size=(\d+) event=([\w-]+)'
                         r'(?: before=(\d+) reclaimed=(\d+))?(?: owner=(\d+))?')
    events = [{'kind': kind, 'size': int(size),
               'before': int(before) if before else None,
               'reclaimed': int(reclaimed) if reclaimed else None,
               'owner': int(owner) if owner else None}
              for size, kind, before, reclaimed, owner in pattern.findall(log)]
    binds = [event['size'] for event in events if event['kind'] == 'bind']
    require(binds, 'missing owner privacy registry bind diagnostic (HYPRIMATE_DIAGNOSTICS build required)')
    baseline = binds[0]
    tracks = [(event['size'], event['owner']) for event in events if event['kind'] == 'track']
    pre_tracks = [event for event in events if event['kind'] == 'pre-track']
    finals = [(event['size'], event['owner']) for event in events if event['kind'] == 'destroy-final']
    # Association per completed cycle: exactly one distinct tracked owner per
    # unprotected cycle. The protected Close must contribute none, so the track
    # count is exact rather than merely sufficient.
    require(len(tracks) == cycle_count,
            ('expected one registry track per unprotected cycle and none for the protected Close',
             cycle_count, tracks))
    require(all(owner is not None for _, owner in tracks), ('track without owner', tracks))
    require(len({owner for _, owner in tracks}) == cycle_count, ('duplicate registry owners', tracks))
    for event in pre_tracks:
        require(event['before'] is not None and event['reclaimed'] is not None and
                event['before'] - event['reclaimed'] == event['size'],
                ('malformed pre-track registry diagnostic', event))
    # Latest sweep association preceding each track, in log order. A pre-track
    # whose owner is never tracked (e.g. a protected attempt that reached the
    # sweep) is recorded as an orphan, not silently dropped.
    pending = {}
    associated = []
    for event in events:
        if event['kind'] == 'pre-track':
            pending[event['owner']] = event
        elif event['kind'] == 'track':
            associated.append(pending.pop(event['owner'], None))
    if pre_tracks:
        require(all(item is not None for item in associated),
                ('track without a preceding pre-track sweep association for its cycle',
                 tracks, [event['owner'] for event in pre_tracks]))
    # destroy-final is optional evidence, recorded faithfully: absence is not a
    # failure (a weakly expired window may never dispatch it), but any observed
    # callback must name a tracked owner once, in track order.
    final_owners = [owner for _, owner in finals]
    require(len(set(final_owners)) == len(final_owners), ('duplicate destroy-final owners', finals))
    track_owners = [owner for _, owner in tracks]
    require(all(owner in track_owners for owner in final_owners),
            ('destroy-final for an untracked owner', tracks, finals))
    remaining = iter(track_owners)
    require(all(any(owner == tracked for tracked in remaining) for owner in final_owners),
            ('destroy-final owners out of track order', tracks, finals))
    final_by_owner = {owner: size for size, owner in finals}
    converged = (all(size == baseline + 1 for size, _ in tracks) and
                 all(event['size'] == baseline for event in pre_tracks))
    if expect_convergence:
        require(converged,
                ('privacy registry did not converge to baseline: track/pre-track sizes grew instead '
                 'of returning to baseline between completed cycles (use --measure-privacy-growth '
                 'only to measure a pre-fix plugin)',
                 {'baseline_size': baseline, 'track_sizes': [size for size, _ in tracks],
                  'pre_track_sizes': [event['size'] for event in pre_tracks],
                  'pre_track_before_sizes': [event['before'] for event in pre_tracks]}))
    per_cycle = [{'index': index + 1, 'owner': owner, 'track_size': size,
                  'delta_vs_baseline_at_track': size - baseline,
                  'pre_track_size': item['size'] if item else None,
                  'pre_track_before_size': item['before'] if item else None,
                  'pre_track_reclaimed': item['reclaimed'] if item else None,
                  'destroy_final_observed': owner in final_by_owner,
                  'destroy_final_size': final_by_owner.get(owner)}
                 for index, ((size, owner), item) in enumerate(zip(tracks, associated))]
    return {'mode': 'fix-expected' if expect_convergence else 'measurement-only',
            'fix_expected': expect_convergence,
            'baseline_size': baseline, 'bind_count': len(binds),
            'baseline_definition': 'event=bind size in this fresh isolated session log (new CHyprWindowPort)',
            'track_sizes': [size for size, _ in tracks],
            'pre_track_sizes': [event['size'] for event in pre_tracks],
            'pre_track_before_sizes': [event['before'] for event in pre_tracks],
            'pre_track_reclaimed_counts': [event['reclaimed'] for event in pre_tracks],
            'pre_track_owners': [event['owner'] for event in pre_tracks],
            'pre_track_owners_without_track': list(pending),
            'destroy_final_sizes': [size for size, _ in finals],
            'destroy_final_owners': final_owners,
            'destroy_final_count': len(finals),
            'final_callbacks': 'observed' if finals else 'absent (optional; absence is not a failure)',
            'delta_vs_baseline_at_track': [size - baseline for size, _ in tracks],
            'delta_vs_baseline_at_pre_track': [event['size'] - baseline for event in pre_tracks],
            'delta_vs_baseline_at_destroy_final': [size - baseline for size, _ in finals],
            'growth_at_last_track': tracks[-1][0] - baseline,
            'converged_to_baseline': converged,
            'owners_in_track_order': track_owners,
            'per_cycle': per_cycle,
            'protected_exclusion': ('exact: one distinct track owner per completed unprotected cycle '
                                    'and no track at all for the protected Close'),
            'stable_observation_points': [
                'bind: fresh port, before any tracking',
                'pre-track: after the sweep at association, before push_back (size= after sweep, '
                'before= size before sweep, reclaimed= swept count)',
                'track: immediately after push_back in track_owner_privacy',
                'destroy-final: optional, in the destroy listener beside final_unprotected'],
            'comparison': ('fresh-baseline: delta = size_at_event - bind baseline in the same log. '
                           'Each cycle settles past its Close duration before the next opens, so the '
                           'next pre-track/track sizes also reflect reclamation between cycles. '
                           'Converged means every track is baseline+1 and every pre-track sweep '
                           'returns the registry to baseline.'),
            'limitation': ('Client disappearance (lookup-gone) is not proof that a destroy callback '
                           'fired: destroy-final is recorded only when actually observed and its '
                           'absence never fails this witness; reclamation is instead proved by the '
                           'next cycle pre-track before/size and track sizes. No post-entry-end '
                           'callback exists. Requires a HYPRIMATE_DIAGNOSTICS build. Registry size '
                           'is the vector length, not RSS.')}


def fuel_case(session, package):
    setup(session, package)
    open_at(session, 'healthy-fuel', 72)
    markers = close_visible(session, 'healthy-fuel')
    open_at(session, 'exhaust-fuel', 32)
    session.close('exhaust-fuel')
    time.sleep(.4)
    session.hc('hyprimate:profile', 'start')
    time.sleep(.4)
    after = session.snap('healthy-after-fault')
    profile = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'profile.json', profile)
    draws = [row for row in profile['styles'] if row.get('domain') == 'window' and
             row.get('operation') == 'close' and row.get('drawn_frames', 0)]
    require(draws and all(row.get('style') == 'shader' for row in draws),
            ('healthy sibling did not draw exclusively through shader', draws))
    for marker, (_, u, v) in zip(markers, MARKS):
        actual = mean(after, patch(420, 330, 440, 300, u, v))
        require(max(abs(a - b) for a, b in zip(actual, marker['expected'])) < 45,
                ('healthy sibling marker missing after fault', actual, marker))
    return {'close_markers_before_fault': markers, 'draws_after_fault': draws,
            'scope': 'One preexisting healthy sibling after a separate Close exhausts guest fuel.'}


def marker_package(out, event):
    folder = out / f'{event}-marker'
    folder.mkdir()
    manifest = json.loads(DEFAULT_PACKAGE.read_text())
    manifest['events'] = [event]
    if event == 'open':
        manifest.pop('event_capabilities')
    (folder / manifest['fragment']).write_text(
        'layout(location=0) out vec4 color; void main() { color = vec4(1,0,1,1); }\n')
    package = folder / 'effect.json'
    package.write_text(json.dumps(manifest))
    return package


def marker_pixels(image):
    rgb = np.asarray(image.convert('RGB'))
    return int(((rgb[:, :, 0] > 240) & (rgb[:, :, 1] < 15) & (rgb[:, :, 2] > 240)).sum())


def mapped_protection(session, package):
    session.hc('eval', 'hl.config({decoration={blur={enabled=false}}}); '
               'hl.window_rule({name="mapped-revocation",match={title="^PaperEvidence-mapped-revocation$"},'
               'float=true,move="72 96"})')
    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=false},close={enabled=false},open={enabled=true,effect=' +
              json.dumps(str(package)) + ',effect_duration=12000}}')
    time.sleep(.5)
    started = time.monotonic()
    session.send('open', 'mapped-revocation', width=440, height=300,
                 construction='light', evidence_marks=MARKS)
    client = evidence.until(lambda: session.lookup('mapped-revocation'), session.scene)
    before = evidence.until(lambda: (n := marker_pixels(session.outer_snap('before-revoke'))) > 500 and n,
                            session.hypr)
    address = 'address:' + client['address']
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",value="1",window=' +
               json.dumps(address) + '})).ok)')
    require(session.hc('getprop', address, 'no_screen_share') == 'true', 'mapped protection not applied')
    def restored():
        image = session.outer_snap('after-revoke')
        if marker_pixels(image):
            return None
        require(time.monotonic() - started < 6, 'effect may have finished before protection took effect')
        return image
    after = evidence.until(restored, session.hypr)
    for expected, u, v in MARKS:
        actual = mean(after, patch(72, 96, 440, 300, u, v))
        require(max(abs(a - b) for a, b in zip(actual, expected)) < 30,
                ('ordinary protected client did not return after mapped revocation', actual, expected))
    captured = session.capture_inner_once()
    for expected, u, v in MARKS:
        actual = mean(captured, patch(72, 96, 440, 300, u, v))
        require(max(abs(a - b) for a, b in zip(actual, expected)) >= 45,
                ('protected fiducial appeared in the inner output capture', actual, expected))
    session.close('mapped-revocation')
    return {'unprotected_marker_pixels': before, 'protected_marker_pixels': 0,
            'ordinary_client_restored': True, 'protected_fiducials_visible_in_this_capture': False}


def transition_cleanup(session, package, action):
    setup(session, package, 12000)
    if action == 'output-recreation':
        primary, secondary = session.output, 'CLOSE-WITNESS-SECONDARY'
        session.hc('eval', 'hl.monitor({output=' + json.dumps(secondary) +
                   ',mode="640x480@60",position="1280x0",scale=1})')
        require(session.hc('output', 'create', 'wayland', secondary) == 'ok', 'secondary output not created')
    open_at(session, action, 72)
    session.close(action)
    started = time.monotonic()
    before = evidence.until(lambda: (n := marker_pixels(session.snap('before-action'))) > 500 and n,
                            session.hypr)
    if action == 'reload':
        require(session.hc('reload') == 'ok', 'private configuration reload failed')
    else:
        require(session.hc('output', 'remove', primary) == 'ok', 'owner output was not removed')
        monitors = lambda: json.loads(session.hc('monitors', '-j'))
        evidence.until(lambda: all(m['name'] != primary for m in monitors()), session.hypr)
        session.output = secondary
        require(marker_pixels(session.snap('other-output')) == 0, 'retired pixels moved to the other output')
        session.hc('eval', 'hl.monitor({output=' + json.dumps(primary) +
                   ',mode="1280x960@60",position="0x0",scale=1})')
        require(session.hc('output', 'create', 'wayland', primary) == 'ok', 'owner output was not recreated')
        evidence.until(lambda: any(m['name'] == primary for m in monitors()), session.hypr)
        session.output = primary
    time.sleep(.4)
    after = marker_pixels(session.snap('after-action'))
    require(time.monotonic() - started < 8, 'Close may have retired before the action was observed')
    require(after == 0, (action, 'stale Close marker', after))
    return {'before_marker_pixels': before, 'after_marker_pixels': after}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', type=Path)
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'))
    parser.add_argument('--private-net-parent', help=argparse.SUPPRESS)
    parser.add_argument('--repeated-privacy-only', action='store_true',
                        help='Run only privacy-related cycles, skipping unrelated scenes')
    parser.add_argument('--measure-privacy-growth', action='store_true',
                        help='Legacy measurement only: record registry growth for a pre-fix '
                             'plugin without asserting baseline convergence (default asserts it)')
    args = parser.parse_args()
    display.enter_private_network_namespace(sys.argv, args.private_net_parent)
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    plugin = args.plugin.resolve(strict=True)
    node = evidence.resolve_render_node(args.render_node)
    runtime = args.runtime_root.resolve(strict=True)
    package_dir = out / 'fuel-package'
    package_dir.mkdir()
    for name in ('effect.json', 'copy.frag'):
        shutil.copyfile(FIXTURE / name, package_dir / name)
    subprocess.run([evidence.wasm_tool('clang'), '--target=wasm32', '-O2', '-ffreestanding', '-I',
                    str(ROOT / 'sdk/include'), '-c', str(FIXTURE / 'fuel_exhaustion.c'),
                    '-o', str(package_dir / 'simulation.o')], check=True)
    subprocess.run([evidence.wasm_tool('wasm-ld'), '--no-entry', '--export-memory', str(package_dir / 'simulation.o'),
                    '-o', str(package_dir / 'simulation.wasm')], check=True)
    if args.repeated_privacy_only:
        # Privacy-only mode: run only repeated privacy cycles, skip unrelated scenes
        repeated = evidence.session_run(out / 'repeated-privacy', plugin, node, 'native',
                                        repeated_case, runtime_root=runtime)
        repeated_log = (out / 'repeated-privacy/hyprland.log').read_text(errors='replace')
        repeated['privacy_registry'] = privacy_registry_summary(
            repeated_log, REPEAT_CYCLES, expect_convergence=not args.measure_privacy_growth)
        evidence.save(out / 'observations.json', {'repeated_privacy': repeated,
                      'plugin_sha256': evidence.construction.digest(plugin)})
        print('Private retained Close privacy witness written to', out)
        return
    lock = evidence.session_run(out / 'lock', plugin, node, 'native', lock_case, runtime_root=runtime)
    package = package_dir / 'effect.json'
    fuel = evidence.session_run(out / 'fuel', plugin, node, 'native',
                                lambda session: fuel_case(session, package), runtime_root=runtime)
    log = (out / 'fuel/private-hyprland.log').read_text(errors='replace')
    require('shader close instance fault:' in log and 'all fuel consumed by WebAssembly' in log,
            'missing guest fuel exhaustion diagnostic')
    require(log.count('shader close instance fault:') == 1,
            'expected exactly one faulted Close instance')
    open_marker = marker_package(out, 'open')
    close_marker = marker_package(out, 'close')
    mapped_out = out / 'mapped'
    mapped_out.mkdir()
    with display.private_session(mapped_out, plugin, node, runtime, session_type=BubbleDisplay) as session:
        mapped = mapped_protection(session, open_marker)
    cleanup = {action: evidence.session_run(out / action, plugin, node, 'native',
                lambda session: transition_cleanup(session, close_marker, action), runtime_root=runtime)
                for action in ('reload', 'output-recreation')}
    repeated = evidence.session_run(out / 'repeated-privacy', plugin, node, 'native',
                                    repeated_case, runtime_root=runtime)
    repeated_log = (out / 'repeated-privacy/hyprland.log').read_text(errors='replace')
    repeated['privacy_registry'] = privacy_registry_summary(
        repeated_log, REPEAT_CYCLES, expect_convergence=not args.measure_privacy_growth)
    evidence.save(out / 'observations.json', {'lock': lock, 'fuel': fuel, 'mapped': mapped, 'cleanup': cleanup,
                  'repeated_privacy': repeated,
                  'plugin_sha256': evidence.construction.digest(plugin),
                  'guest_sha256': evidence.construction.digest(package_dir / 'simulation.wasm')})
    print('Private retained Close privacy and fault witness written to', out)


if __name__ == '__main__':
    main()
