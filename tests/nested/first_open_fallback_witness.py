#!/usr/bin/env python3
"""Witness explicit package failure isolation on a private compositor.

Requires Hyprland, hyprctl, grim, clang, wasm-ld and the dependencies of
compute_evidence.py. The compiler builds only a private, independent fixture;
no installed package is modified. Run, for example::

    python3 tests/nested/first_open_fallback_witness.py /tmp/open-witness \
        --old-binary /path/to/pre-cutover/hyprimate.so --render-node /dev/dri/renderD128

This historical witness compares against built-in Liquid and requires a binary
from before the package-only cutover. If its compiled-in package root has no
Liquid bundle, pass --expect-missing-implicit-bundle to also verify its legacy
automatic fallback without staging anything.
"""
import argparse
import json
import shutil
import subprocess
import time
from pathlib import Path

from PIL import ImageChops

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_open_evidence import stable_wallpaper

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / 'tests/nested/fixtures'
DURATION = 3000


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def counts(report, operation='open'):
    def total(style):
        return sum(int(row.get('drawn_frames', 0))
                   for row in report.get('styles', [])
                   if row.get('domain') == 'window'
                   and row.get('style') == style
                   and row.get('operation') in ('shared', operation))
    return {'builtin': total('liquid'), 'shader': total('shader')}


def make_fixtures(out):
    glsl = out / 'independent-glsl'
    wasm = out / 'independent-wasm'
    shutil.copytree(FIXTURES / 'retained-close-glsl', glsl)
    shutil.copytree(FIXTURES / 'retained-close-lifecycle', wasm)
    glsl_manifest = json.loads((glsl / 'effect.json').read_text())
    glsl_manifest['events'] = ['open']
    glsl_manifest.pop('event_capabilities')
    (glsl / 'effect.json').write_text(json.dumps(glsl_manifest))
    wasm_manifest = json.loads((wasm / 'effect.json').read_text())
    wasm_manifest['events'] = ['open']
    wasm_manifest.pop('event_capabilities')
    (wasm / 'effect.json').write_text(json.dumps(wasm_manifest))
    source = (wasm / 'simulation.c').read_text()
    require('HYPRIMATE_CLOSE' in source and 'observation.body[0] < 64.0' in source,
            'lifecycle fixture no longer supports selective trap adaptation')
    (wasm / 'simulation.c').write_text(source.replace('HYPRIMATE_CLOSE', 'HYPRIMATE_OPEN'))
    subprocess.run([evidence.wasm_tool('clang'), '--target=wasm32', '-O2', '-ffreestanding',
                    '-I', str(ROOT / 'sdk/include'), '-c',
                    str(wasm / 'simulation.c'), '-o', str(wasm / 'simulation.o')], check=True)
    subprocess.run([evidence.wasm_tool('wasm-ld'), '--no-entry', '--export-memory',
                    str(wasm / 'simulation.o'), '-o', str(wasm / 'simulation.wasm')], check=True)
    invalid = out / 'invalid.json'
    invalid.write_text('{ invalid json')
    return glsl / 'effect.json', wasm / 'effect.json', invalid


def configure_open(session, effect, backend='native', duration=DURATION):
    configure(session, 'workspace={enabled=false},window={enabled=true,style="liquid",'
              'movement={enabled=false},open={enabled=true,options={liquid={'
              f'duration={DURATION},backend="{backend}",default_animation_edge="bottom"' +
              '}},effect=' + json.dumps(str(effect)) + f',effect_duration={duration}' +
              '},close={enabled=false,effect=""},move={effect=""},resize={effect=""}}')


def open_case(session, background, label, effect, expected, *, backend='native', duration=DURATION, keep=False):
    configure_open(session, effect, backend, duration)
    session.hc('hyprimate:profile', 'start')
    client = session.open(label)
    require(client is not None, (label, 'window did not map'))
    # Leave enough time for first-frame faults and frame submission, but stay
    # within the configured animation duration for the positive controls.
    time.sleep(.7)
    frame = session.snap(label)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / (label + '-profile.json'), report)
    actual = counts(report)
    require((actual['builtin'] > 0) == (expected == 'native') and
            (actual['shader'] > 0) == (expected == 'shader'),
            (label, 'unexpected renderer', expected, actual))
    if expected == 'ordinary':
        item = session.lookup(label)
        require(item is not None, (label, 'window disappeared'))
        x, y = item['at']
        w, h = item['size']
        # Ordinary compositor presentation must remain visible, not just avoid
        # incrementing plugin counters. Ignore the border and shadows.
        box = (x + 20, y + 20, x + w - 20, y + h - 20)
        require(ImageChops.difference(frame.crop(box), background.crop(box)).getbbox() is not None,
                (label, 'ordinary window not visible'))
    if not keep:
        session.close(label)
        time.sleep(.15)
    return {'effect': str(effect), 'expected': expected, 'counts': actual}
def bubble_totals(report):
    def total(style):
        return sum(int(row.get('drawn_frames', 0)) for row in report.get('styles', [])
                   if row.get('domain') == 'window' and row.get('style') == style
                   and row.get('operation') in ('shared', 'open'))
    return {'shader': total('shader'), 'bubble': total('bubble')}


def configure_bubble_default(session):
    # Installed-default selection only: style="bubble" with no effect path
    # and no legacy Bubble backend key. Duration is a tuning knob, never a
    # package selection, and stays identical across fault/healthy cases.
    # Post-cutover Bubble Open/Close duration comes from options.bubble.duration.
    configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
              'movement={enabled=false},open={enabled=true,options={bubble={duration=3000}}},'
              'close={enabled=false}}')
    session.hc('eval', 'hl.config({decoration={blur={enabled=false}}}); '
               'hl.animation({leaf="fade",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false})')
    for event in ('open', 'close', 'move'):
        value = json.loads(session.hc('-j', 'getoption',
                                      f'plugin:hyprimate:window:{event}:effect'))
        require(value.get('str', '') == '', ('bubble default effect path is set', event, value))


def bubble_case(session, background, label, expected, *, keep=False):
    session.hc('hyprimate:profile', 'start')
    client = session.open(label)
    require(not client['floating'], (label, 'Bubble Open specimen must be tiled', client))
    if label == 'bubble-fault':
        monitor = session.monitor()
        require(client['size'][0] * client['size'][1] < .65 * monitor['width'] * monitor['height'],
                ('fault specimen did not occupy a split tile', client))
    time.sleep(.7)
    frame = session.snap(label)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / (label + '-profile.json'), report)
    actual = bubble_totals(report)
    require(actual['bubble'] == 0, (label, 'built-in Bubble substitution', actual))
    require((actual['shader'] > 0) == (expected == 'shader'),
            (label, 'unexpected renderer', expected, actual))
    visible = False
    if expected == 'ordinary':
        item = session.lookup(label)
        require(item is not None, (label, 'window disappeared'))
        x, y = item['at']
        w, h = item['size']
        box = (x + 20, y + 20, x + w - 20, y + h - 20)
        visible = ImageChops.difference(frame.crop(box), background.crop(box)).getbbox() is not None
        require(visible, (label, 'ordinary window not visible'))
    if not keep:
        session.close(label)
        time.sleep(.15)
    return {'expected': expected, 'counts': actual, 'ordinary_visible': visible,
            'selector': 'installed-default style="bubble"'}


def verify_bubble(session, case):
    session.hc('eval', 'hl.window_rule({name="bubble-default-witness",'
               'match={title="^PaperEvidence-bubble-.*$"},float=false})')
    background = stable_wallpaper(session)
    results = {}
    if case == 'first-event-fault':
        configure(session, 'workspace={enabled=false},window={enabled=false}')
        session.open('bubble-control')
        time.sleep(.7)
        background = session.snap('fault-control')
    configure_bubble_default(session)
    if case == 'missing-assets':
        # The bundled Bubble directory is privately overlaid empty by the
        # caller. Every default Bubble Open must emit zero effect from both
        # renderers and stay ordinarily visible; no latch may poison the
        # second attempt either.
        results['missing-first'] = bubble_case(session, background, 'bubble-missing', 'ordinary')
        results['missing-second'] = bubble_case(session, background, 'bubble-missing', 'ordinary')
        return {'case': case, 'cases': results}
    # The independent bundled fixture traps the first Open of a split tile.
    # An unsplit tiled Open uses identical package and configuration.
    # emits zero effect; a healthy later Open in the same session and the
    # same style draws from the package, and a live sibling survives a
    # further fault.
    results['fault-first'] = bubble_case(session, background, 'bubble-fault', 'ordinary')
    session.close('bubble-control')
    results['healthy-later'] = bubble_case(session, background, 'bubble-healthy', 'shader')
    results['live-sibling'] = bubble_case(session, background, 'bubble-sibling', 'shader', keep=True)
    session.hc('hyprimate:profile', 'start')
    fault = session.open('bubble-fault')
    require(not fault['floating'], ('fault specimen did not stay tiled', fault))
    time.sleep(.5)
    session.close('bubble-fault')
    time.sleep(.3)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'bubble-live-sibling-after-fault-profile.json', report)
    sibling = bubble_totals(report)
    require(sibling['shader'] > 0 and sibling['bubble'] == 0,
            ('live sibling stopped after guest fault', sibling))
    results['live-sibling-after-fault'] = sibling
    session.close('bubble-sibling')
    return {'case': case, 'cases': results}


def verify(session, glsl, wasm, invalid, missing_implicit_bundle):
    session.hc('eval', 'hl.config({decoration={blur={enabled=false}}}); '
               'hl.animation({leaf="fade",enabled=false})')
    # Override the default fixture rule with exact-title positions before map.
    session.hc('eval', 'hl.window_rule({name="construction-test",'
               'match={title="^PaperEvidence-.*$"},float=true,move="96 96"}); '
               'hl.window_rule({name="first-open-trap",'
               'match={title="^PaperEvidence-fault-first$"},float=true,move="32 96"})')
    background = stable_wallpaper(session)
    missing = session.out / 'does-not-exist.json'
    require(not missing.exists(), ('missing fixture unexpectedly exists', str(missing)))
    results = {}
    for label, effect, expected in (
        ('native-control', '', 'native'),
        ('glsl-control', glsl, 'shader'),
        ('missing', missing, 'ordinary'),
        ('invalid', invalid, 'ordinary'),
        ('unsupported-event', FIXTURES / 'retained-close-glsl/effect.json', 'ordinary'),
        ('bundled-missing', 'bundled:first-open-witness-missing', 'ordinary'),
        ('fault-first', wasm, 'ordinary'),
        ('healthy-same-path', wasm, 'shader'),
    ):
        results[label] = open_case(session, background, label, effect, expected)
    results['disabled-explicit'] = open_case(session, background, 'disabled-explicit', glsl,
                                             'native', duration=0)
    if missing_implicit_bundle:
        results['implicit-missing'] = open_case(session, background, 'implicit-missing', '',
                                               'native', backend='package')
    # A fault must also leave an already-running instance of the exact same
    # package alive, not just permit a new instance after the fault.
    results['live-sibling'] = open_case(session, background, 'live-sibling',
                                        wasm, 'shader', keep=True)
    session.hc('hyprimate:profile', 'start')
    fault = session.open('fault-first')
    require(fault is not None and fault['at'][0] < 64,
            ('fault specimen did not map at trap position', fault))
    time.sleep(.5)
    session.close('fault-first')
    time.sleep(.3)
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    evidence.save(session.out / 'live-sibling-after-fault-profile.json', report)
    sibling_counts = counts(report)
    require(sibling_counts['shader'] > 0 and sibling_counts['builtin'] == 0,
            ('live sibling stopped after guest fault', sibling_counts))
    results['live-sibling-after-fault'] = sibling_counts
    session.close('live-sibling')
    return {'cases': results}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--old-binary', type=Path,
                        help='pre-cutover plugin with the built-in Liquid renderer (legacy witness)')
    parser.add_argument('--plugin', type=Path,
                        help='current plugin binary (Bubble default witness)')
    parser.add_argument('--bubble-default', '--builtin', action='store_true', dest='bubble_default',
                        help='witness installed-default Bubble (style="bubble" alone) instead of legacy Liquid')
    parser.add_argument('--bubble-case', choices=('missing-assets', 'first-event-fault'),
                        help='private bundled-overlay scenario for the Bubble default witness')
    parser.add_argument('--render-node', type=Path)
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'))
    parser.add_argument('--expect-missing-implicit-bundle', action='store_true')
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    if args.bubble_default:
        require(args.bubble_case, 'bubble default witness requires --bubble-case')
        binary = (args.plugin or args.old_binary)
        require(binary is not None, 'bubble default witness requires --plugin')
        result = evidence.session_run(out / 'session', binary.resolve(strict=True),
                                      args.render_node, 'native',
                                      lambda session: verify_bubble(session, args.bubble_case),
                                      runtime_root=args.runtime_root.resolve(strict=True))
        log = (out / 'session/private-hyprland.log').read_text(errors='replace')
        require('using native fallback' not in log, 'Bubble default witness used a native fallback diagnostic')
        if args.bubble_case == 'first-event-fault':
            require('wasm trap' in log, 'selective Bubble fault did not produce a guest trap diagnostic')
            result['trap_diagnostic'] = True
        else:
            result['unavailable_diagnostics'] = [
                line.strip() for line in log.splitlines()
                if 'bubble' in line.lower() and
                any(word in line.lower() for word in ('unavailable', 'fault', 'missing', 'ordinary', 'denied'))][:20]
        result['plugin_sha256'] = evidence.construction.digest(binary.resolve(strict=True))
        result['selector'] = 'installed-default style="bubble"'
        evidence.save(out / 'observations.json', result)
        print('Bubble default failure witness written to', out)
        return
    require(args.old_binary, 'legacy witness requires --old-binary')
    glsl, wasm, invalid = make_fixtures(out)
    result = evidence.session_run(out / 'session', args.old_binary.resolve(strict=True),
                                  args.render_node, 'native',
                                  lambda session: verify(session, glsl, wasm, invalid,
                                                         args.expect_missing_implicit_bundle),
                                  runtime_root=args.runtime_root.resolve(strict=True))
    log = (out / 'session/private-hyprland.log').read_text(errors='replace')
    require('wasm trap' in log, 'selective Open fault did not produce a guest trap diagnostic')
    result['plugin_sha256'] = evidence.construction.digest(args.old_binary)
    if args.expect_missing_implicit_bundle:
        require('package backend for open:  unavailable, using the native renderer:' in log,
                'automatic missing bundle had no legacy fallback diagnostic')
    evidence.save(out / 'observations.json', result)
    print('Explicit Open failure witness written to', out)


if __name__ == '__main__':
    main()
