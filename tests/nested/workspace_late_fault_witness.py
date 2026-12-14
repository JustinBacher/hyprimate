#!/usr/bin/env python3
"""Witness an independent workspace guest trapping after visible package frames.

Polls isolated grim captures through the faulting and healthy turns. A black or
cleared capture during either transition fails the witness, and each turn must
settle on its contrasting ordinary endpoint. Sampling can miss a presentation
between captures, so the sample count and cadence are reported.

This exercises stock terminal settlement, not resumption of Hyprland's original
motion, exact presentation receipts, capture exclusion, or a GPU reset.
"""
import argparse
import json
from pathlib import Path
import subprocess
import time

from PIL import ImageChops, ImageStat

import compute_evidence as evidence
import smoke_gpu_session as gpu

ROOT = Path(__file__).resolve().parents[2]
CLEARED_COVERAGE = 0.99


def difference(left, right):
    return sum(ImageStat.Stat(ImageChops.difference(left, right)).mean) / 3


def black_coverage(image):
    """Fraction of pixels with every RGB channel <= 3."""
    red, green, blue = image.convert('RGB').split()
    brightest = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    histogram = brightest.histogram()
    return sum(histogram[:4]) / (image.width * image.height)


def cleared(image):
    return black_coverage(image) >= CLEARED_COVERAGE


def configure(session, settings):
    session.hc('eval', 'hl.config({plugin={hyprimate={' + settings + '}}})')
    errors = session.hc('configerrors')
    if errors.strip():
        raise RuntimeError(('private configuration errors', errors))
    session.hc('dismissnotify', '-1')


def fixture(out):
    out.mkdir()
    (out / 'simulation.c').write_text('''
#include "hyprimate_wasm_v1.h"
static unsigned calls;
int32_t step(void) HYPRIMATE_ENTRY("step");
int32_t step(void) {
    if (++calls == 60) __builtin_trap();
    return 0;
}
''')
    subprocess.run([evidence.wasm_tool('clang'), '--target=wasm32', '-O2', '-ffreestanding', '-I',
                    str(ROOT / 'sdk/include'), '-c', str(out / 'simulation.c'),
                    '-o', str(out / 'simulation.o')], check=True)
    subprocess.run([evidence.wasm_tool('wasm-ld'), '--no-entry', '--export-memory', str(out / 'simulation.o'),
                    '-o', str(out / 'simulation.wasm')], check=True)
    (out / 'marker.frag').write_text(
        'layout(location = 0) out vec4 color;\n'
        'void main() { color = mix(vec4(1.0, 0.0, 1.0, 1.0), '
        'texelFetch(inputView, ivec2(0), 0), 0.02); }\n')
    render = {'name': 'marker', 'phase': 'render', 'fragment': 'marker.frag',
              'inputs': {'inputView': 'workspace.source.composite'},
              'outputs': ['output'], 'clear': False}
    base = {'version': 2, 'events': ['workspace'],
            'workspace_capture': {'profile': 'composite'}}
    fault = out / 'fault.json'
    fault.write_text(json.dumps({**base, 'wasm': {'path': 'simulation.wasm', 'abi': 1},
                                 'passes': [{'name': 'step', 'phase': 'update', 'cpu': 'step'}, render]}))
    healthy = out / 'healthy.json'
    healthy.write_text(json.dumps({**base, 'passes': [render]}))
    return fault, healthy


def verify(session, fault, healthy):
    def switch(number):
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
        evidence.until(lambda: json.loads(session.hc('-j', 'activeworkspace'))['id'] == number,
                       session.hypr)

    def select(path):
        configure(session, 'workspace={enabled=true,style="rotation",options={rotation={'
                  'duration=4000,curve="linear",keep_overlays_static=false}},effect=' +
                  json.dumps(str(path)) + ',effect_duration=4000}')
        options = {key: json.loads(session.hc('getoption', '-j', 'plugin:hyprimate:workspace:' + key))
                   for key in ('enabled', 'effect', 'effect_duration')}
        if not options['enabled'].get('bool', options['enabled'].get('int')) or \
                options['effect'].get('str') != str(path) or \
                (options['effect_duration'].get('int', options['effect_duration'].get('float')) or 0) <= 0:
            raise RuntimeError(('workspace admission options are not active', options))
        evidence.save(session.out / (path.stem + '-admission-options.json'), options)
        (session.out / (path.stem + '-animations.json')).write_text(session.hc('-j', 'animations'))

    def marker(image):
        rgb = ImageStat.Stat(image.convert('RGB')).mean
        return rgb[0] > 230 and rgb[1] < 25 and rgb[2] > 230

    def observe(label, endpoint, trapped=None):
        """Poll captures until the endpoint settles on two consecutive samples."""
        deadline = time.monotonic() + 30
        samples = marker_samples = post_trap_samples = 0
        trap_log = settled = None
        settled_streak = 0
        stamps = []
        while time.monotonic() < deadline and session.hypr.poll() is None:
            frame = session.snap(f'{label}-{samples:03d}')
            samples += 1
            stamps.append(time.monotonic())
            if cleared(frame):
                raise RuntimeError(('black/cleared frame captured during transition', label,
                                    samples - 1, black_coverage(frame), frame.getextrema()))
            if trapped is not None and trap_log is None:
                trap_log = trapped()
            if trap_log is not None:
                post_trap_samples += 1
            is_marker = marker(frame)
            marker_samples += int(is_marker)
            if not is_marker and marker_samples and (trapped is None or trap_log is not None) and \
                    difference(frame, endpoint) <= 2:
                settled_streak += 1
                settled = frame
                if settled_streak >= 2:
                    break
            else:
                settled_streak = 0
        intervals = sorted(later - earlier for earlier, later in zip(stamps, stamps[1:]))
        return {'samples': samples, 'marker_samples': marker_samples,
                'post_trap_samples': post_trap_samples,
                'trap_log': trap_log, 'settled': settled,
                'sample_interval_s': {'min': intervals[0] if intervals else None,
                                      'median': intervals[len(intervals) // 2] if intervals else None}}

    configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
    session.hc('eval', 'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"}); '
               'hl.animation({leaf="workspacesOut",enabled=true,speed=14,bezier="default"})')
    switch(2)
    session.move(session.open('late-fault-destination'), 690, 510)
    time.sleep(1.7)
    destination = session.snap('destination')
    switch(1)
    session.move(session.open('late-fault-source'), 108, 117)
    time.sleep(1.7)
    source = session.snap('source')
    endpoint_difference = difference(source, destination)
    source_black_coverage = black_coverage(source)
    destination_black_coverage = black_coverage(destination)
    if endpoint_difference < 10 or source_black_coverage >= CLEARED_COVERAGE or \
            destination_black_coverage >= CLEARED_COVERAGE:
        raise RuntimeError(('workspace endpoint controls are not distinguishable non-black content',
                            endpoint_difference, source_black_coverage, destination_black_coverage))

    select(fault)
    rolling_before = session.hc('rollinglog')
    if 'workspace shader declined' in rolling_before and 'wasm trap' in rolling_before.lower():
        raise RuntimeError('fault diagnostic already present before selected turn')

    def trapped():
        tail = session.hc('rollinglog')
        return tail if tail != rolling_before and 'workspace shader declined' in tail and \
            'wasm trap' in tail.lower() else None

    session.hc('hyprimate:profile', 'start')
    switch(2)
    fault_observed = observe('fault-transition', destination, trapped)
    if fault_observed['trap_log'] is None:
        raise RuntimeError(('late-fault diagnostic never appeared', fault_observed))
    if fault_observed['settled'] is None:
        raise RuntimeError(('late fault did not settle to ordinary destination', fault_observed))
    log = fault_observed.pop('trap_log')
    fault_observed.pop('settled')
    settled = session.snap('fault-settled')
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'fault-profile.json', report)
    draws = {row['style']: row['drawn_frames'] for row in report['styles']
             if row['domain'] == 'workspace'}
    error = difference(settled, destination)
    if draws.get('shader', 0) == 0 or fault_observed['marker_samples'] == 0 or marker(settled) or \
            cleared(settled) or error > 2 or difference(settled, source) < endpoint_difference / 2:
        raise RuntimeError(('late fault did not settle to ordinary destination', draws, error,
                            fault_observed))

    select(healthy)
    session.hc('hyprimate:profile', 'start')
    switch(1)
    healthy_observed = observe('healthy-transition', source)
    if healthy_observed['settled'] is None:
        raise RuntimeError(('healthy replacement did not settle to ordinary source', healthy_observed))
    healthy_observed.pop('settled')
    recovered = session.snap('healthy-settled')
    profile = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'healthy-profile.json', profile)
    healthy_draws = sum(row['drawn_frames'] for row in profile['styles']
                        if row['domain'] == 'workspace' and row['style'] == 'shader')
    recovered_error = difference(recovered, source)
    if not healthy_draws or healthy_observed['marker_samples'] == 0 or marker(recovered) or \
            cleared(recovered) or recovered_error > 2 or \
            difference(recovered, destination) < endpoint_difference / 2:
        raise RuntimeError(('healthy replacement did not present and settle', healthy_draws,
                            recovered_error, healthy_observed))
    return {'endpoint_difference': endpoint_difference,
            'source_black_coverage': source_black_coverage,
            'destination_black_coverage': destination_black_coverage,
            'fault_draws': draws, 'fault_transition': fault_observed,
            'fault_settled_error': error, 'fault_settled_vs_source': difference(settled, source),
            'fault_settled_black_coverage': black_coverage(settled),
            'fault_diagnostic': log[-4000:], 'healthy_draws': healthy_draws,
            'healthy_transition': healthy_observed,
            'healthy_settled_error': recovered_error,
            'healthy_settled_vs_destination': difference(recovered, destination),
            'healthy_settled_black_coverage': black_coverage(recovered),
            'scope': 'Sampled isolated grim captures through a post-admission guest trap during '
                     'privately staged authored presentation, terminal ordinary destination '
                     'settlement with no captured black/cleared frame during the transition, '
                     'and a subsequent healthy package turn in the same session; not every '
                     'presented frame, original-motion resumption, exact scene receipt or '
                     'capture exclusion.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--gpu-private-libs', type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    fault, healthy = fixture(out / 'fixture')
    plugin = args.plugin.resolve(strict=True)
    result = gpu.session_run(out / 'session', plugin,
                             lambda session: verify(session, fault, healthy),
                             private_lib=args.gpu_private_libs, child_env={})
    evidence.save(out / 'observations.json', result)
    print('Workspace late-fault witness written to', out)


if __name__ == '__main__':
    main()
