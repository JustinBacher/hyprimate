#!/usr/bin/env python3
"""Measure scalar/optimized Swarm in real private compositor workloads.

Seeds and phases are not matched here. CPU-only deterministic probes are the
numerical oracle; this records route ownership, frame/calling-thread timings,
real output images, and concurrent independently addressed clients.
"""
import argparse
import hashlib
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_close_evidence import profile, require
from swarm_open_evidence import SWARM_OPTIONS, stable_wallpaper

SIZE = (400, 260)
ORIGINS = ((100, 120), (700, 520))
OFFSETS = ((70, 20), (-45, 40), (50, -25), (-30, -15))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def disable(session):
    configure(session, 'workspace={enabled=false},window={enabled=false}')


def select(session, package, count):
    options = dict(SWARM_OPTIONS, count=count)
    parameters = json.dumps(json.dumps(options))
    native = 'sprite="spider",' + ','.join(
        ('agility' if key == 'responsiveness' else key) + '=' + str(value)
        for key, value in options.items())
    # Set the population and its parameter bank before creating clients. Enabling
    # a default-250 owner and then overriding count can retain that population.
    configure(session, 'workspace={enabled=false},window={enabled=true,style="swarm",'
              f'options={{swarm={{{native}}}}},movement={{enabled=false}},'
              'open={enabled=false,effect=""},close={enabled=false,effect=""},'
              f'move={{effect={json.dumps(str(package))},effect_duration=12000,'
              f'effect_parameters={parameters}}},resize={{effect=""}}' + '}')


def lookup(session, ident):
    return session.lookup(ident)


def cleanup(session, identifiers, background, name):
    disable(session)
    for ident in identifiers:
        session.send('close', ident)
    evidence.until(lambda: not any(lookup(session, ident) for ident in identifiers), session.scene)
    evidence.until(lambda: ImageChops.difference(session.snap(name), background).getbbox() is None,
                   session.hypr)


def run(session, package, args):
    session.hc('eval', 'hl.monitor({output=' + json.dumps(session.output) +
               ',mode="1280x960@60",position="0x0",scale=1});'
               'hl.animation({leaf="windowsIn",enabled=false});'
               'hl.animation({leaf="windowsMove",enabled=false});'
               'hl.animation({leaf="fade",enabled=false});'
               'hl.config({decoration={blur={enabled=false}}})')
    evidence.until(lambda: (m := session.monitor()) and
                   (m['width'], m['height'], m['scale']) == (1280, 960, 1), session.hypr)
    disable(session)
    background = stable_wallpaper(session)
    cases = []
    for count in args.counts:
        for concurrent in args.windows:
            for repetition in range(args.repetitions):
                name = f'n{count}-w{concurrent}-r{repetition}'
                identifiers = [f'swarm-math-{name}-{index}' for index in range(concurrent)]
                clients = []
                select(session, package, count)
                for index, ident in enumerate(identifiers):
                    session.send('open', ident, width=SIZE[0], height=SIZE[1],
                                 construction='light' if index == 0 else 'dark', image=True)
                    client = evidence.until(lambda ident=ident: lookup(session, ident), session.scene)
                    session.move(client, *ORIGINS[index])
                    clients.append(client)
                evidence.until(lambda: all(
                    (client := lookup(session, ident)) and tuple(client['at']) == ORIGINS[index]
                    and tuple(client['size']) == SIZE for index, ident in enumerate(identifiers)), session.hypr)
                require(len({c['address'] for c in clients}) == concurrent, 'client addresses are not independent')
                session.hc('eval', 'hl.config({plugin={hyprimate={window={movement={enabled=true}}}}})')
                log_offset = session.instance_log.stat().st_size
                profile(session, 'start')
                trace = []
                started = time.monotonic()
                for step in range(args.steps):
                    dx, dy = OFFSETS[step % len(OFFSETS)]
                    commands = []
                    targets = []
                    for index, client in enumerate(clients):
                        x, y = ORIGINS[index]
                        target = (x + dx, y + dy)
                        targets.append(target)
                        selector = json.dumps('address:' + client['address'])
                        commands.append('assert(hl.dispatch(hl.dsp.window.move({'
                                        f'x={target[0]},y={target[1]},relative=false,window={selector}'
                                        '})).ok)')
                    before = time.monotonic_ns()
                    session.hc('eval', ';'.join(commands))
                    trace.append(dict(step=step, targets=targets, request_ns=before,
                                      return_ns=time.monotonic_ns()))
                    deadline = started + (step + 1) * args.interval
                    time.sleep(max(0, deadline - time.monotonic()))
                elapsed = time.monotonic() - started
                report = profile(session, 'stop')
                image = session.snap(name + '-active')
                require(ImageChops.difference(image, background).getbbox() is not None,
                        (name, 'live output contains no clients'))
                with session.instance_log.open(errors='replace') as stream:
                    stream.seek(log_offset)
                    fallbacks = [line.rstrip() for line in stream if 'using native fallback' in line]
                rows = [row for row in report.get('styles', [])
                        if row['domain'] == 'window' and row.get('drawn_frames', 0)]
                require(rows and all(row['style'] == 'shader' for row in rows),
                        (name, 'unexpected or absent rendering route', rows))
                require(not fallbacks, (name, 'WASM fallback', fallbacks))
                case = dict(name=name, count=count, concurrent=concurrent, repetition=repetition,
                            clients=[dict(address=c['address'], pid=c['pid']) for c in clients],
                            trace=trace, elapsed_seconds=elapsed, profile=report, fallback_lines=fallbacks)
                cases.append(case)
                evidence.save(session.out / (name + '.json'), case)
                cleanup(session, identifiers, background, name + '-erased')
    result = dict(cases=cases, monitor=session.monitor(), package_sha256=digest(package),
                  wasm_sha256=digest(package.parent / 'simulation.wasm'),
                  scope='Real private output; independent production seeds, not phase-matched parity.',
                  notes=['Thread CPU scope percentiles are not whole-frame execution times.',
                         'Output draw/presentation intervals are output-wide, shared by concurrent clients.',
                         'Each motion request addresses all clients in one compositor dispatch.',
                         'RSS is whole-compositor correlation, not an animation-owned allocation count.'])
    evidence.save(session.out / 'measurements.json', result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--baseline-plugin', type=Path, required=True)
    parser.add_argument('--candidate-plugin', type=Path, required=True)
    parser.add_argument('--baseline-package', type=Path, required=True)
    parser.add_argument('--candidate-package', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, required=True)
    parser.add_argument('--counts', type=int, nargs='+', default=[1, 17, 250, 400])
    parser.add_argument('--windows', type=int, nargs='+', choices=[1, 2], default=[1, 2])
    parser.add_argument('--repetitions', type=int, default=3)
    parser.add_argument('--steps', type=int, default=12)
    parser.add_argument('--interval', type=float, default=.08)
    args = parser.parse_args()
    if (any(count < 1 or count > 400 for count in args.counts) or args.repetitions < 1
            or args.steps < 4 or not 0 < args.interval <= .25):
        parser.error('counts must be 1..400, repetitions positive, steps >=4, interval in (0,.25]')
    args.output = args.output.resolve()
    results = {}
    for label in ('baseline', 'candidate'):
        plugin = getattr(args, label + '_plugin').resolve(strict=True)
        package = getattr(args, label + '_package').resolve(strict=True)
        results[label] = evidence.session_run(args.output / label, plugin,
                                              args.render_node.resolve(strict=True), 'auto',
                                              lambda session, package=package: run(session, package, args))
        results[label]['plugin_sha256'] = digest(plugin)
    evidence.save(args.output / 'comparison.json', results)
    print(f'Swarm live measurements written to {args.output}')


if __name__ == '__main__':
    main()
