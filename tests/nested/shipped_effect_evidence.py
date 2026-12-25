#!/usr/bin/env python3
"""Run every shipped effect through hl.plugin.hyprimate.configure() in a private compositor.

Takes the shader directory of a staged install and selects each effect there by path,
so installed effects are neither used nor changed. For example::

    DESTDIR=/tmp/stage cmake --install build --component shader-packages
    python3 tests/nested/shipped_effect_evidence.py /tmp/shipped-effects \\
        --plugin build/hyprimate.so \\
        --shaders /tmp/stage/usr/local/share/hyprimate/shaders

With --registered, the same effects are selected with window.style and workspace.style
instead. Those use the plugin's own install directory, so mount the staged one over it::

    bwrap --dev-bind / / \\
        --ro-bind /tmp/stage/usr/local/share/hyprimate/shaders /usr/local/share/hyprimate/shaders \\
        python3 tests/nested/shipped_effect_evidence.py /tmp/registered-effects \\
        --plugin build/hyprimate.so --shaders /usr/local/share/hyprimate/shaders --registered
"""
import argparse
import json
from pathlib import Path
import time

import compute_evidence as evidence

WINDOW_EFFECTS = ('liquid', 'paper', 'cloth', 'bubble', 'smoke', 'burn', 'construction', 'swarm')
WORKSPACE_EFFECTS = ('rotation', 'planet_hop', 'cube', 'lava')


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def warnings(session):
    return [line for line in session.hc('rollinglog').splitlines()
            if '[hyprimate]' in line and ('WARN' in line or 'ERR' in line)]


def configure(session, shaders, table, registered=None):
    before = len(warnings(session))
    if registered is not None:
        session.hc('eval', f'hl.config({{ plugin = {{ hyprimate = {registered} }} }})')
        time.sleep(.3)
    else:
        session.hc('eval', f'local shaders = {json.dumps(str(shaders) + "/")}; '
                   f'hl.plugin.hyprimate.configure({table})')
    rejected = warnings(session)[before:]
    require(not rejected, ('effect was not accepted', table, rejected))


def drawn(session, domain, action):
    session.hc('hyprimate:profile', 'start')
    action()
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    return sum(int(row.get('drawn_frames', 0)) for row in report.get('styles', [])
               if row.get('domain') == domain), report


def verify(session, shaders, registered):
    results = {}
    faults = {}
    for name in WINDOW_EFFECTS:
        configure(session, shaders,
                  f'{{ window = {{ effect = shaders .. "{name}" }} }}',
                  registered=f'{{ workspace = {{ enabled = false }}, window = {{ enabled = true, style = "{name}" }} }}' if registered else None)
        before = len(warnings(session))

        def lifecycle():
            session.open(name)
            time.sleep(.8)
            item = session.lookup(name)
            session.move_item(item, 420, 300)
            time.sleep(.5)
            session.close(name)
            time.sleep(.8)

        frames, report = drawn(session, 'window', lifecycle)
        evidence.save(session.out / f'{name}-profile.json', report)
        require(frames > 0, (name, 'drew no frames'))
        results[name] = frames
        # A fault ends one animation and is reported separately from a rejected effect.
        if found := warnings(session)[before:]:
            faults[name] = found
        time.sleep(1)

    session.open('left')
    for name in WORKSPACE_EFFECTS:
        configure(session, shaders, '{ window = { enabled = false },'
                  f' workspace = {{ enabled = true, effect = shaders .. "{name}" }} }}',
                  registered=f'{{ window = {{ enabled = false }}, workspace = {{ enabled = true, style = "{name}" }} }}' if registered else None)
        before = len(warnings(session))

        def switch():
            for workspace in (2, 1):
                session.hc('eval', f'assert(hl.dispatch(hl.dsp.focus({{ workspace = "{workspace}" }})).ok)')
                time.sleep(1.2)

        frames, report = drawn(session, 'workspace', switch)
        evidence.save(session.out / f'{name}-profile.json', report)
        require(frames > 0, (name, 'drew no frames'))
        results[name] = frames
        # A fault ends one animation and is reported separately from a rejected effect.
        if found := warnings(session)[before:]:
            faults[name] = found
    return {'drawn_frames': results, 'faults': faults}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('output', type=Path, help='new directory for logs and profiles')
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--shaders', type=Path, required=True,
                        help='hyprimate/shaders directory of a staged install')
    parser.add_argument('--registered', action='store_true',
                        help='select effects with the registered style settings')
    parser.add_argument('--render-node', type=Path,
                        help='override the active compositor GPU DRM render node')
    args = parser.parse_args()
    shaders = args.shaders.resolve(strict=True)
    output = args.output.resolve()
    # Cloth's movement runs compute passes.
    result = evidence.session_run(output, args.plugin.resolve(strict=True),
                                  evidence.resolve_render_node(args.render_node), 'native',
                                  lambda session: verify(session, shaders, args.registered),
                                  compute=True)
    evidence.save(output / 'observations.json', result)
    for name, frames in result['drawn_frames'].items():
        print(f'{name}: {frames} frames')
    for name, lines in result['faults'].items():
        print(f'{name}: {len(lines)} faults, first: {lines[0]}')


if __name__ == '__main__':
    main()
