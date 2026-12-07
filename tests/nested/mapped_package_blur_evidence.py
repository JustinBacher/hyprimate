#!/usr/bin/env python3
"""Witness packaged mapped blur ownership with blur on a private output.

Construction remains the default; Burn exercises mapped Open/Move/Resize blur.
The evidence is not phase-matched pixel parity or a dynamic pre-blur proof.
"""
import argparse
import json
from pathlib import Path
import re
import time

from PIL import ImageChops

import compute_evidence as evidence
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

IDENT = 'mapped-package-blur'
STYLE_OPTIONS = {'construction': 'construction', 'burn': 'burn'}
SIZE = (440, 300)
ORIGIN = (96, 96)
TRANSPORT = {'crew_carry': 1, 'crane': 2, 'piece_by_piece': 3}


def paired_receipts(logs, rejected=False):
    pending = set()
    counts = {0: 0, 2: 0, 3: 0}
    pattern = (r"\[hyprimate\] mapped-blur phase=(prepared|matte|fallback) "
               r"handle=(\S+) receipt=(\S+) event=(\d+)\b")
    for match in re.finditer(pattern, logs):
        phase, handle, receipt, event = match.groups()
        key = (handle, receipt, int(event))
        if phase == "prepared":
            require(key not in pending, ("reused pending blur receipt", key))
            pending.add(key)
        else:
            require(phase == ("fallback" if rejected else "matte"), ("unexpected blur outcome", phase))
            require(key in pending, ("matte without matching prepared color", key))
            pending.remove(key)
            if key[2] in counts:
                counts[key[2]] += 1
    for event, label in ((0, "open"), (2, "move"), (3, "resize")):
        require(counts[event] > 0, (label, "missing paired mapped blur callbacks"))
    require(not pending, ("prepared mapped blur callbacks without a stock callback", sorted(pending)))
    return {label: counts[event] for event, label in ((0, "open"), (2, "move"), (3, "resize"))}


def verify(session, manifest, transport, style="construction", mapped_only=False, reject_matte=False):
    session.hc('eval', 'hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,'
               'rounding=22,shadow={enabled=false},blur={enabled=true,size=3,passes=2}}})')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    session.hc('eval', f'hl.window_rule({{name="{IDENT}",'
               f'match={{title="^PaperEvidence-{IDENT}$"}},'
               'float=true,move="96 96",no_blur=false,no_screen_share=false})')
    choice = json.dumps(str(manifest))
    parameters = json.dumps({'transport': TRANSPORT[transport]} if style == 'construction' else {}, separators=(',', ':'))
    selection = 'effect=' + choice + ',effect_parameters=' + json.dumps(parameters)
    session.hc('eval', 'hl.config({plugin={hyprimate={workspace={enabled=false},window={'
               f'enabled=true,style="{style}",movement={{enabled=true}},'
               'open={enabled=true,' + selection + ',effect_duration=1400},'
               'close={enabled=true,' + selection + ',effect_duration=1400},'
               'move={' + selection + ',effect_duration=10000},'
               'resize={' + selection + ',effect_duration=10000}}}}})')
    require(not session.hc("configerrors").strip(), f"{style} blur settings rejected")
    for key, expected in [('decoration:blur:enabled', True),
                          ('plugin:hyprimate:window:open:effect', str(manifest)),
                          ('plugin:hyprimate:window:close:effect', str(manifest)),
                          ('plugin:hyprimate:window:move:effect', str(manifest)),
                          ('plugin:hyprimate:window:resize:effect', str(manifest))]:
        value = json.loads(session.hc('-j', 'getoption', key))
        actual = value.get('str') if isinstance(expected, str) else value.get('bool', value.get('int'))
        require(actual == expected, ('setting not applied', key, value))
    for event in ('open', 'close', 'move', 'resize'):
        key = f'plugin:hyprimate:window:{event}:effect_parameters'
        value = session.hc('getoption', key)
        require(f'str: {parameters}' in value.splitlines(), ('effect parameters not applied', event, value))
    for key in ('decoration:active_opacity', 'decoration:inactive_opacity'):
        value = json.loads(session.hc('-j', 'getoption', key))
        require(abs(value.get('float', -1) - .82) < 1e-5, ('opacity not applied', key, value))
    background = stable_wallpaper(session)
    native_reference = None
    if reject_matte or style == "burn":
        session.hc("eval", "hl.config({plugin={hyprimate={window={enabled=false}}}})")
        session.open(IDENT, image=True)
        time.sleep(.25)
        native_reference = session.snap("native-reference")
        session.close(IDENT)
        evidence.until(lambda: not ImageChops.difference(session.snap("reference-closed"), background).getbbox(), session.hypr)
        session.hc("eval", "hl.config({plugin={hyprimate={window={enabled=true}}}})")
    start_offset = session.instance_log.stat().st_size
    counts = {}
    def finish(label):
        report = profile(session, 'stop')
        evidence.save(session.out / (label + '-profile.json'), report)
        operations = ('close',) if label == 'close' else ('shared', label)
        counts[label] = sum(count_frames(report, operation, 'shader') for operation in operations)
        require(counts[label] > 0, (label, 'missing owning package draw', report))
        require(not sum(count_frames(report, operation, style) for operation in operations),
                (label, f'built-in {style} substituted for package', report))
    session.hc('hyprimate:profile', 'start')
    item = session.open(IDENT, image=True)
    require(tuple(item['at']) == ORIGIN and tuple(item['size']) == SIZE, ('unexpected initial geometry', item))
    evidence.until(lambda: count_frames(profile(session, 'report'), 'shared', 'shader') > 0, session.hypr)
    opening = session.snap('open-active')
    require(ImageChops.difference(opening, background).getbbox(), 'blurred Open has no visible pixels')
    if reject_matte:
        evidence.until(lambda: not ImageChops.difference(session.snap("native-restored"), native_reference).getbbox(), session.hypr)
    time.sleep(1.8)
    session.snap('open-settled')
    finish('open')
    observed = {}
    for label, target in [('move', (180, 146)), ('resize', (500, 340))]:
        session.hc('hyprimate:profile', 'start')
        if label == 'move':
            for i in range(1, 9):
                session.move(item, ORIGIN[0] + (target[0] - ORIGIN[0]) * i // 8,
                             ORIGIN[1] + (target[1] - ORIGIN[1]) * i // 8)
                time.sleep(.045)
        else:
            for i in range(1, 9):
                x = SIZE[0] + (target[0] - SIZE[0]) * i // 8
                y = SIZE[1] + (target[1] - SIZE[1]) * i // 8
                session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={x},y={y},'
                           f'relative=false,window="address:{item["address"]}"}})).ok)')
                time.sleep(.045)
        shot = session.snap(label + '-active')
        bounds = ImageChops.difference(shot, background).getbbox()
        require(bounds and 0 <= bounds[0] < bounds[2] <= 1280 and 0 <= bounds[1] < bounds[3] <= 960,
                (label, 'missing or invalid output bounds', bounds))
        observed[label] = {'active_bounds': bounds}
        time.sleep(1.4)
        finish(label)
    if mapped_only:
        session.hc("eval", "hl.config({plugin={hyprimate={window={close={enabled=false}}}}})")
    else:
        session.hc("hyprimate:profile", "start")
    session.close(IDENT)
    bounds = None
    if not mapped_only:
        time.sleep(.35)
        close = session.snap("close-active")
        bounds = ImageChops.difference(close, background).getbbox()
        require(bounds, "blurred Close has no visible pixels")
    def erased():
        return not ImageChops.difference(session.snap('closed'), background).getbbox()
    evidence.until(erased, session.hypr)
    if not mapped_only:
        finish("close")
    return dict(manifest=str(manifest), transport=transport, counts=counts, move_resize=observed,
                mapped_only=mapped_only, _receipt_offset=start_offset,
                native_reference_captured=native_reference is not None,
                close_active_bounds=bounds, exact_background_erase=True,
                blur_enabled=True, opacity=.82, rounding=22,
                version=json.loads(session.hc('-j', 'version')),
                limitations=(["Stock callback pairing is not exact scene acceptance."] if mapped_only else
                              ["Configuration establishes blur preconditions, not a matte hook receipt."]) +
                             ["No phase-matched blur or dynamic pre-blur alpha comparison."])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, default=None,
                        help='optional explicit DRM render node; defaults to the compositor GPU')
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--transport', choices=tuple(TRANSPORT), default='crew_carry')
    parser.add_argument('--style', choices=tuple(STYLE_OPTIONS), default='construction')
    parser.add_argument("--mapped-only", action="store_true",
                        help="Require paired Open/Move/Resize blur callbacks; use ordinary Close for cleanup")
    parser.add_argument("--reject-matte", action="store_true",
                        help="Inject diagnostic matte rejection and require pixel-exact native restoration")
    args = parser.parse_args()
    mapped_only = args.mapped_only or args.style == "burn"
    require(not args.reject_matte or mapped_only, "--reject-matte requires --mapped-only")
    require(args.render_node is None or args.render_node.is_char_device(), 'expected DRM render node')
    manifest = args.manifest.resolve(strict=True)
    result = evidence.session_run(args.output.resolve(), args.plugin.resolve(strict=True),
                                  args.render_node.resolve(strict=True) if args.render_node is not None else None, 'native',
                                  lambda session: verify(session, manifest, args.transport, args.style, mapped_only, args.reject_matte),
                                  compute=False, child_env=({"HYPRIMATE_MAPPED_BLUR_TRACE": "1"} |
                                      ({"HYPRIMATE_MAPPED_BLUR_REJECT_MATTE": "1"} if args.reject_matte else {}))
                                  if mapped_only else None)
    # Validate complete receipts only after cleanup drains the compositor logger.
    with (args.output / 'private-hyprland.log').open('rb') as stream:
        stream.seek(result.pop('_receipt_offset'))
        logs = stream.read().decode(errors='replace')
    require('using native fallback' not in logs, 'unexpected package fallback')
    pairs = paired_receipts(logs, args.reject_matte) if mapped_only else None
    result['paired_mapped_callbacks'] = None if args.reject_matte else pairs
    result['native_repair_callbacks'] = pairs if args.reject_matte else None
    evidence.save(args.output / 'observations.json', result)
    print(f'{args.style.title()} blur evidence written to {args.output}')


if __name__ == '__main__':
    main()
