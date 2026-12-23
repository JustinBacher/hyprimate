#!/usr/bin/env python3
"""Check Rotation reversals, including empty endpoints, in a private compositor."""
import argparse
import json
from pathlib import Path

from PIL import ImageChops, ImageStat

import compute_evidence as evidence
from cube_package_evidence import configure
from lava_cutover_evidence import start_follow
import workspace_revocation_evidence as revocation
import workspace_stack_evidence as stack

DURATION = 1200
PAIRS = ((1, 2), (2, 1), (1, 10), (10, 1))


def settings(session, enabled):
    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=' +
              str(enabled).lower() + ',style="rotation",effect="",options={rotation={' +
              f'duration={DURATION},curve="linear",gap_fill_style="still",gap_fill_blur=0,keep_overlays_static=false' +
              '}}}')


def verify(session):
    live_log = session.out / 'rotation-reversal-live.log'
    follower = start_follow(session, live_log)
    evidence.until(live_log.exists, follower)
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="windowsOut",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="workspacesIn",enabled=false}); '
               'hl.animation({leaf="workspacesOut",enabled=false})')
    cases = []
    clients = []
    for source, destination in PAIRS:
        for occupied_source, occupied_destination in ((False, False), (False, True),
                                                       (True, False), (True, True)):
            settings(session, False)
            for ident in clients:
                session.close(ident)
            clients.clear()
            for number, occupied, role in ((destination, occupied_destination, 'destination'),
                                            (source, occupied_source, 'source')):
                revocation.switch(session, number)
                if occupied:
                    ident = f'reversal-{source}-{destination}-{role}'
                    session.open(ident)
                    clients.append(ident)
            # The source is active; neither empty endpoint is made persistent.
            for number, occupied in ((source, occupied_source),
                                     (destination, occupied_destination)):
                rows = json.loads(session.hc('-j', 'workspaces'))
                row = next((row for row in rows if row['id'] == number), None)
                if row and (row['windows'] != int(occupied) or row['ispersistent']):
                    raise RuntimeError(('invalid reversal endpoint fixture', row, occupied))
            label = f'{source}-{destination}-{int(occupied_source)}-{int(occupied_destination)}'
            baseline = session.snap(label + '-native-source') if occupied_source else None
            settings(session, True)
            session.hc('hyprimate:profile', 'start')
            start = len(stack.presented(live_log))
            revocation.switch(session, destination)

            def wait_frame(predicate, since):
                def sample():
                    frames = stack.presented(live_log)[since:]
                    return next((frame for frame in reversed(frames) if predicate(frame)), None)
                return evidence.until(sample, session.hypr)

            outward = wait_frame(lambda frame: .20 < frame['progress'] < .45, start)
            pair = (outward['generation'], outward['source'], outward['destination'],
                    outward['direction'])
            expected_direction = 1 if destination > source else -1
            if outward['direction'] != expected_direction:
                raise RuntimeError(('wrong initial wheel direction', label, outward))
            start_return = len(stack.presented(live_log))
            revocation.switch(session, source)
            returned = wait_frame(lambda frame: .04 < frame['progress'] <
                                  outward['progress'] - .03, start_return)
            start_again = len(stack.presented(live_log))
            revocation.switch(session, destination)
            resumed = wait_frame(lambda frame: frame['progress'] > returned['progress'] + .05,
                                 start_again)
            start_final = len(stack.presented(live_log))
            revocation.switch(session, source)
            landed = wait_frame(lambda frame: frame['progress'] == 0, start_final)
            frames = stack.presented(live_log)[start:]
            if any((frame['generation'], frame['source'], frame['destination'],
                    frame['direction']) != pair for frame in frames):
                raise RuntimeError(('reversal replaced its captured pair or wheel direction', label,
                                    outward, returned, resumed, landed))
            # Wait for native retirement, not merely a speculative endpoint sample.
            evidence.until(lambda: 'workspace landed ' in live_log.read_text(
                errors='replace').split('workspace request ')[-1], session.hypr)
            active = json.loads(session.hc('-j', 'activeworkspace'))
            if active['id'] != source:
                raise RuntimeError(('reversal landed on the wrong workspace', label, active))
            if baseline is not None:
                final = session.snap(label + '-reversed-source')
                error = sum(ImageStat.Stat(ImageChops.difference(baseline, final)).mean[:3]) / 3
                if error > 1:
                    raise RuntimeError(('reversal did not restore the native source pixels', label,
                                        error))
            if not occupied_destination:
                evidence.until(lambda: all(row['id'] != destination for row in
                                           json.loads(session.hc('-j', 'workspaces'))), session.hypr)
            session.hc('hyprimate:profile', 'stop')
            cases.append(dict(source=source, destination=destination,
                              occupied_source=occupied_source,
                              occupied_destination=occupied_destination,
                              outward=outward, returned=returned, resumed=resumed, landed=landed))
    return {'cases': cases}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=lambda path: Path(path).resolve(strict=True))
    parser.add_argument('--render-node', type=Path)
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        parser.error('evidence directory already exists')
    result = evidence.session_run(output, args.plugin, evidence.resolve_render_node(args.render_node),
                                  'native', verify, compute=False)
    evidence.save(output / 'observations.json', result)
    print(f'Rotation reversal: {len(result["cases"])} direction/occupancy cases passed')


if __name__ == '__main__':
    main()
