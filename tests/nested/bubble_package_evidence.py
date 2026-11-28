#!/usr/bin/env python3
"""Private Bubble window lifecycle witness, deliberately without lower-scene refraction.

This exercises only ordinary mapped/retained client pixels. Detached wakes and
beads are not enabled and a matching wallpaper is not treated as an underlay.
"""
import argparse
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

IDENT = 'bubble-package-lifecycle'
DURATION = 1400


def verify(session, manifest):
    def settings(enabled):
        effect = json.dumps(str(manifest)) if enabled else '""'
        active = 'true' if enabled else 'false'
        configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
                  f'open={{enabled={active},effect={effect},effect_duration={DURATION}}},'
                  f'close={{enabled={active},effect={effect},effect_duration={DURATION}}},'
                  f'movement={{enabled={active}}},move={{effect={effect},effect_duration={DURATION}}}}}')
        session.hc('eval', 'hl.config({decoration={blur={enabled=false}}})')

    def same(name, expected):
        def match():
            image = session.snap(name)
            return image if not ImageChops.difference(image, expected).getbbox() else None
        return evidence.until(match, session.hypr)

    def count(report, route, operation):
        return count_frames(report, operation, route)

    settings(False)
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    background = stable_wallpaper(session)
    source = session.open(IDENT, image=True)
    time.sleep(.7)
    flat = session.snap('flat-reference')
    require(ImageChops.difference(flat, background).getbbox(), 'flat client absent')
    session.close(IDENT)
    same('flat-erased', background)
    settings(True)
    log_start = session.instance_log.stat().st_size
    results = {}

    session.hc('hyprimate:profile', 'start')
    source = session.open(IDENT, image=True)
    evidence.until(lambda: count(profile(session, 'report'), 'shader', 'shared') > 2, session.hypr)
    same('opening-exact-handoff', flat)
    report = profile(session, 'stop')
    require(count(report, 'shader', 'shared') > 2, 'package Open did not draw')
    require(count(report, 'bubble', 'shared') == 0, 'native Open fallback')
    evidence.save(session.out / 'open-profile.json', report)
    results['open'] = {'exact_flat_handoff': True, 'shader_shared': count(report, 'shader', 'shared')}

    session.hc('hyprimate:profile', 'start')
    origin = source['at']
    selector = 'window="address:' + source['address'] + '"'
    for i in range(1, 9):
        x, y = origin[0] + 14 * i, origin[1] + 4 * i
        session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},relative=false,{selector}}})).ok)')
        time.sleep(.025)
    evidence.until(lambda: count(profile(session, 'report'), 'shader', 'shared') > 1, session.hypr)
    session.snap('move-before-close')
    session.close(IDENT)
    same('move-close-erased', background)
    report = profile(session, 'stop')
    require(count(report, 'shader', 'shared') > 1 and count(report, 'shader', 'close') > 1,
            'Move to Close did not stay package-owned')
    require(count(report, 'bubble', 'shared') == 0 and count(report, 'bubble', 'close') == 0,
            'native Move/Close fallback')
    evidence.save(session.out / 'move-close-profile.json', report)
    results['move_close'] = {'exact_erase': True, 'shader_shared': count(report, 'shader', 'shared'),
                             'shader_close': count(report, 'shader', 'close')}

    session.hc('hyprimate:profile', 'start')
    session.open(IDENT, image=True)
    evidence.until(lambda: count(profile(session, 'report'), 'shader', 'shared') > 2, session.hypr)
    session.close(IDENT)
    same('open-close-erased', background)
    report = profile(session, 'stop')
    require(count(report, 'shader', 'shared') > 2 and count(report, 'shader', 'close') > 1,
            'interrupted Open to Close did not stay package-owned')
    require(count(report, 'bubble', 'shared') == 0 and count(report, 'bubble', 'close') == 0,
            'native interrupted Open/Close fallback')
    evidence.save(session.out / 'open-close-profile.json', report)
    with session.instance_log.open() as stream:
        stream.seek(log_start)
        failures = [line.strip() for line in stream if 'using native fallback' in line or
                    'window lifecycle' in line.lower() and 'fail' in line.lower()]
    require(not failures, ('package errors or fallback', failures))
    results['open_close'] = {'exact_erase': True, 'shader_close': count(report, 'shader', 'close')}
    results['scope'] = 'window-local client only; no lower-scene refraction or detached output'
    results['compositor'] = json.loads(session.hc('-j', 'version'))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path)
    parser.add_argument('--render-node', required=True, type=Path)
    parser.add_argument('--package', required=True, type=Path)
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'),
                        help='short directory for disposable compositor sockets and runtime state')
    args = parser.parse_args()
    plugin, node, manifest = (p.resolve(strict=True) for p in (args.plugin, args.render_node, args.package))
    if not node.is_char_device():
        parser.error('expected a DRM render character device')
    out = args.output.resolve()
    # The harness still checks both the requested DRM node and the private PID.
    evidence.RENDERER = 'NVIDIA'
    result = evidence.session_run(out, plugin, node, 'native',
                                  lambda session: verify(session, manifest),
                                  runtime_root=args.runtime_root.resolve(strict=True))
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    result['package_artifacts'] = {p.name: evidence.construction.digest(p) for p in manifest.parent.iterdir() if p.is_file()}
    evidence.save(out / 'observations.json', result)
    print(f'Bubble private window-local witness written to {out}')


if __name__ == '__main__':
    main()
