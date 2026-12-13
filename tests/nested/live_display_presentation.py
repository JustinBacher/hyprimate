#!/usr/bin/env python3
"""Measure hardware presentation of built-in effects on the user's live Hyprland.

Runs only against the live session named by HYPRLAND_INSTANCE_SIGNATURE, on one
monitor and two dedicated workspaces. The plugin is loaded for the run and
unloaded afterwards. Each profiled event records the plugin's presentation
statistics: timestamped presentation intervals, late intervals and estimated
missed refreshes. Nothing here changes monitor modes, animations or user config.
"""
import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import time

WORKSPACE_CASES = (
    ('rotation', 'style="rotation"'),
    ('cube-solid', 'style="cube",options={cube={variant="solid"}}'),
    ('planet_hop', 'style="planet_hop"'),
    ('lava-melt', 'style="lava",options={lava={variant="crust_plates",window_behavior="melt_with_workspace"}}'),
    ('lava-burn-up', 'style="lava",options={lava={variant="crust_plates",window_behavior="burn_up"}}'),
)
WINDOW_STYLES = ('liquid', 'paper', 'cloth', 'swarm', 'bubble', 'smoke', 'burn', 'construction')
NATIVE_CASES = {
    'planet_hop': 'style="planet_hop",options={planet_hop={backend="native"}}',
    'lava-melt': ('style="lava",options={lava={backend="native",variant="crust_plates",'
                  'window_behavior="melt_with_workspace"}}'),
    'lava-burn-up': ('style="lava",options={lava={backend="native",variant="crust_plates",'
                     'window_behavior="burn_up"}}'),
}
ROW_KEYS = ('domain', 'style', 'operation', 'drawn_frames', 'presentation_events',
            'untimestamped_presentation_events', 'late_presentation_intervals',
            'estimated_missed_refreshes', 'late_presentations', 'presentation_intervals',
            'presentation_callback_intervals')


def hc(*args):
    result = subprocess.run(['hyprctl', *args], capture_output=True, text=True, timeout=15)
    if result.returncode:
        raise RuntimeError((args, result.stdout, result.stderr))
    return result.stdout.strip()


def dispatch(expression):
    reply = hc('dispatch', expression)
    if reply.lower() != 'ok':
        raise RuntimeError((expression, reply))


def configure(settings):
    hc('eval', 'hl.config({plugin={hyprimate={' + settings + '}}})')
    errors = hc('configerrors')
    if errors:
        raise RuntimeError(('configuration errors', settings, errors))


def loaded_plugins():
    return [line.split()[1] for line in hc('plugin', 'list').splitlines() if line.startswith('Plugin ')]


def profile(action, settle, event=None):
    hc('hyprimate:profile', 'start')
    action()
    time.sleep(settle)
    report = json.loads(hc('hyprimate:profile', 'stop'))
    # Live window draws are charged to a shared row, so tag each row with the
    # single event this profile window covered.
    return [{key: row.get(key) for key in ROW_KEYS} | {'event': event} for row in report.get('styles', [])
            if row.get('drawn_frames')]


def clients(title):
    return [c for c in json.loads(hc('-j', 'clients')) if c['title'] == title]


def summarize(rows):
    rows = [row for row in rows if row['drawn_frames']]
    intervals = [row['presentation_intervals'] for row in rows if row['presentation_intervals'].get('samples')]
    return {
        'events': len(rows),
        'drawn_frames': sum(row['drawn_frames'] for row in rows),
        'presentation_events': sum(row['presentation_events'] or 0 for row in rows),
        'untimestamped': sum(row['untimestamped_presentation_events'] or 0 for row in rows),
        'late_intervals': sum(row['late_presentation_intervals'] or 0 for row in rows),
        'estimated_missed_refreshes': sum(row['estimated_missed_refreshes'] or 0 for row in rows),
        'interval_samples': sum(item['samples'] for item in intervals),
        'worst_p95_ms': max((item['p95_ms'] for item in intervals), default=None),
        'worst_max_ms': max((item['max_ms'] for item in intervals), default=None),
        'median_p50_ms': sorted(item['p50_ms'] for item in intervals)[len(intervals) // 2] if intervals else None,
        # Untimestamped routes (e.g. a nested Wayland output) only have frame-callback cadence.
        'callback_median_p50_ms': (lambda values: values[len(values) // 2] if values else None)(
            sorted(row['presentation_callback_intervals']['p50_ms'] for row in rows
                   if row['presentation_callback_intervals'].get('samples'))),
        'callback_worst_p95_ms': max((row['presentation_callback_intervals']['p95_ms'] for row in rows
            if row['presentation_callback_intervals'].get('samples')), default=None),
        'callback_worst_max_ms': max((row['presentation_callback_intervals']['max_ms'] for row in rows
            if row['presentation_callback_intervals'].get('samples')), default=None),
        'rows_with_late_callback': sum(1 for row in rows if row['presentation_callback_intervals'].get('samples')
            and row['presentation_callback_intervals']['max_ms'] >
                1.5 * row['presentation_callback_intervals']['p50_ms']),
        'styles': sorted({f"{row['domain']}/{row['style']}/{row['operation']}" for row in rows}),
        'late': [{'event': row['event'], 'row': f"{row['style']}/{row['operation']}",
                  'of_presentations': row['presentation_events'], **late}
                 for row in rows for late in (row.get('late_presentations') or [])],
    }


def workspace_case(settings, workspaces, turns):
    configure('window={enabled=false,movement={enabled=false}},workspace={enabled=true,' + settings + '}')
    rows = []
    for index in range(turns + 2):
        destination = workspaces[index % 2]
        turn = profile(lambda: dispatch(f'hl.dsp.focus({{workspace="{destination}"}})'), 1.3)
        if index >= 2:  # two warmup turns
            rows += [row for row in turn if row['domain'] == 'workspace']
    return rows


def window_case(style, workspace, repeats, monitor, cross_monitor=None):
    configure('workspace={enabled=false},window={enabled=true,style="' + style + '",'
              'open={enabled=true},close={enabled=true},movement={enabled=true}}')
    dispatch(f'hl.dsp.focus({{workspace="{workspace}"}})')
    time.sleep(1.5)  # let the workspace switch finish; events during it are a separate case
    rows = []
    for index in range(repeats):
        title = f'hyprimate-live-{style}-{index}'
        # Open on the test workspace even if pointer focus is on another output.
        rows += profile(lambda: dispatch(f'hl.dsp.exec_cmd("alacritty --title {title}", '
                                         f'{{workspace="{workspace} silent"}})'), 1.5, 'open')
        found = clients(title)
        if len(found) != 1 or found[0]['workspace']['id'] != workspace:
            raise RuntimeError(f'{style}: expected test window {title} on workspace {workspace}')
        selector = json.dumps('address:' + found[0]['address'])
        move = lambda x, y, relative: hc('eval', f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},'
                                                f'relative={str(relative).lower()},window={selector}}})).ok)')
        resize = lambda x, y, relative: hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={x},y={y},'
                                                  f'relative={str(relative).lower()},window={selector}}})).ok)')
        # Float at a fixed size well inside the test output, then measure.
        dispatch(f'hl.dsp.window.float({{action="toggle",window={selector}}})')
        resize(monitor['width'] // 2, monitor['height'] // 2, False)
        move(monitor['x'] + monitor['width'] // 8, monitor['y'] + monitor['height'] // 8, False)
        time.sleep(1.2)
        rows += profile(lambda: move(monitor['width'] // 8, 0, True), 1.2, 'move')
        rows += profile(lambda: resize(monitor['width'] // 10, monitor['height'] // 10, True), 1.2, 'resize')
        if cross_monitor:
            # Carry the floating window onto the other output (centre to centre).
            window = clients(title)[0]
            target = next(m for m in json.loads(hc('-j', 'monitors')) if m['name'] == cross_monitor)
            x = round(target['x'] + (target['width'] / target['scale'] - window['size'][0]) / 2)
            y = round(target['y'] + (target['height'] / target['scale'] - window['size'][1]) / 2)
            rows += profile(lambda: move(x - window['at'][0], y - window['at'][1], True), 1.4, 'cross-monitor')
            moved, = clients(title)
            if moved['address'] != window['address'] or moved['at'] != [x, y]:
                raise RuntimeError(f'{style}: test window did not reach {cross_monitor}')

            # Coordinates alone do not move ownership. Transfer to the visible destination
            # workspace, then undo the coordinate translation that the transfer applies.
            destination = target['activeWorkspace']['id']
            if moved['monitor'] != target['id'] or moved['workspace']['id'] != destination:
                dispatch(f'hl.dsp.window.move({{workspace="{destination}",follow=false,window={selector}}})')
                move(x, y, False)
                time.sleep(1.2)
            placed, = clients(title)
            if (placed['address'] != window['address'] or placed['monitor'] != target['id'] or
                    placed['workspace']['id'] != destination or placed['at'] != [x, y]):
                raise RuntimeError(f'{style}: destination did not own the in-bounds Close window')
        pid = found[0]['pid']
        close_rows = profile(lambda: os.kill(pid, signal.SIGTERM), 1.6, 'close')
        if clients(title):
            raise RuntimeError(f'{style}: test window {title} did not close')
        if cross_monitor:
            # A shared row (e.g. Burn's overlapping ground) is not proof of a Close draw.
            close_rows = [row for row in close_rows if row['domain'] == 'window' and row['operation'] == 'close']
            if not close_rows:
                raise RuntimeError(f'{style}: no Close draw after transfer to {cross_monitor}')
        rows += close_rows
    return [row for row in rows if row['domain'] == 'window']


def run(plugin, phase, args, out):
    if 'hyprimate' in loaded_plugins():
        raise RuntimeError('a hyprimate plugin is already loaded; unload it first')
    hc('plugin', 'load', str(plugin))
    try:
        dispatch(f'hl.dsp.focus({{monitor="{args.monitor}"}})')
        monitor = next(m for m in json.loads(hc('-j', 'monitors')) if m['name'] == args.monitor)
        results = {'plugin': str(plugin), 'monitor': {key: monitor[key] for key in
                   ('name', 'width', 'height', 'refreshRate', 'scale', 'currentFormat', 'vrr')}}
        for workspace in args.workspaces:
            dispatch(f'hl.dsp.focus({{workspace="{workspace}"}})')
            if not any(c['workspace']['id'] == workspace for c in json.loads(hc('-j', 'clients'))):
                dispatch(f'hl.dsp.exec_cmd("alacritty --title hyprimate-live-{workspace}", '
                         f'{{workspace="{workspace} silent"}})')
                time.sleep(1.2)
        if phase == 'package':
            for name, settings in () if args.window_only else WORKSPACE_CASES:
                rows = workspace_case(settings, args.workspaces, args.turns)
                results[name] = {'summary': summarize(rows), 'rows': rows}
                print(name, json.dumps(results[name]['summary']), flush=True)
            for style in args.styles or WINDOW_STYLES:
                rows = window_case(style, args.workspaces[0], args.repeats, monitor, args.cross_monitor)
                results['window-' + style] = {'summary': summarize(rows), 'rows': rows,
                    'by_event': {event: summarize([row for row in rows if row['event'] == event])
                                 for event in ('open', 'move', 'resize', 'cross-monitor', 'close')}}
                print('window-' + style, json.dumps(results['window-' + style]['summary']), flush=True)
        else:
            for name, settings in NATIVE_CASES.items():
                rows = workspace_case(settings, args.workspaces, args.turns)
                results[name] = {'summary': summarize(rows), 'rows': rows}
                print(phase, name, json.dumps(results[name]['summary']), flush=True)
        (out / f'{phase}.json').write_text(json.dumps(results, indent=1))
        return results
    finally:
        configure('window={enabled=false},workspace={enabled=false}')
        hc('plugin', 'unload', str(plugin))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, help='native-capable reference for Planet Hop and Lava')
    parser.add_argument('--monitor', required=True)
    parser.add_argument('--workspaces', type=int, nargs=2, default=(51, 52))
    parser.add_argument('--turns', type=int, default=8)
    parser.add_argument('--repeats', type=int, default=3)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--window-only', action='store_true', help='package window effects only')
    parser.add_argument('--styles', nargs='+', choices=WINDOW_STYLES, help='window styles to run')
    parser.add_argument('--cross-monitor', help='also move each floating test window onto this output')
    args = parser.parse_args()
    if not os.environ.get('HYPRLAND_INSTANCE_SIGNATURE'):
        raise SystemExit('no live Hyprland instance in the environment')
    args.out.mkdir(parents=True, exist_ok=False)
    (args.out / 'provenance.json').write_text(json.dumps({
        'hyprland': hc('version'), 'plugin': str(args.plugin.resolve()),
        'native_plugin': str(args.native_plugin.resolve()) if args.native_plugin else None,
        'monitor': args.monitor, 'workspaces': args.workspaces}, indent=1))
    order = ['package'] if not args.native_plugin else ['native-a', 'package', 'native-b']
    view = current_view()
    if any(workspace in args.workspaces for workspace in view['workspaces'].values()):
        raise SystemExit('a monitor is already showing a test workspace; return it to your own workspace first')
    try:
        for phase in order:
            run(args.native_plugin if phase.startswith('native') else args.plugin, phase, args, args.out)
    finally:
        # Remove the endpoint windows this run created, then return the user.
        for client in json.loads(hc('-j', 'clients')):
            if client['title'].startswith('hyprimate-live-'):
                os.kill(client['pid'], signal.SIGTERM)
        restore_view(view)


def current_view():
    """Each monitor's workspace and the focused monitor, to return the user afterwards."""
    monitors = json.loads(hc('-j', 'monitors'))
    return {'workspaces': {m['name']: m['activeWorkspace']['id'] for m in monitors},
            'focused': next(m['name'] for m in monitors if m['focused'])}


def restore_view(view):
    for name, workspace in view['workspaces'].items():
        dispatch(f'hl.dsp.focus({{monitor="{name}"}})')
        dispatch(f'hl.dsp.focus({{workspace="{workspace}"}})')
    dispatch(f'hl.dsp.focus({{monitor="{view["focused"]}"}})')


if __name__ == '__main__':
    main()
