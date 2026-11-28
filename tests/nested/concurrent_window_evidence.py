#!/usr/bin/env python3
"""Exercise two private clients through mapped Move and interrupted Close.

Run one style/mode/scale per disposable KWin/Hyprland session. The profile is
aggregate, not a window receipt. A private marker-enabled plugin can additionally
identify worker handles; native and synchronous package paths have no such
receipt. No screenshot or command targets the user's compositor.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

from PIL import ImageChops

import compute_evidence as evidence
import construction_evidence as construction
from cube_package_evidence import configure, difference
from smoke_native_evidence import smoke_settings
from swarm_close_evidence import configure_events, count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

HERE = Path(__file__).resolve().parent
MARKER = re.compile(r'window worker marker id=(\d+) event=(\w+) serial=(\d+) '
                    r'tick=(\d+) monitor=(\d+) handle=(\d+):(\d+) revision=(\d+) mono_ns=(\d+)')
HANDOFF = re.compile(r'window worker handoff event=(\w+) serial=(\d+) mono_ns=(\d+)')
IDS = ('concurrent-a', 'concurrent-b')
START = ((45, 90), (565, 430))
END = ((125, 130), (625, 460))
SIZE = (320, 220)


def send(process, op, ident, **options):
    process.stdin.write((json.dumps(dict(op=op, id=ident, **options)) + '\n').encode())
    process.stdin.flush()


def lookup(session, process, ident):
    return next((c for c in json.loads(session.hc('-j', 'clients'))
                 if c['mapped'] and c['pid'] == process.pid and c['title'] == 'PaperEvidence-' + ident), None)


def select(session, style, mode, paper_move, paper_close, smoke, swarm, enabled):
    package = mode == 'package'
    if not enabled:
        configure(session, 'workspace={enabled=false},window={enabled=true,style="' + style + '",'
                  'open={enabled=false},close={enabled=false},movement={enabled=false},'
                  'move={effect=""},resize={effect=""}}')
    elif style == 'swarm':
        configure_events(session, swarm if package else None, 'move')
    elif style == 'smoke':
        settings = smoke_settings(smoke if package else None)
        configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",' + settings + '}')
        session.hc('eval', 'hl.config({plugin={hyprimate={window={open={enabled=false}}}}})')
    else:
        move = json.dumps(str(paper_move) if package else '')
        close = json.dumps(str(paper_close) if package else '')
        params = json.dumps(json.dumps({'duration_ms': 1400}))
        configure(session, 'workspace={enabled=false},window={enabled=true,style="paper",'
                  'open={enabled=false},movement={enabled=true},'
                  f'close={{enabled=true,effect={close},effect_duration=1400,effect_parameters={params},'
                  'options={paper={duration=1400}}},'
                  f'move={{effect={move},effect_duration=12000}},resize={{effect=""}}}}')
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false}); '
               'hl.config({decoration={blur={enabled=false}}})')


def markers(session):
    text = (session.out / 'hyprland.log').read_text(errors='replace')
    return [dict(id=int(m[1]), event=m[2], serial=int(m[3]), tick=int(m[4]),
                 monitor=int(m[5]), handle=[int(m[6]), int(m[7])],
                 revision=int(m[8]), mono_ns=int(m[9])) for m in MARKER.finditer(text)]


def exact(left, right):
    delta = ImageChops.difference(left, right)
    # The optional private receipt tag occupies this output rectangle.
    delta.paste((0, 0, 0), (4, 4, 44, 28))
    return delta.getbbox() is None


def log_since(session, offset):
    with session.instance_log.open(errors='replace') as stream:
        stream.seek(offset)
        return [line.rstrip() for line in stream if 'using native fallback' in line]


def route_count(report, style, operations):
    return sum(count_frames(report, op, style) for op in operations)


def wait_draw_or_denial(session, route, operations, previous, offset):
    def accepted():
        report = profile(session, 'report')
        count = route_count(report, route, operations)
        denial = log_since(session, offset)
        if count > previous or denial:
            return dict(count=count, fallback=denial, report=report)
        return None
    return evidence.until(accepted, session.hypr)


def run(session, args):
    session.hc('eval', 'hl.monitor({output=' + json.dumps(session.output) +
               f',mode="1280x960@60",position="0x0",scale={args.scale}}})')
    monitor = evidence.until(lambda: (m := session.monitor()) and abs(m['scale'] - args.scale) < .001 and m,
                             session.hypr)
    select(session, args.style, args.mode, args.paper_move, args.paper_close, args.smoke, args.swarm, False)
    background = stable_wallpaper(session)
    second = session.start(session.out / 'second-client.log', [sys.executable, HERE / 'paper_scene.py'],
                           stdin=subprocess.PIPE)
    evidence.until(lambda: '"ready": true' in (session.out / 'second-client.log').read_text(), second)
    processes = (session.scene, second)
    clients = []
    for index, (process, ident) in enumerate(zip(processes, IDS)):
        send(process, 'open', ident, width=SIZE[0], height=SIZE[1],
             construction='light' if index == 0 else 'dark')
        client = evidence.until(lambda: lookup(session, process, ident), process)
        session.move(client, *START[index])
        client = evidence.until(lambda: (c := lookup(session, process, ident)) and
                                tuple(c['at']) == START[index] and tuple(c['size']) == SIZE and c, session.hypr)
        clients.append(client)
    require(clients[0]['pid'] != clients[1]['pid'] and clients[0]['address'] != clients[1]['address'],
            ('clients are not independent', clients))
    def controls_ready():
        image = session.snap('both-flat')
        for x, y in START:
            box = (round(x * args.scale), round(y * args.scale),
                   round((x + SIZE[0]) * args.scale), round((y + SIZE[1]) * args.scale))
            if difference(image.crop(box), background.crop(box)) < 2:
                return None
        return image
    evidence.until(controls_ready, session.hypr)
    select(session, args.style, args.mode, args.paper_move, args.paper_close, args.smoke, args.swarm, True)
    route = 'shader' if args.mode == 'package' else args.style
    other = args.style if args.mode == 'package' else 'shader'
    log_offset = session.instance_log.stat().st_size
    session.hc('hyprimate:profile', 'start')
    result = dict(style=args.style, mode=args.mode, requested_scale=args.scale, monitor=monitor,
                  route=route, clients=[dict(pid=c['pid'], address=c['address'], at=c['at'], size=c['size'])
                                        for c in clients], moves=[], closes=[],
                  qualification='incomplete', limitations=[
                      'Profile counters are route/operation aggregates, not per-window receipts.',
                      'Pixel witnesses are not exact committed-pose or phase-locked equivalence proofs.',
                      'Receipt markers, when present, apply only to worker-rendered package poses.',
                      'One marker is emitted per output frame; concurrent draws can suppress another handle. '
                      'A nonmatching last observed marker does not prove a wrong selected handoff.'])
    evidence.save(session.out / 'progress.json', result)
    worker_handles = []
    for index, (process, ident, client) in enumerate(zip(processes, IDS, clients)):
        before = route_count(profile(session, 'report'), route, ('move', 'shared'))
        action_log_offset = session.instance_log.stat().st_size
        started = time.monotonic_ns()
        # Dispatch a real translation to the addressed mapped window.
        session.move(client, *END[index])
        current = evidence.until(lambda: (c := lookup(session, process, ident)) and
                                 tuple(c['at']) == END[index] and c, session.hypr)
        outcome = wait_draw_or_denial(session, route, ('move', 'shared'), before, action_log_offset)
        if args.worker_receipts:
            require(not outcome['fallback'], (ident, 'worker denied before identity receipt', outcome['fallback']))
        if args.worker_receipts and not outcome['fallback']:
            receipt = evidence.until(lambda: next((m for m in markers(session)
                if m['event'] == 'move' and m['mono_ns'] >= started and
                m['handle'] not in worker_handles), None), session.hypr)
            worker_handles.append(receipt['handle'])
        image = session.snap(f'move-{index + 1}')
        x, y = END[index]
        box = (round(x * args.scale), round(y * args.scale),
               round((x + SIZE[0]) * args.scale), round((y + SIZE[1]) * args.scale))
        crop_difference = difference(image.crop(box), background.crop(box))
        require(crop_difference > 1, (ident, 'no visible mapped-window crop', crop_difference))
        receipts = [m for m in markers(session) if m['event'] == 'move' and m['mono_ns'] >= started]
        result['moves'].append(dict(client=ident, request_ns=started, geometry=current['at'],
                                    profile_before=before, profile_after=outcome['count'],
                                    crop_difference_from_wallpaper=crop_difference,
                                    fallbacks=outcome['fallback'], worker_receipts=receipts))
        evidence.save(session.out / f'move-{index + 1}-profile.json', outcome['report'])
        evidence.save(session.out / 'progress.json', result)
    for index, (process, ident) in enumerate(zip(processes, IDS)):
        before = route_count(profile(session, 'report'), route, ('close',))
        action_log_offset = session.instance_log.stat().st_size
        started = time.monotonic_ns()
        send(process, 'close', ident)
        evidence.until(lambda: not lookup(session, process, ident), process)
        survivor = lookup(session, processes[1], IDS[1]) if index == 0 else None
        if index == 0:
            require(survivor and survivor['address'] == clients[1]['address'], 'other client lost after first Close')
        outcome = wait_draw_or_denial(session, route, ('close',), before, action_log_offset)
        image = session.snap(f'close-{index + 1}')
        remaining_delta = None
        if survivor:
            x, y = survivor['at']
            box = (round(x * args.scale), round(y * args.scale),
                   round((x + SIZE[0]) * args.scale), round((y + SIZE[1]) * args.scale))
            remaining_delta = difference(image.crop(box), background.crop(box))
            require(remaining_delta > 1, ('survivor not visible after first Close', remaining_delta))
        receipts = [m for m in markers(session) if m['event'] == 'close' and m['mono_ns'] >= started]
        result['closes'].append(dict(client=ident, request_ns=started, profile_before=before,
                                     profile_after=outcome['count'], fallbacks=outcome['fallback'],
                                     survivor_address=survivor['address'] if survivor else None,
                                     survivor_crop_difference=remaining_delta, worker_receipts=receipts))
        evidence.save(session.out / f'close-{index + 1}-profile.json', outcome['report'])
        evidence.save(session.out / 'progress.json', result)
        if index == 0 and args.overlap_close:
            result['survivor_after_first_close'] = evidence.until(
                lambda: next((m for m in markers(session) if m['event'] == 'move' and
                              m['handle'] == worker_handles[1] and m['mono_ns'] >= started), None),
                session.hypr)
            evidence.save(session.out / 'progress.json', result)
        if index == 0 and not args.overlap_close:
            # A's source interior is disjoint from B. This is a local erasure
            # witness, not a claim that A's whole effect has vanished.
            x, y = END[0]
            box = (round((x + 30) * args.scale), round((y + 30) * args.scale),
                   round((x + SIZE[0] - 30) * args.scale), round((y + SIZE[1] - 30) * args.scale))
            evidence.until(lambda: not ImageChops.difference(
                session.snap('first-source-erased').crop(box), background.crop(box)).getbbox(), session.hypr)
            require(lookup(session, processes[1], IDS[1]) is not None,
                    'second client disappeared while first source erased')
            result['first_source_interior_exactly_erased'] = True
            # Re-arm B and require a fresh route observation before interrupting it.
            before_move = route_count(profile(session, 'report'), route, ('move', 'shared'))
            move_log_offset = session.instance_log.stat().st_size
            rearm_ns = time.monotonic_ns()
            rearm_target = (END[1][0] - 35, END[1][1] - 20)
            session.move(clients[1], *rearm_target)
            evidence.until(lambda: (c := lookup(session, processes[1], IDS[1])) and
                           tuple(c['at']) == rearm_target, session.hypr)
            rearm = wait_draw_or_denial(session, route, ('move', 'shared'), before_move, move_log_offset)
            rearm_receipt = None
            if args.worker_receipts and not rearm['fallback']:
                # A new animation can reuse an index with a new generation; B
                # is now the only mapped client, so the new receipt is its own.
                rearm_receipt = evidence.until(lambda: next((m for m in markers(session)
                    if m['event'] == 'move' and m['mono_ns'] >= rearm_ns), None), session.hypr)
            result['survivor_rearm'] = dict(request_ns=rearm_ns, target=rearm_target,
                                            profile_before=before_move, profile_after=rearm['count'],
                                            fallbacks=rearm['fallback'], worker_receipt=rearm_receipt)
            evidence.save(session.out / 'survivor-rearm-profile.json', rearm['report'])
            evidence.save(session.out / 'progress.json', result)
    # Close draws must be observed before accepting the final matching wallpaper.
    evidence.until(lambda: exact(session.snap('terminal'), background), session.hypr)
    report = profile(session, 'stop')
    evidence.save(session.out / 'profile.json', report)
    result['terminal_wallpaper_exact_outside_marker'] = True
    result['fallback_lines'] = log_since(session, log_offset)
    result['other_route_draws'] = route_count(report, other, ('move', 'shared', 'close'))
    text = (session.out / 'hyprland.log').read_text(errors='replace')
    result['handoffs'] = [dict(event=m[1], serial=int(m[2]), mono_ns=int(m[3])) for m in HANDOFF.finditer(text)]
    if args.worker_receipts:
        draws = markers(session)
        result['worker_handles_by_client'] = dict(zip(IDS, worker_handles))
        result['worker_receipts'] = draws
        comparisons = []
        for index, close in enumerate(result['closes']):
            next_request = (result['closes'][index + 1]['request_ns']
                            if index + 1 < len(result['closes']) else time.monotonic_ns())
            handoff = next((h for h in result['handoffs'] if h['event'] == 'move' and
                            close['request_ns'] <= h['mono_ns'] < next_request), None)
            expected_handle = (worker_handles[index] if index == 0 or args.overlap_close else
                               (result['survivor_rearm']['worker_receipt'] or {}).get('handle'))
            preceding = [m for m in draws if handoff and m['event'] == 'move' and
                         m['handle'] == expected_handle and m['mono_ns'] <= handoff['mono_ns']]
            last = preceding[-1] if preceding else None
            comparisons.append(dict(client=IDS[index], selected=handoff, last_confirmed_move=last,
                                    serial_matches=bool(handoff and last and handoff['serial'] and
                                                        handoff['serial'] == last['serial'])))
        result['worker_handoff_comparisons'] = comparisons
        first_request = result['closes'][0]['request_ns']
        rearm_request = (result['closes'][1]['request_ns'] if args.overlap_close else
                         result['survivor_rearm']['request_ns'])
        result['survivor_receipts_after_first_close_before_rearm'] = [
            m for m in draws if m['event'] == 'move' and m['handle'] == worker_handles[1] and
            first_request <= m['mono_ns'] < rearm_request]
        previous = [m for m in draws if m['event'] == 'move' and m['handle'] == worker_handles[1] and
                    m['mono_ns'] < first_request]
        result['survivor_last_receipt_before_first_close'] = previous[-1] if previous else None
    result['qualification'] = ('denied-or-fallback-observed' if result['fallback_lines'] else
                               'unexpected-other-route-observed' if result['other_route_draws'] else
                               'route-and-lifecycle-observed-not-exact-pose-proof')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--style', choices=('paper', 'smoke', 'swarm'), required=True)
    parser.add_argument('--mode', choices=('native', 'package'), required=True)
    parser.add_argument('--scale', type=float, choices=(1, 1.25), required=True)
    parser.add_argument('--paper-move', type=Path, required=True)
    parser.add_argument('--paper-close', type=Path, required=True)
    parser.add_argument('--smoke', type=Path, required=True)
    parser.add_argument('--swarm', type=Path, required=True)
    parser.add_argument('--worker-receipts', action='store_true',
                        help='require private marker-enabled worker receipts (Paper package at scale 1)')
    parser.add_argument('--overlap-close', action='store_true',
                        help='interrupt B while A Close is still active (requires worker receipts)')
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'))
    args = parser.parse_args()
    if args.overlap_close and not args.worker_receipts:
        parser.error('--overlap-close requires --worker-receipts')
    if args.worker_receipts and (args.style != 'paper' or args.mode != 'package' or args.scale != 1):
        parser.error('--worker-receipts requires Paper package at scale 1')
    args.plugin = args.plugin.resolve(strict=True)
    args.render_node = args.render_node.resolve(strict=True)
    require(args.render_node.is_char_device(), 'render node must be a DRM character device')
    for name in ('paper_move', 'paper_close', 'smoke', 'swarm'):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    os.environ['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
    result = evidence.session_run(args.output.resolve(), args.plugin, args.render_node, 'native',
                                  lambda session: run(session, args), runtime_root=args.runtime_root)
    result['plugin_sha256'] = construction.digest(args.plugin)
    result['manifest_sha256'] = {name: construction.digest(getattr(args, name))
                                 for name in ('paper_move', 'paper_close', 'smoke', 'swarm')}
    evidence.save(args.output / 'observations.json', result)
    print(json.dumps(dict(output=str(args.output), qualification=result['qualification'])), flush=True)


if __name__ == '__main__':
    main()
