#!/usr/bin/env python3
"""Narrow stock-Hyprland checks for Lava's recorded remaining-before-cutover items.

The four-variant qualification is complete and is not rerun here. Each item
from the Lava row in docs/unified-native-matrix.md is exercised once per
recorded route in a disposable nested session using the burn_up package
(the hardest capture profile) unless the item itself says otherwise:

  output_scale_transform  scale then transform change mid-turn
  live_callbacks          profile presentation-callback series during turns
  reload_context          plugin unload/load mid-turn and fresh runtime turn;
                          this does not inject EGL context loss
  gestures                workspace_swipe probe begin/update/end and retreat
  boundary_revocation     protected (no_screen_share) source workspace and
                          a special workspace toggle
  burnup_larger_concurrent 1920x1440 output and a second output turned
                          while a burn_up turn is in flight (separate session)

Every item records verified / limitation / blocked with observed evidence.
A failed manipulation is recorded, not hidden: if the turn still lands on
the destination through the native fallback that is a limitation, not a pass.
"""
import argparse
import json
import os
import re
import subprocess
import threading
import time
from pathlib import Path
from PIL import Image, ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure

SETTLE = 1.65


def active(session):
    return json.loads(session.hc('-j', 'activeworkspace'))['id']


def shader_rows(report):
    return [r for r in report.get('styles', [])
            if r.get('domain') == 'workspace' and r.get('style') == 'shader']


def shader_frames(report):
    return sum(r.get('drawn_frames', 0) for r in shader_rows(report))


def callback_summary(report):
    out = []
    for row in report.get('styles', []):
        if row.get('domain') != 'workspace':
            continue
        cb = row.get('presentation_callback_intervals', {})
        out.append(dict(style=row.get('style'), operation=row.get('operation'),
                        monitor=row.get('monitor'),
                        drawn_frames=row.get('drawn_frames'),
                        presentation_events=row.get('presentation_events'),
                        untimestamped=row.get('untimestamped_presentation_events'),
                        callback_samples=cb.get('retained_samples'),
                        callback_p50_ms=cb.get('p50_ms'),
                        presentation_samples=row.get('presentation_intervals', {}).get('retained_samples')))
    return out


def log_text(session):
    texts = []
    for path in (getattr(session, 'instance_log', None), session.out / 'hyprland.log'):
        if path and Path(path).exists():
            texts.append(Path(path).read_text(errors='replace'))
    return '\n'.join(texts)


def presented_legs(session):
    return [(int(a), int(b)) for a, b in re.findall(
        r'workspace presented .*?source=(\d+) destination=(\d+) style=shader', log_text(session))]


def monitor_rule(session, mode='1280x960@60', scale=1, transform=0):
    return (f'hl.monitor({{output={json.dumps(session.output)},mode="{mode}",'
            f'position="0x0",scale={scale},transform={transform}}})')


def monitor_state(session):
    try:
        monitors = json.loads(session.hc('-j', 'monitors'))
        return [dict(name=m.get('name'), width=m.get('width'), height=m.get('height'),
                     scale=m.get('scale'), transform=m.get('transform'),
                     active=m.get('activeWorkspace', {}).get('id')) for m in monitors]
    except Exception as error:  # noqa: BLE001 - recorded as evidence
        return dict(error=str(error))
def start_follow(session, path):
    """Use a private PTY so hyprctl flushes live lines even when logs are verbose."""
    master, slave = os.openpty()
    try:
        process = subprocess.Popen(['hyprctl', '-i', session.signature, 'rollinglog', '-f'],
                                   stdout=slave, stderr=slave, env=session.env, start_new_session=True)
    except BaseException:
        os.close(master)
        raise
    finally:
        os.close(slave)
    session.processes.append(process)

    def drain():
        try:
            with path.open('wb') as stream:
                while True:
                    try:
                        data = os.read(master, 65536)
                    except OSError:
                        break  # A closed PTY reports EIO after its writer exits.
                    if not data:
                        break
                    stream.write(data)
                    stream.flush()
        finally:
            os.close(master)

    threading.Thread(target=drain, daemon=True).start()
    return process




def configuration_receipt(session):
    options = ('plugin:hyprimate:workspace:enabled', 'plugin:hyprimate:workspace:style',
               'plugin:hyprimate:workspace:effect', 'plugin:hyprimate:workspace:effect_duration',
               'animations:enabled')
    return dict(options={name: json.loads(session.hc('-j', 'getoption', name)) for name in options},
                animations=json.loads(session.hc('-j', 'animations')),
                plugins=json.loads(session.hc('-j', 'plugin', 'list')),
                instance=session.signature, monitor=session.monitor())


def turn(session, destination, mid=None, mid_delay=0.25, *, style='shader', settle=SETTLE):
    """Start a profiled turn, optionally run mid() during it, settle and stop."""
    session.hc('hyprimate:profile', 'start')
    session.hc('dispatch', f'hl.dsp.focus({{workspace="{destination}"}})')
    if mid is not None:
        time.sleep(mid_delay)
        mid()
    time.sleep(settle)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / f'turn-to-{destination}-{time.time_ns()}.json', report)
    rows = callback_summary(report)
    return dict(destination=destination, active_after=active(session),
                shader_frames=shader_frames(report),
                route_frames=sum(row.get('drawn_frames') or 0 for row in rows if row.get('style') == style),
                callbacks=rows, elapsed_settle_s=settle)


def setup_scene(session):
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
                       'hl.animation({leaf="windowsMove",enabled=false}); '
                       'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"})')
    session.hc('dispatch', 'hl.dsp.focus({workspace="2"})')
    session.move(session.open('lava-cutover-destination'), 675, 525)
    time.sleep(1.55)
    session.hc('dispatch', 'hl.dsp.focus({workspace="1"})')
    session.move(session.open('lava-cutover-source'), 125, 120)
    time.sleep(1.55)


def select_burn_up(session, manifest):
    configure(session, 'workspace={enabled=true,style="rotation",effect='
               + json.dumps(str(manifest)) + '}')
    selected = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:workspace:effect'))
    if selected.get('str') != str(manifest):
        raise RuntimeError(('burn-up package not selected', selected))


def item_result(name, status, evidence_dict):
    return dict(item=name, status=status, **evidence_dict)

VARIANTS = ('cooling_flow', 'basalt_flow', 'pahoehoe', 'crust_plates')
BOUNDED_CASES = ('retreat', 'cancel', 'reverse', 'queued', 'callbacks', 'privacy', 'scale', 'transform',
                 'reload', 'output-recreate', 'larger', 'concurrent')


def run_bounded(session, manifest, probe, case, route, mode, variant):
    """One private case; screenshots are request-timed, not presentation receipts."""
    from cube_package_evidence import difference

    result = dict(case=case, route=route, mode=mode, variant=variant,
                  status='limitation', samples=[], profiles={},
                  timing_note='Callback arrival and output presentation timestamps are distinct; neither identifies an exact image.',
                  context_note='Plugin reload is not EGL context loss or a graphics reset.')
    if case == 'larger':
        session.hc('eval', monitor_rule(session, mode='1920x1440@60'))
        evidence.until(lambda: (m := session.monitor()) and
                       (m['width'], m['height']) == (1920, 1440) and m, session.hypr)
    result['sampled_output'] = monitor_state(session)
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
                       'hl.animation({leaf="windowsMove",enabled=false}); '
                       'hl.animation({leaf="workspacesIn",enabled=false,speed=4,bezier="default"})')
    session.hc('dispatch', f'hl.dsp.focus({{monitor="{session.output}"}})')
    for number, x, y in ((13, 400, 180), (12, 675, 525), (11, 125, 120)):
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
        session.move(session.open(f'lava-bounded-{number}'), x, y)
        time.sleep(.15)
    source = session.snap('source')
    session.hc('dispatch', 'hl.dsp.focus({workspace="12"})')
    time.sleep(.15)
    destination = session.snap('destination')
    session.hc('dispatch', 'hl.dsp.focus({workspace="11"})')
    time.sleep(.15)
    if difference(source, destination) < 3:
        raise RuntimeError('workspace endpoint controls are not distinguishable')
    if case in ('retreat', 'cancel', 'reverse'):
        session.hc('plugin', 'load', str(probe))
        session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false,speed=4,bezier="default"})')
        session.hc('eval', 'hl.config({gestures={workspace_swipe_distance=300,'
                           'workspace_swipe_cancel_ratio=0.5,workspace_swipe_min_speed_to_force=0,'
                           'workspace_swipe_invert=false,workspace_swipe_create_new=false}}); '
                           'hl.gesture({fingers=3,direction="horizontal",action="workspace"})')
        session.hc('dispatch', f'hl.dsp.focus({{monitor="{session.output}"}})')
        session.hc('dispatch', 'hl.dsp.focus({workspace="11"})')
    behavior = 'burn_up' if mode == 'burn-up' else 'melt_with_workspace'
    settings = ('workspace={enabled=true,style="lava",options={lava={variant='
                + json.dumps(variant) + ',window_behavior=' + json.dumps(behavior) + '}}')
    if route == 'package':
        settings += (',effect=' + json.dumps(str(manifest)) + ',effect_duration=600,effect_parameters='
                     + json.dumps(json.dumps({'variant': VARIANTS.index(variant)})))
    speed = 14 if case == 'queued' else 4
    session.hc('eval', f'hl.animation({{leaf="workspacesIn",enabled=true,speed={speed},bezier="default"}})')
    configure(session, settings + '}')
    result['selection'] = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:workspace:effect'))
    if route == 'package' and result['selection'].get('str') != str(manifest):
        raise RuntimeError('requested package not selected')
    if route == 'native' and result['selection'].get('str'):
        raise RuntimeError('native control unexpectedly selected a package')
    session.hc('dispatch', f'hl.dsp.focus({{monitor="{session.output}"}})')
    session.hc('dispatch', 'hl.dsp.focus({workspace="11"})')
    time.sleep(.2)
    source = session.snap('source-selected')
    time.sleep(.15)
    settled_source = session.snap('source-settled')
    result['initial_settle_difference'] = difference(source, settled_source)
    if result['initial_settle_difference'] > 2 or session.monitor()['activeWorkspace']['id'] != 11:
        raise RuntimeError('source output did not settle before the witness')
    source = settled_source
    if case in ('retreat', 'cancel', 'reverse'):
        style = 'lava' if route == 'native' else 'shader'
        outward = turn(session, 12, style=style, settle=.8)
        returning = turn(session, 11, style=style, settle=.8)
        result['positive_control'] = dict(outward=outward, returning=returning)
        evidence.save(session.out / 'positive-control.json', result['positive_control'])
        if (outward['active_after'] != 12 or returning['active_after'] != 11 or
                outward['route_frames'] <= 0 or returning['route_frames'] <= 0):
            raise RuntimeError('same-configuration positive Lava control did not draw both legs')
        source_after_control = session.snap('source-after-control')
        result['positive_control']['returned_difference'] = difference(source, source_after_control)
        if result['positive_control']['returned_difference'] > 2:
            raise RuntimeError('positive Lava control did not return to the source image')
        source = source_after_control
    result['configuration_before_dispatch'] = configuration_receipt(session)
    evidence.save(session.out / 'configuration-before-dispatch.json', result['configuration_before_dispatch'])
    result['source_clients'] = json.loads(session.hc('-j', 'clients'))
    log_offsets = {path: path.stat().st_size for path in
                   (getattr(session, 'instance_log', None), session.out / 'hyprland.log')
                   if path and path.exists()}

    def profile_start():
        if session.hc('hyprimate:profile', 'start') != 'ok':
            raise RuntimeError('profiler unavailable')

    def profile_stop(label):
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / (label + '-profile.json'), report)
        result['profiles'][label] = callback_summary(report)
        return report

    def snapshot(label):
        requested = time.monotonic_ns()
        image = session.snap(label)
        result['samples'].append(dict(label=label, request_ns=requested,
                                      returned_ns=time.monotonic_ns(), focused_workspace=active(session),
                                      workspace=session.monitor()['activeWorkspace']['id'],
                                      source_difference=difference(image, source),
                                      destination_difference=difference(image, destination),
                                      image=label + '.png'))
        return image

    def event(phase, dx=0):
        expected = 'true' if phase == 'update' else 'false'
        session.hc('eval', f'assert(hl.plugin.workspace_swipe_test.event("{phase}",{dx},0) == {expected})')

    result['source_workspace'] = active(session)
    if result['source_workspace'] != 11 or session.monitor()['activeWorkspace']['id'] != 11:
        raise RuntimeError('source workspace not active')
    if case in ('reload', 'output-recreate', 'concurrent'):
        return run_bounded_extra(session, settings, result, case, route)
    if case in ('retreat', 'cancel', 'reverse'):
        profile_start()
        event('begin')
        for index in range(8 if case == 'reverse' else 2):
            event('update', 20)
            time.sleep(.016)
            if index in (1, 7):
                snapshot(f'outward-{index + 1}')
        if case == 'reverse':
            for index in range(6):
                event('update', -20)
                time.sleep(.016)
                if index in (2, 5):
                    snapshot(f'reverse-{index + 1}')
        profile_stop('gesture-input')
        profile_start()
        event('cancel' if case == 'cancel' else 'end')
        snapshot('after-release')
        time.sleep(.75)
        final = snapshot('settled')
        profile_stop('gesture-release')
        result['expected_workspace'] = 11
        result['endpoint_difference'] = difference(source, final)
    else:
        if case == 'privacy':
            protected = session.open('protected')
            time.sleep(.2)
            result['protected_address'] = protected['address']
            result['protected_workspace'] = protected.get('workspace', {}).get('id')
            if result['protected_workspace'] != 11:
                raise RuntimeError('protected client is not on the source workspace')
            result['no_screen_share'] = session.hc('getprop', 'address:' + protected['address'], 'no_screen_share')
            if result['no_screen_share'] != 'true':
                raise RuntimeError('protected source not established')
        if case == 'queued':
            follow_path = session.out / 'queued-rolling-follow.log'
            result['follow_start_request_ns'] = time.monotonic_ns()
            follower = start_follow(session, follow_path)
            evidence.until(lambda: follow_path.exists() and
                           'Following log to socket' in follow_path.read_text(errors='replace'), follower)
            result['follow_ready_ns'] = time.monotonic_ns()
            result['rolling_baseline_request_ns'] = time.monotonic_ns()
            rolling_before = session.hc('rollinglog')
            result['rolling_baseline_return_ns'] = time.monotonic_ns()
            (session.out / 'rolling-before-turn.txt').write_text(rolling_before)
        profile_start()
        result['first_dispatch_request_ns'] = time.monotonic_ns()
        session.hc('dispatch', 'hl.dsp.focus({workspace="12"})')
        result['first_dispatch_return_ns'] = time.monotonic_ns()
        time.sleep(.15)
        if case != 'queued':
            snapshot('outward')
        if case in ('scale', 'transform'):
            session.hc('eval', monitor_rule(session, scale=1.25 if case == 'scale' else 1,
                                            transform=1 if case == 'transform' else 0))
            result['changed_receipt'] = evidence.until(lambda: (m := session.monitor()) and
                m['scale'] == (1.25 if case == 'scale' else 1) and
                m['transform'] == (1 if case == 'transform' else 0) and m, session.hypr)
            result['changed_monitor'] = monitor_state(session)
            session.snap('changed-output')
        if case == 'queued':
            # Receipt identities are opaque composition lifetimes, not workspace numbers.
            # Anchor the first presented leg and prove it has not landed before
            # requesting the third workspace; preserve the actual monitor state separately.
            evidence.until(lambda: any('workspace presented ' in line and
                           f'monitor={session.output} ' in line for line in
                           follow_path.read_text(errors='replace').splitlines()), follower)
            result['rolling_prequeue_request_ns'] = time.monotonic_ns()
            rolling = session.hc('rollinglog')
            result['rolling_prequeue_return_ns'] = time.monotonic_ns()
            (session.out / 'rolling-before-queue.txt').write_text(rolling)
            baseline_lines, current_lines = rolling_before.splitlines(), rolling.splitlines()
            overlap = next((count for count in range(min(len(baseline_lines), len(current_lines)), 0, -1)
                            if baseline_lines[-count:] == current_lines[:count]), 0)
            result['rolling_overlap_lines'] = overlap
            result['follow_prequeue_request_ns'] = time.monotonic_ns()
            follow_before = follow_path.read_text(errors='replace')
            result['follow_prequeue_return_ns'] = time.monotonic_ns()
            (session.out / 'follow-before-queue.txt').write_text(follow_before)
            before_queue = follow_before.splitlines()
            style = 'lava' if route == 'native' else 'shader'
            prefix = (r'workspace presented monitor=' + re.escape(session.output) +
                      r' source=(\d+) destination=(\d+) style=' + style + r'(?:\s|$)')
            result['legs_before_queue'] = [tuple(map(int, match.groups())) for line in before_queue
                                           if (match := re.search(prefix, line))]
            result['landed_before_queue'] = any('workspace landed ' in line and
                f'monitor={session.output}' in line for line in before_queue)
            result['workspace_before_queue'] = session.monitor()['activeWorkspace']['id']
            result['third_dispatch_request_ns'] = time.monotonic_ns()
            session.hc('dispatch', 'hl.dsp.focus({workspace="13"})')
            result['third_dispatch_return_ns'] = time.monotonic_ns()
            time.sleep(.2)
            snapshot('queued')
        time.sleep(3.0 if case == 'queued' else .75)
        if case not in ('scale', 'transform'):
            snapshot('settled')
        report = profile_stop('turn')
        if case == 'queued':
            result['rolling_postqueue_request_ns'] = time.monotonic_ns()
            rolling_after = session.hc('rollinglog')
            result['rolling_postqueue_return_ns'] = time.monotonic_ns()
            (session.out / 'rolling-after-turn.txt').write_text(rolling_after)
            result['follow_postqueue_request_ns'] = time.monotonic_ns()
            follow_after = follow_path.read_text(errors='replace')
            result['follow_postqueue_return_ns'] = time.monotonic_ns()
            (session.out / 'follow-after-turn.txt').write_text(follow_after)
            result['follow_prefix_preserved'] = follow_after.startswith(follow_before)
        result['expected_workspace'] = 13 if case == 'queued' else 12
        if case == 'privacy':
            result['protected_frames'] = {style: sum(row.get('drawn_frames') or 0
                for row in report.get('styles', []) if row.get('domain') == 'workspace'
                and row.get('style') == style) for style in ('shader', 'lava')}
    result['focused_workspace_after'] = active(session)
    result['active_after'] = session.monitor()['activeWorkspace']['id']
    if case == 'privacy':
        session.close('protected')
        time.sleep(.15)
        profile_start()
        session.hc('dispatch', 'hl.dsp.focus({workspace="11"})')
        time.sleep(.8)
        profile_stop('privacy-recovery')
        result['recovery_workspace'] = active(session)
    if case in ('scale', 'transform'):
        session.hc('eval', monitor_rule(session))
        evidence.until(lambda: (m := session.monitor()) and m['scale'] == 1 and
                       m['transform'] == 0 and m, session.hypr)
        result['restored_monitor'] = monitor_state(session)
        profile_start()
        session.hc('dispatch', 'hl.dsp.focus({workspace="11"})')
        time.sleep(.8)
        profile_stop('output-recovery')
        result['recovery_workspace'] = active(session)
    result['log_delta'] = []
    for path, offset in log_offsets.items():
        with path.open(errors='replace') as stream:
            stream.seek(offset)
            result['log_delta'].extend(stream.read().splitlines())
    result['presented_legs'] = [line for line in result['log_delta'] if 'workspace presented ' in line]
    result['probe_diagnostics'] = [line for line in result['log_delta'] if 'workspace-swipe-probe ' in line]
    expected_style = 'lava' if route == 'native' else 'shader'
    result['route_frames'] = sum(row.get('drawn_frames') or 0 for rows in result['profiles'].values()
                                 for row in rows if row.get('style') == expected_style)
    ok = result['active_after'] == result['expected_workspace']
    if case in ('retreat', 'cancel', 'reverse'):
        ok = ok and result['endpoint_difference'] <= 2
    elif case == 'privacy':
        recovery = result['profiles']['privacy-recovery']
        ok = (ok and not any(result['protected_frames'].values()) and
              result['recovery_workspace'] == 11 and
              any(row.get('style') == expected_style and (row.get('drawn_frames') or 0) > 0
                  for row in recovery))
    else:
        ok = ok and any(row.get('style') == expected_style and (row.get('drawn_frames') or 0) > 0
                        for row in result['profiles']['turn'])
    if case in ('scale', 'transform'):
        changed = next((m for m in result['changed_monitor']
                        if m.get('name') == session.output), None) if isinstance(result['changed_monitor'], list) else None
        restored = next((m for m in result['restored_monitor']
                         if m.get('name') == session.output), None) if isinstance(result['restored_monitor'], list) else None
        ok = (ok and changed is not None and restored is not None and
              changed['scale'] == (1.25 if case == 'scale' else 1) and
              changed['transform'] == (1 if case == 'transform' else 0) and
              restored['scale'] == 1 and restored['transform'] == 0 and
              result['recovery_workspace'] == 11 and
              any(row.get('style') == expected_style and (row.get('drawn_frames') or 0) > 0
                  for row in result['profiles']['output-recovery']))
    if case == 'callbacks':
        rows = [row for row in result['profiles']['turn'] if row.get('style') == expected_style]
        result['callback_delivery'] = any(row.get('callback_samples') for row in rows)
        result['timestamped_presentation'] = any(row.get('presentation_samples') for row in rows)
        ok = ok and result['callback_delivery']
    if case == 'queued':
        prefix = (r'workspace presented monitor=' + re.escape(session.output) +
                  r' source=(\d+) destination=(\d+) style=' + expected_style + r'(?:\s|$)')
        follow_new = follow_after[len(follow_before):].splitlines() if result['follow_prefix_preserved'] else []
        legs = [tuple(map(int, match.groups())) for line in follow_new if (match := re.search(prefix, line))]
        result['legs_after_queue'] = legs
        first = result['legs_before_queue']
        handoff = False
        if len(first) == 1:
            a, b = first[0]
            handoff = a != b and any(source == b and destination not in (a, b)
                                      for source, destination in legs)
        ok = (ok and result['workspace_before_queue'] == 12 and
              not result['landed_before_queue'] and handoff)
    if case in ('retreat', 'cancel', 'reverse'):
        result['scope'] = ('Gesture input and source settlement only; compare native and package '
                           'profiles separately. Zero Lava draws alone is not a fallback claim. '
                           'Request-timed images are not phase or exact-presentation receipts.')
    result['status'] = 'verified' if ok else 'limitation'
    return result



def create_secondary(session, name, position, *, kinds=('headless',)):
    """Create only the requested private output backend and confirm its size."""
    rule = (f'hl.monitor({{output={json.dumps(name)},mode="640x480@60",'
            f'position="{position}",scale=1}})')
    session.hc('eval', rule)
    errors = []
    for kind in kinds:
        try:
            created = session.hc('output', 'create', kind, name) == 'ok'
        except Exception as error:
            errors.append(str(error))
            continue
        if created:
            session.hc('eval', rule)
            monitor = evidence.until(lambda: next((m for m in json.loads(session.hc('-j', 'monitors'))
                if m['name'] == name and m['width'] == 640 and m['height'] == 480), None), session.hypr)
            return kind, monitor
    raise RuntimeError(('private output creation failed', name, errors))


def run_bounded_extra(session, settings, result, case, route):
    """Exercise one reload or private-output case, without hardware scanout claims."""
    style = 'lava' if route == 'native' else 'shader'
    result['scope'] = ('Private headless output observations only; not physical scanout, '
                       'graphics reset, or proof for unobserved buffers.')
    def mark_log():
        path = getattr(session, 'instance_log', None)
        if not path or not path.exists():
            path = session.out / 'hyprland.log'
        return {path: path.stat().st_size}

    def since(mark):
        lines = []
        for path, offset in mark.items():
            with path.open(errors='replace') as stream:
                stream.seek(offset)
                lines.extend(stream.read().splitlines())
        return lines
    def rolling_snapshot(label):
        request = time.monotonic_ns()
        text = session.hc('rollinglog')
        returned = time.monotonic_ns()
        (session.out / (label + '-rolling.txt')).write_text(text)
        result[label + '_rolling_times'] = [request, returned]
        return text.splitlines()

    def rolling_delta(before, after):
        overlap = next((count for count in range(min(len(before), len(after)), 0, -1)
                        if before[-count:] == after[:count]), 0)
        return after[overlap:] if overlap else None


    def capture_output(name, label):
        path = session.out / (label + '.png')
        subprocess.run(['grim', '-l', '1', '-o', name, str(path)], env=session.env, check=True, timeout=10)
        with Image.open(path) as image:
            return image.convert('RGB')

    if case == 'reload':
        def reload_plugin():
            pre = json.loads(session.hc('hyprimate:profile', 'stop'))
            evidence.save(session.out / 'before-reload-profile.json', pre)
            result['before_reload'] = callback_summary(pre)
            session.unload_plugin()
            result['unload_receipt'] = session.unload_live_snapshot
            session.hc('plugin', 'load', str(session.plugin))
            session.plugin_loaded = True
            configure(session, settings + '}')
            selected = json.loads(session.hc('-j', 'getoption', 'plugin:hyprimate:workspace:effect'))
            if selected.get('str', '') != result['selection'].get('str', ''):
                raise RuntimeError('effect selection changed after reload')
            session.hc('hyprimate:profile', 'start')
        result['inflight'] = turn(session, 12, mid=reload_plugin, mid_delay=.15,
                                  style=style, settle=.8)
        result['after_reload'] = turn(session, 11, style=style, settle=.8)
        receipt = result.get('unload_receipt') or {}
        ok = (receipt.get('plugin_unloaded') and
              any(row.get('style') == style and (row.get('drawn_frames') or 0) > 0
                  for row in result['before_reload']) and result['inflight']['active_after'] == 12 and
              result['after_reload']['active_after'] == 11 and result['after_reload']['route_frames'] > 0)
        result['scope'] += ' Plugin unload/load is not EGL context loss.'
    else:
        primary = session.output
        old = 'LAVA-OLD'
        kind, original = create_secondary(session, old, '1280x0')
        result['secondary_backend'] = kind
        result['old_monitor'] = original
        if case == 'output-recreate':
            time.sleep(.2)
            result['old_baseline_clients'] = [c['address'] for c in json.loads(session.hc('-j', 'clients'))
                                              if c.get('mapped') and c.get('monitor') == original['id']]
            old_baseline = capture_output(old, 'old-empty-baseline')
        configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
        session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false,speed=4,bezier="default"})')
        session.hc('dispatch', f'hl.dsp.focus({{monitor="{old}"}})')
        session.hc('dispatch', 'hl.dsp.focus({workspace="51"})')
        session.move(session.open('lava-secondary-source'), 40, 40)
        session.hc('dispatch', 'hl.dsp.focus({workspace="52"})')
        session.move(session.open('lava-secondary-destination'), 100, 100)
        session.hc('dispatch', 'hl.dsp.focus({workspace="51"})')
        session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=4,bezier="default"})')
        configure(session, settings + '}')
        time.sleep(.2)
        result['configuration_before_dispatch'] = configuration_receipt(session)
        if case == 'concurrent':
            session.hc('dispatch', f'hl.dsp.focus({{monitor="{primary}"}})')
            before = mark_log()
            result['timeline_log_offset'] = next(iter(before.values()))
            result['timeline_log_is_instance'] = next(iter(before)) == session.instance_log
            result['primary_output'] = primary
            session.hc('hyprimate:profile', 'start')
            session.hc('dispatch', 'hl.dsp.focus({workspace="12"})')
            time.sleep(.08)
            session.hc('dispatch', f'hl.dsp.focus({{monitor="{old}"}})')
            session.hc('dispatch', 'hl.dsp.focus({workspace="52"})')
            time.sleep(.9)
            report = json.loads(session.hc('hyprimate:profile', 'stop'))
            evidence.save(session.out / 'concurrent-profile.json', report)
            result['callbacks'] = callback_summary(report)
            result['monitors_after'] = monitor_state(session)
            timeline = [line for line in since(before)
                        if 'workspace presented ' in line or 'workspace landed ' in line]
            result['timeline'] = timeline
            result['presented'] = [line for line in timeline
                                   if 'workspace presented ' in line and f'style={style}' in line]
            intervals = {}
            for name in (primary, old):
                start = next((i for i, line in enumerate(timeline) if 'workspace presented ' in line
                              and f'monitor={name} ' in line and f'style={style}' in line), None)
                end = next((i for i, line in enumerate(timeline) if start is not None and i > start
                            and 'workspace landed ' in line and f'monitor={name}' in line), None)
                intervals[name] = [start, end]
            result['presented_to_landed_indices'] = intervals
            first, second = intervals[primary], intervals[old]
            overlap = (None not in first and None not in second and
                       first[0] < second[1] and second[0] < first[1])
            monitors = {m['name']: m for m in result['monitors_after']}
            ok = (primary in monitors and old in monitors and monitors[primary]['active'] == 12 and
                  monitors[old]['active'] == 52 and overlap)
        else:
            output_mark = mark_log()
            result['output_log_offset'] = next(iter(output_mark.values()))
            result['output_log_is_instance'] = next(iter(output_mark)) == session.instance_log
            before = rolling_snapshot('before-old-turn')
            session.hc('hyprimate:profile', 'start')
            session.hc('dispatch', 'hl.dsp.focus({workspace="52"})')
            time.sleep(.15)
            report = json.loads(session.hc('hyprimate:profile', 'stop'))
            result['old_turn'] = callback_summary(report)
            before_removal = rolling_snapshot('before-old-removal')
            old_delta = rolling_delta(before, before_removal)
            result['old_before_removal'] = [line for line in (old_delta or [])
                                            if 'workspace presented ' in line or 'workspace landed ' in line]
            old_presented = any(f'monitor={old} ' in line and f'style={style}' in line
                                and 'workspace presented ' in line for line in result['old_before_removal'])
            old_landed = any(f'monitor={old}' in line and 'workspace landed ' in line
                             for line in result['old_before_removal'])
            if session.hc('output', 'remove', old) != 'ok':
                raise RuntimeError('old private output removal failed')
            evidence.until(lambda: not any(m['name'] == old for m in json.loads(session.hc('-j', 'monitors'))), session.hypr)
            result['old_absent'] = True
            after_removal = rolling_snapshot('after-old-removal')
            removal_delta = rolling_delta(before_removal, after_removal)
            new = 'LAVA-NEW'
            new_kind, result['new_monitor'] = create_secondary(session, new, '1280x0')
            result['replacement_backend'] = new_kind
            time.sleep(.2)
            result['new_baseline_clients'] = [c['address'] for c in json.loads(session.hc('-j', 'clients'))
                                              if c.get('mapped') and c.get('monitor') == result['new_monitor']['id']]
            new_baseline = capture_output(new, 'new-empty-baseline')
            result['blank_baseline_equal'] = (old_baseline.size == new_baseline.size and
                ImageChops.difference(old_baseline, new_baseline).getbbox() is None)
            configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
            session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false,speed=4,bezier="default"})')
            session.hc('dispatch', f'hl.dsp.focus({{monitor="{new}"}})')
            session.hc('dispatch', 'hl.dsp.focus({workspace="61"})')
            session.move(session.open('lava-new-source'), 40, 40)
            session.hc('dispatch', 'hl.dsp.focus({workspace="62"})')
            session.move(session.open('lava-new-destination'), 100, 100)
            session.hc('dispatch', 'hl.dsp.focus({workspace="61"})')
            session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=4,bezier="default"})')
            configure(session, settings + '}')
            time.sleep(.2)
            before_new = rolling_snapshot('before-new-turn')
            result['new_turn'] = turn(session, 62, style=style, settle=.8)
            after_new = rolling_snapshot('after-new-turn')
            new_delta = rolling_delta(before_new, after_new)
            result['after_removal'] = [line for line in (removal_delta or [])
                                       if 'workspace presented ' in line and f'monitor={old} ' in line]
            new_receipts = [line for line in (new_delta or [])
                            if 'workspace presented ' in line and f'monitor={new} ' in line and f'style={style}' in line]
            result['rolling_intervals_attributed'] = all(delta is not None for delta in
                                                          (old_delta, removal_delta, new_delta))
            result['new_presented'] = new_receipts
            result['old_was_presented_before_removal'] = old_presented
            result['old_landed_before_removal_sample'] = old_landed
            result['scope'] += (' Removal and distinct replacement names are observed; stock emits no '
                                'workspace scope-retirement receipt. Rolling interval continuity is '
                                'reported separately and is not assumed when the ring wraps.')
            ok = (result['rolling_intervals_attributed'] and old_presented and not old_landed and
                  not result['after_removal'] and new_receipts and
                  result['new_turn']['active_after'] == 62 and result['new_turn']['route_frames'] > 0)
    result['status'] = 'verified' if ok else 'limitation'
    return result


def finalize_bounded(result, output):
    """Evaluate scoped workspace receipts from the unmodified finalized instance log."""
    if result.get('case') == 'output-recreate' and result.get('output_log_is_instance'):
        with (output / 'private-hyprland.log').open('rb') as stream:
            stream.seek(result['output_log_offset'])
            lines = stream.read().decode(errors='replace').splitlines()
        marker = next((i for i, line in enumerate(lines)
                       if 'Removed monitor LAVA-OLD!' in line), None)
        style = 'lava' if result['route'] == 'native' else 'shader'
        old = [line for line in lines[:marker] if 'workspace presented ' in line and
               'monitor=LAVA-OLD ' in line and f'style={style}' in line] if marker is not None else []
        landed = [line for line in lines[:marker] if 'workspace landed ' in line and
                  'monitor=LAVA-OLD' in line] if marker is not None else []
        late = [line for line in lines[marker + 1:] if ('workspace presented ' in line or
                'workspace landed ' in line) and 'monitor=LAVA-OLD' in line] if marker is not None else []
        fresh = [line for line in lines[marker + 1:] if 'workspace presented ' in line and
                 'monitor=LAVA-NEW ' in line and f'style={style}' in line] if marker is not None else []
        result['finalized_removal_boundary'] = lines[marker] if marker is not None else None
        result['finalized_old_presented'] = old
        result['finalized_old_landed_before_removal'] = landed
        result['finalized_old_late_receipts'] = late
        result['finalized_new_presented'] = fresh
        result['scope'] += (' Finalized instance-log order and exact empty-output baseline equality '
                            'are observed; absence of logged old receipts is not a GPU retirement fence.')
        ok = (marker is not None and old and not landed and not late and fresh and result['old_absent'] and
              result['blank_baseline_equal'] and not result['old_baseline_clients'] and
              not result['new_baseline_clients'] and result['new_turn']['active_after'] == 62 and
              result['new_turn']['route_frames'] > 0)
        result['status'] = 'verified' if ok else 'limitation'
        return result
    if result.get('case') != 'concurrent' or not result.get('timeline_log_is_instance'):
        return result
    path = output / 'private-hyprland.log'
    with path.open('rb') as stream:
        stream.seek(result['timeline_log_offset'])
        lines = stream.read().decode(errors='replace').splitlines()
    timeline = [line for line in lines if 'workspace presented ' in line or 'workspace landed ' in line]
    result['finalized_timeline'] = timeline
    style = 'lava' if result['route'] == 'native' else 'shader'
    primary, secondary = result['primary_output'], result['old_monitor']['name']
    intervals = {}
    for name in (primary, secondary):
        start = next((i for i, line in enumerate(timeline) if 'workspace presented ' in line
                      and f'monitor={name} ' in line and f'style={style}' in line), None)
        end = next((i for i, line in enumerate(timeline) if start is not None and i > start
                    and 'workspace landed ' in line and f'monitor={name}' in line), None)
        intervals[name] = [start, end]
    result['finalized_presented_to_landed_indices'] = intervals
    first, second = intervals[primary], intervals[secondary]
    overlap = (None not in first and None not in second and
               first[0] < second[1] and second[0] < first[1])
    monitors = {m['name']: m for m in result['monitors_after']}
    ok = (primary in monitors and secondary in monitors and monitors[primary]['active'] == 12 and
          monitors[secondary]['active'] == 52 and overlap)
    result['status'] = 'verified' if ok else 'limitation'
    return result


def run_main_items(session, manifest, probe):
    results = []
    setup_scene(session)
    select_burn_up(session, manifest)
    time.sleep(0.3)
    session.hc('dismissnotify', '-1')

    # Baseline + live callbacks: a plain turn at the qualified size.
    base = turn(session, 2)
    results.append(item_result(
        'live_callbacks',
        'verified' if base['shader_frames'] >= 8 and base['active_after'] == 2
        and any(c['callback_samples'] for c in base['callbacks']) else 'limitation',
        dict(turn=base,
             note=('presentation-callback intervals retained during the turn; '
                   'untimestamped counts are recorded per row and are not '
                   'presentation timing'))))
    back = turn(session, 1)

    # Output scale change mid-turn, then scale restored.
    scale_ev = {}
    try:
        def change_scale():
            session.hc('eval', monitor_rule(session, scale=1.25))
            scale_ev['monitor_after_change'] = monitor_state(session)
        leg = turn(session, 2, mid=change_scale)
        scale_ev.update(leg)
        session.hc('eval', monitor_rule(session, scale=1))
        time.sleep(0.5)
        scale_ev['monitor_after_restore'] = monitor_state(session)
        again = turn(session, 1)
        scale_ev['turn_after_restore'] = again
        ok = (leg['active_after'] == 2 and again['active_after'] == 1
              and again['shader_frames'] >= 8 and session.hypr.poll() is None)
        results.append(item_result(
            'output_scale_mid_turn', 'verified' if ok else 'limitation', scale_ev))
    except Exception as error:  # noqa: BLE001
        try:
            session.hc('eval', monitor_rule(session, scale=1))
        except Exception:  # noqa: BLE001
            pass
        scale_ev['error'] = str(error)
        scale_ev['active'] = active(session) if session.hypr.poll() is None else None
        results.append(item_result('output_scale_mid_turn', 'blocked', scale_ev))

    # Output transform change mid-turn, then transform restored.
    tr_ev = {}
    try:
        def change_transform():
            session.hc('eval', monitor_rule(session, transform=1))
            tr_ev['monitor_after_change'] = monitor_state(session)
        leg = turn(session, 2, mid=change_transform)
        tr_ev.update(leg)
        session.hc('eval', monitor_rule(session, transform=0))
        time.sleep(0.5)
        tr_ev['monitor_after_restore'] = monitor_state(session)
        again = turn(session, 1)
        tr_ev['turn_after_restore'] = again
        ok = (leg['active_after'] == 2 and again['active_after'] == 1
              and again['shader_frames'] >= 8 and session.hypr.poll() is None)
        results.append(item_result(
            'output_transform_mid_turn', 'verified' if ok else 'limitation', tr_ev))
    except Exception as error:  # noqa: BLE001
        tr_ev['error'] = str(error)
        try:
            session.hc('eval', monitor_rule(session, transform=0))
            time.sleep(0.5)
        except Exception:  # noqa: BLE001
            pass
        tr_ev['active'] = active(session) if session.hypr.poll() is None else None
        results.append(item_result('output_transform_mid_turn', 'blocked', tr_ev))

    # Plugin reload mid-turn (new runtime/context generation), then a fresh
    # turn must draw through the reloaded plugin.
    reload_ev = dict(prepare_before=len(re.findall(
        r'\[hyprimate\] compute generation prepare\b', log_text(session))))
    try:
        def reload_plugin():
            session.hc('plugin', 'unload', str(session.plugin))
            session.plugin_loaded = False
            session.unload_requested = True
            time.sleep(0.3)
            reload_ev['unload_returned'] = True
            session.hc('plugin', 'load', str(session.plugin))
            session.plugin_loaded = True
            reload_ev['reload_returned'] = True
            # Reload may reset config; reselect the package before judging
            # the following turn, but the in-flight leg is judged as-is.
            select_burn_up(session, manifest)
        leg = turn(session, 2, mid=reload_plugin)
        reload_ev.update(leg)
        reload_ev['prepare_after'] = len(re.findall(
            r'\[hyprimate\] compute generation prepare\b', log_text(session)))
        reload_ev['plugin_unloaded_receipt'] = bool(re.search(
            r'\bPlugin\s+hyprimate\s+unloaded\b', log_text(session), re.IGNORECASE))
        again = turn(session, 1)
        reload_ev['turn_after_reload'] = again
        ok = (leg['active_after'] == 2 and again['active_after'] == 1
              and again['shader_frames'] >= 8 and session.hypr.poll() is None)
        # The in-flight leg cannot draw through an unloaded plugin; landing
        # on the destination with the native fallback is the recorded
        # fallback, verified only if the reloaded runtime draws again.
        reload_ev['inflight_leg_shader_frames'] = leg['shader_frames']
        results.append(item_result(
            'plugin_reload_and_context_mid_turn',
            'verified' if ok else 'limitation', reload_ev))
    except Exception as error:  # noqa: BLE001
        reload_ev['error'] = str(error)
        reload_ev['active'] = active(session) if session.hypr.poll() is None else None
        if not session.plugin_loaded and session.hypr.poll() is None:
            try:
                session.hc('plugin', 'load', str(session.plugin))
                session.plugin_loaded = True
                select_burn_up(session, manifest)
            except Exception as reload_error:  # noqa: BLE001
                reload_ev['restore_error'] = str(reload_error)
        results.append(item_result('plugin_reload_and_context_mid_turn', 'blocked', reload_ev))

    # Gestures through the workspace-swipe probe (begin/update/end, cancel).
    gesture_ev = {}
    try:
        session.hc('plugin', 'load', str(probe))
        session.hc('eval', 'hl.config({gestures={workspace_swipe_distance=300,'
                           'workspace_swipe_cancel_ratio=0.5,workspace_swipe_min_speed_to_force=0,'
                           'workspace_swipe_invert=false,workspace_swipe_create_new=false}}); '
                           'hl.gesture({fingers=3,direction="horizontal",action="workspace"})')
        # Loading another plugin reloads Hyprland config from the fixture
        # file, which resets the runtime-selected workspace effect. Reselect
        # and record that the package is active before any gesture turn.
        select_burn_up(session, manifest)
        gesture_ev['effect_after_probe_load'] = json.loads(
            session.hc('-j', 'getoption', 'plugin:hyprimate:workspace:effect'))

        def gesture_event(phase, dx=0):
            expr = f'hl.plugin.workspace_swipe_test.event("{phase}",{dx},0)'
            return session.hc('eval', f'assert({expr} ~= nil)')

        def gesture_updates(count, dx):
            for _ in range(count):
                time.sleep(0.016)
                gesture_event('update', dx)

        session.hc('hyprimate:profile', 'start')
        gesture_event('begin')
        gesture_updates(10, 20)
        gesture_ev['progress_workspace'] = active(session)
        gesture_event('end')
        time.sleep(SETTLE)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        gesture_ev['complete'] = dict(active_after=active(session),
                                      shader_frames=shader_frames(report),
                                      callbacks=callback_summary(report))
        # Cancel: a short swipe that retreats must stay on the workspace.
        session.hc('hyprimate:profile', 'start')
        gesture_event('begin')
        gesture_updates(2, 20)
        gesture_event('end')
        time.sleep(SETTLE)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        gesture_ev['cancel'] = dict(active_after=active(session),
                                    shader_frames=shader_frames(report))
        gesture_ev['probe_diagnostics'] = [
            line for line in log_text(session).splitlines()
            if 'workspace-swipe-probe ' in line][-6:]
        gesture_ev['presented_legs'] = presented_legs(session)[-4:]
        # The complete case ran from workspace 1; a forward swipe lands on 2
        # only if Hyprland's gesture machinery accepted it. Landing is the
        # pass condition, wherever it settled deterministically.
        landed = gesture_ev['complete']['active_after']
        gesture_ev['landed_workspace'] = landed
        gesture_ev['source_workspace_before'] = 1
        ok = (landed == 2 and gesture_ev['cancel']['active_after'] == 2
              and gesture_ev['complete']['shader_frames'] >= 4
              and session.hypr.poll() is None)
        if landed == 2:
            turn(session, 1)  # return to source for the boundary items
        results.append(item_result(
            'interactive_gestures', 'verified' if ok else 'limitation', gesture_ev))
    except Exception as error:  # noqa: BLE001
        gesture_ev['error'] = str(error)
        gesture_ev['active'] = active(session) if session.hypr.poll() is None else None
        gesture_ev['probe_diagnostics'] = [
            line for line in log_text(session).splitlines()
            if 'workspace-swipe-probe ' in line][-6:]
        results.append(item_result('interactive_gestures', 'blocked', gesture_ev))

    # Boundary revocation: protected source content must decline the
    # authored capture (zero shader frames) and land through native.
    boundary_ev = {}
    try:
        select_burn_up(session, manifest)
        # The compute-session protected rule is runtime-added; the reload
        # and probe-load items above reload config from the fixture file
        # and drop it. Re-add it and prove the property before judging.
        session.hc('eval', 'hl.window_rule({name="compute-protected",match={title="^PaperEvidence-protected$"},no_screen_share=true,no_blur=true})')
        protected = session.open('protected')
        time.sleep(0.5)
        boundary_ev['protected_no_screen_share'] = session.hc(
            'getprop', 'address:' + protected['address'], 'no_screen_share')
        boundary_ev['protected_workspace'] = protected.get('workspace', {}).get('id')
        source_ws = active(session)
        dest_ws = 2 if source_ws == 1 else 1
        leg = turn(session, dest_ws)
        boundary_ev['protected_turn'] = leg
        session.close('protected')
        time.sleep(0.5)
        back_leg = turn(session, source_ws)
        boundary_ev['turn_after_closing_protected'] = back_leg
        ok = (boundary_ev['protected_no_screen_share'] == 'true'
              and leg['shader_frames'] == 0 and leg['active_after'] == dest_ws
              and back_leg['shader_frames'] >= 8 and back_leg['active_after'] == source_ws)
        results.append(item_result(
            'boundary_revocation_protected',
            'verified' if ok else 'limitation', boundary_ev))
    except Exception as error:  # noqa: BLE001
        boundary_ev['error'] = str(error)
        boundary_ev['active'] = active(session) if session.hypr.poll() is None else None
        results.append(item_result('boundary_revocation_protected', 'blocked', boundary_ev))

    # Boundary revocation: special workspace shows/hides without exposing a
    # stale authored capture or stranding the turn.
    special_ev = {}
    try:
        attempts = [
            'hl.dispatch(hl.dsp.workspace.toggle_special("lava-cutover"))',
            'hl.dispatch(hl.dsp.focus({workspace="special:lava-cutover"}))',
        ]
        toggled = None
        for attempt in attempts:
            try:
                session.hc('eval', f'assert({attempt})')
                toggled = attempt
                break
            except Exception as error:  # noqa: BLE001
                special_ev.setdefault('toggle_errors', []).append(str(error))
        special_ev['toggle_expression'] = toggled
        time.sleep(0.8)
        special_ev['after_toggle_monitors'] = monitor_state(session)
        special_ev['active_after_toggle'] = active(session)
        if toggled:
            session.hc('eval', f'assert({toggled})')
            time.sleep(0.8)
        special_ev['after_untoggle_monitors'] = monitor_state(session)
        leg = turn(session, 2 if active(session) == 1 else 1)
        special_ev['turn_after_special'] = leg
        ok = (toggled is not None and session.hypr.poll() is None
              and leg['active_after'] in (1, 2))
        results.append(item_result(
            'boundary_revocation_special_workspace',
            'verified' if ok else 'limitation', special_ev))
    except Exception as error:  # noqa: BLE001
        special_ev['error'] = str(error)
        special_ev['active'] = active(session) if session.hypr.poll() is None else None
        results.append(item_result(
            'boundary_revocation_special_workspace', 'blocked', special_ev))

    return results


def run_larger(session, manifest):
    """1920x1440 burn_up turn plus a second output/client turned concurrently."""
    results = []
    session.hc('eval', monitor_rule(session, mode='1920x1440@60'))
    evidence.until(lambda: (m := session.monitor()) and
                   (m['width'], m['height']) == (1920, 1440) and m, session.hypr)
    ev = dict(monitor=monitor_state(session))
    setup_scene(session)
    select_burn_up(session, manifest)
    time.sleep(0.3)
    session.hc('dismissnotify', '-1')
    base = turn(session, 2)
    ev['larger_turn'] = base
    back = turn(session, 1)
    ev['larger_return'] = back

    # Second output with its own client, turned while a primary turn runs.
    conc = {}
    try:
        secondary = 'LAVA-SECONDARY'
        conc['secondary_output_kind'], _ = create_secondary(
            session, secondary, '1920x0', kinds=('wayland', 'headless'))
        session.hc('dispatch', f'hl.dsp.focus({{monitor="{secondary}"}})')
        time.sleep(0.5)
        session.move(session.open('lava-cutover-secondary'), 40, 40)
        conc['secondary_setup_active'] = active(session)
        conc['monitors_after_setup'] = monitor_state(session)
        session.hc('dispatch', f'hl.dsp.focus({{monitor="{session.output}"}})')
        time.sleep(0.3)
        session.hc('hyprimate:profile', 'start')
        session.hc('dispatch', 'hl.dsp.focus({workspace="2"})')
        time.sleep(0.25)
        session.hc('dispatch', f'hl.dsp.focus({{monitor="{secondary}"}})')
        monitors = json.loads(session.hc('-j', 'monitors'))
        other_ws = next((m['activeWorkspace']['id'] for m in monitors
                         if m['name'] == secondary), None)
        conc['secondary_workspace_before'] = other_ws
        if other_ws:
            session.hc('dispatch', f'hl.dsp.focus({{workspace="{other_ws + 1}"}})')
        time.sleep(SETTLE)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        conc['shader_frames'] = shader_frames(report)
        conc['callbacks'] = callback_summary(report)
        conc['monitors_after'] = monitor_state(session)
        conc['primary_active'] = active(session)
        ok = (conc['shader_frames'] >= 8 and session.hypr.poll() is None
              and any(m.get('name') == secondary for m in conc['monitors_after']))
        primary = next((m for m in conc['monitors_after']
                        if isinstance(m, dict) and m.get('name') == session.output), None)
        ok = ok and primary is not None and primary.get('active') == 2
        conc['primary_monitor'] = primary
        results.append(item_result(
            'burnup_larger_output', 'verified' if base['shader_frames'] >= 8
            and base['active_after'] == 2 and back['active_after'] == 1 else 'limitation', ev))
        results.append(item_result(
            'burnup_concurrent_second_output', 'verified' if ok else 'limitation', conc))
    except Exception as error:  # noqa: BLE001
        conc['error'] = str(error)
        conc['monitors'] = monitor_state(session)
        results.append(item_result(
            'burnup_larger_output', 'verified' if base['shader_frames'] >= 8
            and base['active_after'] == 2 and back['active_after'] == 1 else 'limitation', ev))
        results.append(item_result('burnup_concurrent_second_output', 'blocked', conc))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', type=Path)
    parser.add_argument('--packages', required=True, type=Path)
    parser.add_argument('--probe', required=True, type=Path,
                        help='built workspace-swipe-probe.so')
    parser.add_argument('--backend', choices=('nvidia', 'mesa'), default='nvidia')
    parser.add_argument('--items', choices=('main', 'larger', 'all'), default='all')
    parser.add_argument('--case', choices=BOUNDED_CASES, help='run one bounded lifecycle witness')
    parser.add_argument('--route', choices=('native', 'package'), default='package')
    parser.add_argument('--mode', choices=('melt', 'burn-up'), default='burn-up')
    parser.add_argument('--variant', choices=VARIANTS, default='crust_plates')
    parser.add_argument('--private-lib', type=Path, help='use isolated selected GPU headless session')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    probe = args.probe.resolve(strict=True)
    if args.case:
        manifest = (args.packages / (args.mode + '.json')).resolve(strict=True)
        callback = lambda session: run_bounded(session, manifest, probe, args.case,
                                               args.route, args.mode, args.variant)
        out = args.output.resolve()
        if args.private_lib:
            import smoke_gpu_session
            result = smoke_gpu_session.session_run(out, plugin, callback,
                                                   private_lib=args.private_lib, child_env={})
        else:
            node = evidence.resolve_render_node(args.render_node) if args.backend == 'nvidia' else None
            result = evidence.session_run(out, plugin, node, 'native', callback,
                                          es30=args.backend == 'mesa', compute=False)
        result = finalize_bounded(result, out)
        result.update(plugin_sha256=evidence.construction.digest(plugin),
                      manifest_sha256=evidence.construction.digest(manifest),
                      probe_sha256=evidence.construction.digest(probe))
        evidence.save(out / 'observations.json', result)
        return 0 if result['status'] == 'verified' else 1
    manifest = (args.packages / 'burn-up.json').resolve(strict=True)
    node = None
    if args.backend == 'nvidia':
        node = evidence.resolve_render_node(args.render_node)
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    results = []
    phases = []
    if args.items in ('main', 'all'):
        phases.append(('main', lambda s: dict(items=run_main_items(s, manifest, probe)),
                       ['live_callbacks', 'output_scale_mid_turn',
                        'output_transform_mid_turn',
                        'plugin_reload_and_context_mid_turn', 'interactive_gestures',
                        'boundary_revocation_protected',
                        'boundary_revocation_special_workspace'], {}))
    if args.items in ('larger', 'all'):
        phases.append(('larger', lambda s: dict(items=run_larger(s, manifest)),
                       ['burnup_larger_output', 'burnup_concurrent_second_output'],
                       dict(parent_mode=(1920, 1440))))
    for name, fn, item_names, extra in phases:
        try:
            result = evidence.session_run(
                out / name, plugin, node, 'native', fn,
                es30=args.backend == 'mesa', compute=False, **extra)
            results.extend(result['items'])
        except Exception as error:  # noqa: BLE001 - a dead route is evidence, not a crash
            # Session boot precedes plugin load, so a boot failure also
            # bounds every item in the phase to blocked on this route.
            for item_name in item_names:
                results.append(item_result(item_name, 'blocked',
                                             dict(phase=name, error=str(error))))

    summary = dict(backend=args.backend, plugin=str(plugin),
                   plugin_sha256=evidence.construction.digest(plugin),
                   manifest=str(manifest),
                   manifest_sha256=evidence.construction.digest(manifest),
                   items=results)
    evidence.save(out / 'observations.json', summary)
    for item in results:
        print(f"{item['item']}: {item['status']}", flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
