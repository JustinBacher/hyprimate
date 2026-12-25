#!/usr/bin/env python3
"""Check hl.plugin.hyprimate.configure() in a private compositor.

Runs Hyprland inside a virtual KWin on a GPU render node, with its own home
directory, so the host session and installed effects are untouched. For
example::

    python3 tests/nested/effect_config_evidence.py /tmp/effect-config \\
        --plugin build/hyprimate.so
"""
import argparse
import json
from pathlib import Path
import subprocess
import time

import compute_evidence as evidence

RED, GREEN, BLUE, YELLOW = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)
DURATION_MS = 5000


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def write_effect(directory, events, tint, *, described):
    """A flat color over the window, so one pixel identifies the effect that drew it."""
    directory.mkdir(parents=True, exist_ok=True)
    (directory / 'flat.frag').write_text(
        'layout(location=0) out vec4 color;\nvoid main() { color = vec4(tint, 1.0); }\n')
    (directory / 'effect.json').write_text(json.dumps({
        'version': 1, 'events': events, 'fragment': 'flat.frag',
        'parameters': {'tint': {'type': 'vec3', 'default': [1, 1, 1], 'min': 0, 'max': 1}}}))
    if described:
        (directory / 'config.json').write_text(json.dumps({
            'version': 1, 'events': {event: 'effect.json' for event in events},
            'options': {
                'paint': {'type': 'vec3', 'default': tint, 'bind': 'tint'},
                'duration': {'type': 'float', 'duration': True, 'default': DURATION_MS}}}))


def center(client):
    (x, y), (width, height) = client['at'], client['size']
    return x + width // 2, y + height // 2


def expect_color(session, label, position, color):
    seen = session.snap(label).getpixel(position)
    require(max(abs(a - b) for a, b in zip(seen, color)) <= 8, (label, 'expected', color, 'saw', seen))
    return seen


def expect_no_effect(session, label, position):
    seen = session.snap(label).getpixel(position)
    require(all(max(abs(a - b) for a, b in zip(seen, color)) > 8
                for color in (RED, GREEN, BLUE, YELLOW)), (label, 'an effect drew', seen))
    return seen


def opened(session, label):
    mapped = session.open(label)
    time.sleep(.6)
    client = session.lookup(label)
    monitor = session.monitor()
    position = center(client)
    require(position[0] < monitor['width'] and position[1] < monitor['height'],
            (label, 'window is off screen', 'at map', mapped['at'], mapped['size'],
             'now', client['at'], client['size'], 'monitor', monitor['width'], monitor['height']))
    return position


def verify(session):
    installed = Path(session.env['XDG_DATA_HOME']) / 'hyprimate/shaders/flat'
    checkout = session.out / 'checkout'
    write_effect(installed, ['open', 'close'], [1, 0, 0], described=True)
    write_effect(checkout, ['close'], [1, 1, 1], described=False)
    config = session.runtime / 'construction.lua'
    original = config.read_text()
    results = {}

    def reload(extra=''):
        config.write_text(original + extra)
        session.hc('reload')
        time.sleep(.6)
        errors = session.hc('configerrors').strip()
        require(not errors, ('configuration errors', errors))

    reload(f'''
if hl.plugin and hl.plugin.hyprimate then
    local checkout, green = {json.dumps(str(checkout))}, {{ 0, 1, 0 }}
    hl.plugin.hyprimate.configure({{
        window = {{
            effect = "flat",
            close = {{
                effect = checkout,
                options = {{ [checkout] = {{ tint = green, duration = {DURATION_MS} }} }},
            }},
        }},
    }})
end
''')
    position = opened(session, 'installed')
    results['config file: open uses the package default'] = expect_color(
        session, 'installed-open', position, RED)
    time.sleep(DURATION_MS / 1000)
    expect_no_effect(session, 'installed-settled', position)
    session.close('installed')
    results['config file: close uses another effect by path'] = expect_color(
        session, 'checkout-close', position, GREEN)
    time.sleep(DURATION_MS / 1000 + .5)

    # A running animation keeps the package it started with.
    position = opened(session, 'running')
    write_effect(installed, ['open', 'close'], [1, 1, 0], described=True)
    session.hc('reload')
    time.sleep(.6)
    results['reload: running animation is unchanged'] = expect_color(
        session, 'running-after-reload', position, RED)
    session.close('running')
    time.sleep(DURATION_MS / 1000 + .5)
    position = opened(session, 'reloaded')
    results['reload: new package data without a plugin rebuild'] = expect_color(
        session, 'reloaded-open', position, YELLOW)
    session.close('reloaded')
    time.sleep(DURATION_MS / 1000 + .5)

    session.hc('eval', 'local blue = { 0, 0, 1 }; hl.plugin.hyprimate.configure({ window = {'
               ' effect = "flat", close = { enabled = false },'
               ' options = { flat = { paint = blue } } } })')
    position = opened(session, 'interactive')
    results['interactive: applies at once'] = expect_color(
        session, 'interactive-open', position, BLUE)
    session.close('interactive')
    results['interactive: disabled close has no effect'] = expect_no_effect(
        session, 'interactive-close', position)

    try:
        session.hc('eval', 'hl.plugin.hyprimate.configure({ window = { style = "paper" } })')
    except (RuntimeError, subprocess.CalledProcessError) as error:
        message = getattr(error, 'stdout', None) or str(error)
        require('window.style is not a setting' in message, ('unexpected message', message))
        results['mistake: message'] = message.strip()
    else:
        raise RuntimeError('an unknown setting was accepted')
    position = opened(session, 'after-mistake')
    expect_color(session, 'after-mistake-open', position, BLUE)
    session.close('after-mistake')

    session.hc('eval', 'hl.plugin.hyprimate.configure({ window = { effect = "absent" } })')
    position = opened(session, 'missing')
    results['missing effect: ordinary window'] = expect_no_effect(session, 'missing-open', position)
    log = session.hc('rollinglog')  # The log file is buffered.
    require('effect "absent" not found in' in log, 'the missing effect was not reported')
    session.close('missing')

    reload()
    position = opened(session, 'removed')
    results['removed: settings apply again'] = expect_no_effect(session, 'removed-open', position)
    session.close('removed')
    return {'checks': results}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('output', type=Path, help='new directory for logs and captures')
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    args = parser.parse_args()
    output = args.output.resolve()
    result = evidence.session_run(output, args.plugin.resolve(strict=True),
                                  evidence.resolve_render_node(args.render_node), 'native', verify)
    evidence.save(output / 'observations.json', result)
    for name, seen in result['checks'].items():
        print(f'{name}: {seen}')


if __name__ == '__main__':
    main()
