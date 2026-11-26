#!/usr/bin/env python3
"""Capture native Smoke's open, travel, resize and interrupted close privately.

This records motion and profiles for one 1280x960 scene; it does not measure
package parity or hardware presentation latency.
"""
import argparse
import json
from pathlib import Path
import time

import compute_evidence as evidence
from cube_package_evidence import configure, difference


def verify(session):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",'
              'options={smoke={variation=0}},movement={enabled=true},'
              'open={enabled=true,options={smoke={duration=1400,direction="inside"}}},'
              'close={enabled=true,options={smoke={duration=1600,direction="bottom"}}}}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false})')
    # Output metadata can converge before the fixture's wallpaper has resized.
    # The settled fixture is non-gray at all four corners; the startup matte
    # outside the old wallpaper extent is gray.
    previous = None

    def settled_background():
        nonlocal previous
        current = session.snap('background')
        width, height = current.size
        opaque_fixture = all(max(pixel) != min(pixel) for pixel in (
            current.getpixel((0, 0)), current.getpixel((width - 1, 0)),
            current.getpixel((0, height - 1)), current.getpixel((width - 1, height - 1))))
        stable = previous is not None and difference(current, previous) == 0
        previous = current
        return current if opaque_fixture and stable else None

    background = evidence.until(settled_background, session.hypr)
    stages = {}

    def profile(name, action, offsets, settle, operation='shared'):
        session.hc('hyprimate:profile', 'start')
        started = time.monotonic()
        action()
        frames, times = [], []
        for index, offset in enumerate(offsets):
            time.sleep(max(0, started + offset - time.monotonic()))
            times.append(time.monotonic() - started)
            frames.append(session.snap(f'{name}-{index + 1:02d}'))
        time.sleep(max(0, started + settle - time.monotonic()))
        terminal = session.snap(f'{name}-settled') if settle > offsets[-1] else frames[-1]
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / f'{name}-profile.json', report)
        draws = sum(row['drawn_frames'] for row in report['styles']
                    if row['domain'] == 'window' and row['style'] == 'smoke'
                    and row['operation'] == operation)
        distance = [difference(frame, terminal) for frame in frames]
        if draws < 4 or max(distance) < .5:
            raise RuntimeError(('native Smoke did not visibly animate', name, draws, distance))
        stages[name] = {'draws': draws, 'request_at_s': times, 'difference_from_last': distance}
        return terminal

    ident = 'smoke-native-reference'
    window = None

    def open_window():
        nonlocal window
        window = session.open(ident)

    opened = profile('open', open_window, (.28, .57, .89, 1.18), 1.9)
    if difference(opened, background) < 4:
        raise RuntimeError('settled window not visible')
    base = tuple(window['at']) + tuple(window['size'])
    selector = 'window="address:' + window['address'] + '"'

    def sweep(start, end, count=10):
        for i in range(1, count + 1):
            x, y, w, h = (round(a + (b - a) * i / count) for a, b in zip(start, end))
            commands = [f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},relative=false,{selector}}})).ok)']
            if start[2:] != end[2:]:
                commands.insert(0, f'assert(hl.dispatch(hl.dsp.window.resize({{x={w},y={h},{selector}}})).ok)')
            session.hc('eval', ';'.join(commands))
            time.sleep(.022)

    moved = (135, 305, *base[2:])
    resized = (135, 305, 690, 385)
    profile('move', lambda: sweep(base, moved), (.36, .65, 1.02), 2.8)
    profile('resize', lambda: sweep(moved, resized), (.37, .68, 1.03), 2.8)
    if tuple(session.lookup(ident)['size']) != resized[2:]:
        raise RuntimeError('reference client did not resize to the requested extent')

    def interrupt():
        sweep(resized, (425, 480, *resized[2:]), 6)
        session.close(ident)

    final = profile('move-to-close', interrupt, (.46, .77, 1.12, 1.48), 3.4, 'close')
    if session.lookup(ident) or difference(final, background) > .5:
        raise RuntimeError('retained close did not return to the unchanged background')
    return stages


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', required=True, type=Path)
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    node = args.render_node.resolve(strict=True)
    if not node.is_char_device():
        parser.error('expected a DRM render character device')
    out = args.output.resolve()
    result = evidence.session_run(out, plugin, node, 'native', verify, compute=False)
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    evidence.save(out / 'observations.json', result)
    print(f'Native Smoke evidence written to {out}')


if __name__ == '__main__':
    main()
