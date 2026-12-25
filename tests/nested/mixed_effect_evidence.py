#!/usr/bin/env python3
"""Interrupt one effect with another in a private compositor.

Each window event gets its own solid color, so a pixel shows which effect is drawing.
With --shaders, also interrupts shipped effects with each other and reports faults.
For example::

    python3 tests/nested/mixed_effect_evidence.py /tmp/mixed-effects \\
        --plugin build/hyprimate.so
"""
import argparse
import json
from pathlib import Path
import time

import compute_evidence as evidence
from effect_config_evidence import center, write_effect
from shipped_effect_evidence import warnings

COLORS = {'open': (255, 0, 0), 'movement': (0, 255, 0), 'resize': (255, 255, 0), 'close': (0, 0, 255)}
MANIFEST_EVENTS = {'open': 'open', 'movement': 'move', 'resize': 'resize', 'close': 'close'}
DURATION_MS = 4000
# Translucent windows show some of what is behind them.
TOLERANCE = 8


def seen_effect(session, label, position):
    """The event whose color is on screen, or the pixel when none is."""
    pixel = session.snap(label).getpixel(position)
    for event, color in COLORS.items():
        if max(abs(a - b) for a, b in zip(pixel, color)) <= TOLERANCE:
            return event
    return list(pixel)


def move_and_resize(session, item, x, y, width, height):
    """Changes both in one frame, as a layout change does."""
    window = f'relative=false,window="address:{item["address"]}"'
    session.hc('eval', f'hl.dispatch(hl.dsp.window.resize({{x={width},y={height},{window}}})); '
               f'hl.dispatch(hl.dsp.window.move({{x={x},y={y},{window}}}))')


def color_cases(session):
    root = session.out / 'effects'
    events = []
    for event, color in COLORS.items():
        write_effect(root / event, [MANIFEST_EVENTS[event]], [c / 255 for c in color], described=False)
        options = f'{{ [root .. "{event}"] = {{ tint = {{ {", ".join(str(c // 255) for c in color)} }},' \
                  f' duration = {DURATION_MS} }} }}'
        events.append(f'{event} = {{ effect = root .. "{event}", options = {options} }}')
    session.hc('eval', f'local root = {json.dumps(str(root) + "/")}; '
               'hl.plugin.hyprimate.configure({ window = { ' + ', '.join(events) + ' } })')

    def opened(name):
        session.open(name)
        time.sleep(.5)
        return session.lookup(name)

    def moved(name):
        session.move_item(session.lookup(name), 500, 320)
        time.sleep(.4)
        return center(session.lookup(name))

    def resized(name):
        session.resize_item(session.lookup(name), 560, 380)
        time.sleep(.4)
        return center(session.lookup(name))

    settle = DURATION_MS / 1000 + .6
    results = {}

    item = opened('open-move-close')
    results['open'] = seen_effect(session, 'a-open', center(item))
    position = moved('open-move-close')
    results['open interrupted by movement'] = seen_effect(session, 'a-move', position)
    session.close('open-move-close')
    results['movement interrupted by close'] = seen_effect(session, 'a-close', position)
    time.sleep(settle)

    item = opened('open-close')
    session.close('open-close')
    results['open interrupted by close'] = seen_effect(session, 'b-close', center(item))
    time.sleep(settle)

    opened('open-resize-close')
    position = resized('open-resize-close')
    results['open interrupted by resize'] = seen_effect(session, 'c-resize', position)
    session.close('open-resize-close')
    results['resize interrupted by close'] = seen_effect(session, 'c-close', position)
    time.sleep(settle)

    opened('settled')
    time.sleep(settle)
    position = moved('settled')
    results['movement from rest'] = seen_effect(session, 'd-move', position)
    position = resized('settled')
    results['movement interrupted by resize'] = seen_effect(session, 'd-resize', position)
    position = moved('settled')
    results['resize interrupted by movement'] = seen_effect(session, 'd-move-again', position)
    time.sleep(settle)
    results['after everything settles'] = seen_effect(session, 'd-rest', position)
    session.close('settled')
    time.sleep(settle)

    # Turning resize off also ends a movement effect that is still running.
    session.hc('eval', f'local root = {json.dumps(str(root) + "/")}; '
               'hl.plugin.hyprimate.configure({ window = { ' +
               ', '.join(e for e in events if not e.startswith('resize')) +
               ', resize = { enabled = false } } })')
    opened('resize-off')
    time.sleep(settle)
    results['movement with resize off'] = seen_effect(session, 'e-move', moved('resize-off'))
    move_and_resize(session, session.lookup('resize-off'), 430, 300, 560, 380)
    time.sleep(.4)
    position = center(session.lookup('resize-off'))
    results['resize while resize is off'] = seen_effect(session, 'e-resize', position)
    session.close('resize-off')
    time.sleep(settle)
    return results


def shipped_cases(session, shaders):
    results = {}
    for opening, movement, closing in (('liquid', 'cloth', 'burn'), ('burn', 'liquid', 'paper'),
                                       ('swarm', 'smoke', 'construction'), ('paper', 'swarm', 'bubble'),
                                       ('construction', 'bubble', 'cloth'), ('smoke', 'paper', 'swarm'),
                                       ('liquid', 'smoke', 'cloth'), ('paper', 'cloth', 'paper'),
                                       ('cloth', 'paper', 'cloth')):
        label = f'{opening}-{movement}-{closing}'
        session.hc('eval', f'local shaders = {json.dumps(str(shaders) + "/")}; '
                   'hl.plugin.hyprimate.configure({ window = { '
                   f'open = {{ effect = shaders .. "{opening}" }}, '
                   f'movement = {{ effect = shaders .. "{movement}" }}, '
                   f'resize = {{ enabled = false }}, '
                   f'close = {{ effect = shaders .. "{closing}" }} }} }})')
        before = len(warnings(session))
        session.hc('hyprimate:profile', 'start')
        session.open(label)
        time.sleep(.25)
        session.move_item(session.lookup(label), 420, 300)
        time.sleep(.25)
        session.close(label)
        time.sleep(1.2)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / f'{label}-profile.json', report)
        drawn = {}
        for row in report.get('styles', []):
            if row.get('domain') == 'window':
                drawn[row['operation']] = drawn.get(row['operation'], 0) + int(row['drawn_frames'])
        results[label] = {
            'started': [event for event in ('open', 'move', 'close') if event in drawn],
            'drawn_frames': {name: drawn.get(name, 0) for name in ('shared', 'close')},
            'faults': warnings(session)[before:]}
        time.sleep(1)

    # Swarm's resize is a movement of its own when another effect moves the window.
    label = 'smoke-move-swarm-resize'
    session.hc('eval', f'local shaders = {json.dumps(str(shaders) + "/")}; '
               'hl.plugin.hyprimate.configure({ window = { open = { enabled = false }, '
               'movement = { effect = shaders .. "smoke" }, resize = { effect = shaders .. "swarm" }, '
               'close = { effect = shaders .. "burn" } } })')
    before = len(warnings(session))
    session.open(label)
    time.sleep(.6)
    session.hc('hyprimate:profile', 'start')
    move_and_resize(session, session.lookup(label), 300, 220, 520, 360)
    time.sleep(.6)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / f'{label}-profile.json', report)
    drawn = {}
    for row in report.get('styles', []):
        if row.get('domain') == 'window':
            drawn[row['operation']] = drawn.get(row['operation'], 0) + int(row['drawn_frames'])
    session.close(label)
    time.sleep(1.2)
    results[label] = {'started': ['open', 'move', 'close'] if 'move' in drawn else sorted(drawn),
                      'drawn_frames': {'shared': drawn.get('shared', 0)},
                      'faults': warnings(session)[before:]}
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('output', type=Path, help='new directory for logs and captures')
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--shaders', type=Path, help='hyprimate/shaders directory of a staged install')
    parser.add_argument('--blur', action='store_true', help='use translucent windows with blur behind them')
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    args = parser.parse_args()
    output = args.output.resolve()

    result = {}

    def verify(session):
        global TOLERANCE
        if args.blur:
            TOLERANCE = 48
            session.hc('eval', 'hl.config({ decoration = { active_opacity = 0.9, '
                       'inactive_opacity = 0.9, blur = { enabled = true } } })')
        result['colors'] = color_cases(session)
        if args.shaders:
            result['shipped'] = shipped_cases(session, args.shaders.resolve(strict=True))
        return dict(result)

    # Cloth's movement runs compute passes.
    harness = None
    try:
        evidence.session_run(output, args.plugin.resolve(strict=True),
                             evidence.resolve_render_node(args.render_node), 'native', verify,
                             compute=bool(args.shaders))
    except RuntimeError as error:
        if 'colors' not in result or (args.shaders and 'shipped' not in result):
            raise
        harness = error  # The cases ran; only the harness's closing checks failed.
    evidence.save(output / 'observations.json', result)
    expected = {'open': 'open', 'after everything settles': None, 'movement from rest': 'movement',
                'movement with resize off': 'movement', 'resize while resize is off': None}
    failed = False
    for name, seen in result['colors'].items():
        wanted = expected.get(name, name.rsplit(' ', 1)[-1])
        good = isinstance(seen, list) if wanted is None else seen == wanted
        failed |= not good
        print(f'{"ok  " if good else "FAIL"} {name}: {seen}')
    for name, case in result.get('shipped', {}).items():
        good = len(case['started']) == 3 and all(case['drawn_frames'].values())
        failed |= not good
        print(f'{"ok  " if good else "FAIL"} {name}: started {", ".join(case["started"])}, drawn {case["drawn_frames"]}, {len(case["faults"])} faults'
              + (f', first: {case["faults"][0]}' if case['faults'] else ''))
    if harness: print(f'FAIL harness: {harness}')
    return 1 if failed or harness else 0


if __name__ == '__main__':
    raise SystemExit(main())
