#!/usr/bin/env python3
"""Witness one conditional Cloth Open worker fault in a private stock compositor.

Run with a private mount of the test package at the plugin's compiled-in bundled
Cloth transition directory. The shared installation must never be overwritten.
Use a diagnostics plugin with the private worker receipt marker; the stock
compositor itself is unchanged. Require the actual worker budget trap text.
"""
import argparse
import hashlib
import os
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

IDENT = 'cloth-fault-witness'


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def select(session, enabled, duration):
    # No explicit effect: this exercises the ordinary Cloth bundled selector.
    configure(session, 'workspace={enabled=false},window={enabled=true,style="cloth",'
              f'open={{enabled={str(enabled).lower()},options={{cloth={{duration={duration}}}}}}},'
              'close={enabled=false},movement={enabled=false}}')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false}); '
               'hl.config({decoration={blur={enabled=false}}})')


def frames(report, route):
    return sum(count_frames(report, event, route) for event in ('open', 'shared'))


def verify(session):
    session.hc('eval', 'hl.window_rule({name="cloth-fault-tiled",'
               f'match={{title="^PaperEvidence-{IDENT}$"}},float=false}})')
    select(session, False, 1400)
    background = stable_wallpaper(session)
    baseline_client = session.open(IDENT, image=True)
    require(not baseline_client['floating'], 'baseline Open must be tiled')
    time.sleep(.65)
    flat = session.snap('flat-reference')
    left, top = baseline_client['at']
    width, height = baseline_client['size']
    box = (left, top, left + width, top + height)
    require(ImageChops.difference(flat.crop(box), background.crop(box)).getbbox(),
            'flat reference is not visible')
    session.close(IDENT)
    evidence.until(lambda: not ImageChops.difference(session.snap('flat-erased'), background).getbbox(), session.hypr)

    select(session, True, 1400)
    trace = session.out / 'hyprland.log'
    offset = trace.stat().st_size
    profile(session, 'start')
    client = session.open(IDENT, image=True)
    require(not client['floating'] and client['at'] == baseline_client['at'] and
            client['size'] == baseline_client['size'], ('unexpected fault-window geometry', client))

    def fault_lines():
        with trace.open('rb') as stream:
            stream.seek(offset)
            return stream.read().decode(errors='replace')

    def budget_trace():
        log = fault_lines()
        return log if 'Host call budget exceeded' in log else None

    faults = evidence.until(budget_trace, session.hypr)
    budget_faults = [line for line in faults.splitlines() if 'window worker fault event=open ' in line]
    time.sleep(.35)
    failing = session.snap('fault-visible')
    fault_profile = profile(session, 'stop')
    evidence.save(session.out / 'fault-profile.json', fault_profile)
    require(len(budget_faults) == 1 and 'prior=0 ' in budget_faults[0],
            ('expected an Open budget fault before any worker raster', budget_faults))
    require(frames(fault_profile, 'shader') == 0 and frames(fault_profile, 'cloth') == 0,
            ('faulting Open painted or used native Cloth', fault_profile))
    require(not ImageChops.difference(failing, flat).getbbox(),
            'faulting window did not return to ordinary visible presentation')
    session.close(IDENT)
    evidence.until(lambda: not ImageChops.difference(session.snap('fault-erased'), background).getbbox(), session.hypr)

    # The same guest takes the ordinary path at 2 seconds. It must acquire and
    # draw in the same compositor and worker pool after the failed instance.
    select(session, True, 2000)
    profile(session, 'start')
    session.open(IDENT, image=True)
    evidence.until(lambda: frames(profile(session, 'report'), 'shader') > 2, session.hypr)
    healthy = profile(session, 'stop')
    evidence.save(session.out / 'healthy-profile.json', healthy)
    require(frames(healthy, 'cloth') == 0, 'healthy Open used native Cloth')
    trace_after = fault_lines()
    require(trace_after.count('window worker fault event=open ') == 1, 'healthy worker also faulted')
    require('using native fallback' not in trace_after, 'native fallback diagnostic')
    session.close(IDENT)
    evidence.until(lambda: not ImageChops.difference(session.snap('healthy-erased'), background).getbbox(), session.hypr)
    return dict(fault=budget_faults[0], fault_shader_frames=frames(fault_profile, 'shader'),
                fault_native_cloth_frames=frames(fault_profile, 'cloth'),
                ordinary_visible=True, healthy_shader_frames=frames(healthy, 'shader'),
                selector='default Cloth Open', budget_reason='Host call budget exceeded')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--runtime-root', type=Path, default=Path('/tmp'))
    parser.add_argument('--fixture', type=Path, required=True, help='built private test package')
    parser.add_argument('--bundled-transition', type=Path, required=True,
                        help='compiled-in bundled directory, privately overlaid with fixture')
    args = parser.parse_args()
    fixture = args.fixture.resolve(strict=True)
    bundle = args.bundled_transition.resolve(strict=True)
    hashes = {}
    for name in ('effect.json', 'simulation.wasm', 'cloth.vert', 'cloth.frag'):
        hashes[name] = digest(fixture / name)
        require(digest(bundle / name) == hashes[name], ('private bundled fixture mismatch', name))
    os.environ['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
    result = evidence.session_run(args.output.resolve(), args.plugin.resolve(strict=True),
                                  args.render_node.resolve(strict=True), 'native', verify,
                                  runtime_root=args.runtime_root.resolve(strict=True))
    result['fixture_sha256'] = hashes
    evidence.save(args.output / 'observations.json', result)
    print('Cloth fault evidence written to', args.output)


if __name__ == '__main__':
    main()
