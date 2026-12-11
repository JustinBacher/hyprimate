#!/usr/bin/env python3
"""Bounded Construction package-blur witness in a private KWin -> Hyprland session.

Construction is package-only since 737bdea (``bundled:wasm-construction/
effect-unified``); there is no native lifecycle/resource trace to parse. This
runner instead uses current package receipts:

- per-stage ``hyprimate:profile`` shader draws for Open/Move/Resize/Close
  (no other window style, no fallback/fault log lines in the stage segment),
- paired mapped-blur callbacks (``[hyprimate] mapped-blur phase=...`` via
  ``mapped_package_blur_evidence.paired_receipts`` with the trace enabled),
- ordinary-presentation endpoints: settled package frames compared
  pixel-exactly with window effects disabled at the read-back geometry, and
  exact background erase after Close.

Stability note: the specimen is floating and dark. Floating Resize recenters
the window in Hyprland, so the previous pointer-drag top-left anchor (and its
exact-box assertion) interrupted this fixture. Move/Resize here use addressed
dispatch steps and assert the read-back extent; the origin is recorded, not
assumed. Never connects to the host display or IPC. Screenshots and receipts
are lifecycle evidence, not a visual gate.

Prerequisite: paired mapped-blur receipts are logged only in a
HYPRIMATE_DIAGNOSTICS=ON build (AnimationTransformer mapped-blur trace is
compiled under that flag; this runner sets HYPRIMATE_MAPPED_BLUR_TRACE=1).
The current private baseline build has diagnostics OFF, so against it the
pair check fails explicitly below rather than passing on endpoints alone:
ordinary endpoints are necessary but not sufficient evidence here.

Example:
  python3 tests/nested/construction_blur_evidence.py /tmp/construction-blur-package \\
      --plugin /var/tmp/hyprimate-pkg-ship-tjpb1k3g/hyprimate.so \\
      --render-node /dev/dri/renderD130
"""
import argparse
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
from mapped_package_blur_evidence import paired_receipts

IDENT = 'construction-blur'
TILED = 'construction-blur-tiled'
SIZE = (480, 320)
DURATION_MS = 1200
OPACITY = 0.82


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def _draws(report, operation, style='shader'):
    return sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
               if row.get('domain') == 'window' and row.get('style') == style
               and row.get('operation') == operation)


def configure_blur(session):
    session.hc('eval', 'hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,'
               'rounding=22,blur={enabled=true,size=3,passes=2}}})')
    for option, expected in (('decoration:blur:enabled', True),
                             ('decoration:active_opacity', OPACITY),
                             ('decoration:inactive_opacity', OPACITY)):
        value = json.loads(session.hc('-j', 'getoption', option))
        actual = value.get('bool', value.get('int')) if isinstance(expected, bool) else value.get('float')
        require(actual is not None and abs(actual - expected) < 1e-4 if isinstance(expected, float)
                else actual == expected, ('blur setting did not stick', option, value))


def configure_package(session):
    session.hc('eval', 'hl.config({plugin={hyprimate={workspace={enabled=false},window={'
               'enabled=true,style="construction",'
               'open={enabled=true,options={construction={duration=1200}}},'
               'close={enabled=true,options={construction={duration=1200}}},'
               'movement={enabled=true,options={construction={variant="crew_carry"}}}}}}})')
    require(not session.hc('configerrors').strip(), 'package configuration errors')
    wanted = {
        'plugin:hyprimate:window:style': 'construction',
        'plugin:hyprimate:window:open:enabled': True,
        'plugin:hyprimate:window:close:enabled': True,
        'plugin:hyprimate:window:movement:enabled': True,
        'plugin:hyprimate:window:movement:options:construction:variant': 'crew_carry',
    }
    observed = {}
    for key, expected in wanted.items():
        raw = json.loads(session.hc('-j', 'getoption', key))
        actual = raw.get('str') if isinstance(expected, str) else raw.get('bool', raw.get('int'))
        require(actual == expected, ('package setting not applied', key, expected, raw))
        observed[key] = raw
    for key in ('plugin:hyprimate:window:open:options:construction:duration',
                'plugin:hyprimate:window:close:options:construction:duration'):
        raw = json.loads(session.hc('-j', 'getoption', key))
        require(raw.get('float') is not None and abs(raw['float'] - DURATION_MS) < 1e-5,
                ('duration setting not applied', key, raw))
        observed[key] = raw
    session.hc('dismissnotify', '-1')
    return observed


def verify(session):
    configure_blur(session)
    settings = configure_package(session)
    time.sleep(0.5)
    background = session.snap('background')
    duration_s = DURATION_MS / 1000.0
    stages = {}

    def stage(label, operations, action, settle, active_at=0.35):
        offset = session.instance_log.stat().st_size
        session.hc('hyprimate:profile', 'start')
        action()
        if active_at:
            time.sleep(active_at)
            session.snap(label + '-active')
        time.sleep(settle)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        evidence.save(session.out / f'{label}-profile.json', report)
        with session.instance_log.open() as stream:
            stream.seek(offset)
            segment = stream.readlines()
        fault = [line.rstrip() for line in segment
                 if 'using native fallback' in line or 'instance fault' in line]
        require(not fault, (label, 'package fallback/fault', fault))
        counts = {op: _draws(report, op) for op in ('open', 'move', 'resize', 'close', 'shared')}
        other = sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
                    if row.get('domain') == 'window' and row.get('style') != 'shader'
                    and row.get('operation') in operations)
        require(sum(counts[op] for op in operations) > 0 and other == 0,
                (label, 'missing or substituted package ownership', counts, other, report))
        stages[label] = dict(drawn_frames=counts, other_style_frames=other,
                             fault_lines=fault, profile=f'{label}-profile.json')
        return report

    def open_window(ident):
        session.send('open', ident, width=SIZE[0], height=SIZE[1], construction='dark')
        return evidence.until(lambda: session.lookup(ident), session.scene)

    def close_window(ident):
        session.send('close', ident)
        evidence.until(lambda: not session.lookup(ident), session.scene)

    def ordinary(label):
        session.hc('eval', 'hl.config({plugin={hyprimate={window={enabled=false}}}})')
        time.sleep(0.35)
        image = session.snap(label)
        configure_package(session)
        time.sleep(0.2)
        return image

    def exact(image, reference):
        return ImageChops.difference(image, reference).getbbox() is None

    def erased(label):
        require(exact(session.snap(label), background), (label, 'background not restored exactly'))
        stages[label + '-exact-background'] = True

    stage('open', ['open', 'shared'], lambda: open_window(IDENT), duration_s + 0.35)
    item = session.lookup(IDENT)
    require(item and item['size'] == list(SIZE), ('open geometry', item))
    require(session.hc('getprop', 'address:' + item['address'], 'no_screen_share') == 'false',
            'dark fixture unexpectedly capture-protected')
    require(exact(session.snap('open-settled'), ordinary('open-ordinary')),
            'open-settled differs from ordinary presentation')
    stages['open-ordinary-exact'] = True


    start_at = tuple(session.lookup(IDENT)['at'])

    def move_steps_profiled():
        for index in range(1, 9):
            session.move(session.lookup(IDENT),
                         round(start_at[0] + 150 * index / 8),
                         round(start_at[1] + 70 * index / 8))
            time.sleep(0.045)

    stage('move', ['move', 'shared'], move_steps_profiled, 1.4)
    item = session.lookup(IDENT)
    require(item and item['at'] == [start_at[0] + 150, start_at[1] + 70]
            and item['size'] == list(SIZE), ('move geometry', item, start_at))
    require(exact(session.snap('move-settled'), ordinary('move-ordinary')),
            'move-settled differs from ordinary presentation')
    stages['move-ordinary-exact'] = True

    def resize_steps():
        for index in range(1, 9):
            session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.resize({x='
                         + str(round(SIZE[0] - 64 * index / 8)) + ',y='
                         + str(round(SIZE[1] - 64 * index / 8))
                         + ',relative=false,window="address:'
                         + session.lookup(IDENT)['address'] + '"})).ok)')
            time.sleep(0.045)

    stage('resize', ['resize', 'shared'], resize_steps, 1.4)
    item = session.lookup(IDENT)
    require(item and item['size'] == [SIZE[0] - 64, SIZE[1] - 64],
            ('resize extent (floating origin read back)', item))
    stages['resize-readback'] = dict(at=item['at'], size=item['size'])
    require(exact(session.snap('resize-settled'), ordinary('resize-ordinary')),
            'resize-settled differs from ordinary presentation')
    stages['resize-ordinary-exact'] = True

    stage('close', ['close'], lambda: close_window(IDENT), duration_s + 0.4)
    erased('closed')

    # Tiled opening under the same blur/package config.
    session.hc('eval', 'hl.window_rule({name="construction-blur-tiled",'
               f'match={{title="^PaperEvidence-{TILED}$"}},float=false}})')
    stage('tiled-open', ['open', 'shared'], lambda: open_window(TILED), duration_s + 0.35)
    item = session.lookup(TILED)
    require(item and not item['floating'], ('tiled fixture stayed floating', item))
    stages['tiled-readback'] = dict(at=item['at'], size=item['size'], floating=item['floating'])
    stage('tiled-close', ['close'], lambda: close_window(TILED), duration_s + 0.4)
    erased('tiled-closed')
    session.hc('eval', 'hl.window_rule({name="construction-blur-tiled",'
               f'match={{title="^PaperEvidence-{TILED}$"}},float=true,move="96 96"}})')
    return dict(settings=settings, stages=stages, blur_enabled=True, opacity=OPACITY,
                size=list(SIZE), duration_ms=DURATION_MS)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path,
                        help='DRM render node (e.g. /dev/dri/renderD130); defaults to the compositor GPU')
    args = parser.parse_args()
    plugin = args.plugin.resolve(strict=True)
    out = args.output.resolve()
    result = evidence.session_run(
        out, plugin,
        args.render_node.resolve(strict=True) if args.render_node else None, 'native',
        verify, compute=False, child_env={'HYPRIMATE_MAPPED_BLUR_TRACE': '1'})
    # Paired mapped-blur receipts are only complete once the logger has drained.
    logs = (out / 'private-hyprland.log').read_text(errors='replace')
    require('using native fallback' not in logs, 'unexpected package fallback in final log')
    if 'mapped-blur phase=' not in logs:
        raise RuntimeError('no mapped-blur trace at all: the plugin was not built with '
                           'HYPRIMATE_DIAGNOSTICS=ON (paired prepared/matte receipts are '
                           'compiled under that flag); ordinary endpoints alone do not pass');
    result['paired_mapped_callbacks'] = paired_receipts(logs, ('open', 'move', 'resize'))
    result['plugin_sha256'] = evidence.construction.digest(plugin)
    evidence.save(out / 'observations.json', result)
    print(f'Construction blur package evidence written to {out}')


if __name__ == '__main__':
    main()
