#!/usr/bin/env python3
"""Exercise two private clients through mapped Move and interrupted Close.

Run one style/mode/scale per disposable KWin/Hyprland session. Aggregate
profiles and optional worker markers do not prove synchronous ownership.
The strict Smoke lane uses private, opt-in compositor receipts and a separate
protected-owner denial control. No command targets the user's compositor.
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
                    r'tick=(\d+) monitor=(\d+) handle=(\d+):(\d+) revision=(\d+) mono_ns=(\d+)'
                    r'(?: batch=(\d+) slot=(\d+))?')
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
                 revision=int(m[8]), mono_ns=int(m[9]),
                 batch=int(m[10]) if m[10] else None,
                 slot=int(m[11]) if m[11] else None) for m in MARKER.finditer(text)]


def exact(left, right):
    delta = ImageChops.difference(left, right)
    # The optional private receipt tag occupies this output rectangle.
    delta.paste((0, 0, 0), (4, 4, 44, 28))
    return delta.getbbox() is None


def dual_exact(left, right):
    delta = ImageChops.difference(left, right)
    delta.paste((0, 0, 0), (4, 4, 84, 28))
    return delta.getbbox() is None


def paired_receipts(rows, handles, events, after, survivor_after=0):
    batches = {}
    for row in rows:
        if row['batch'] is not None and row['mono_ns'] >= after:
            batches.setdefault((row['monitor'], row['batch']), []).append(row)
    for pair in batches.values():
        if len(pair) != 2 or {m['slot'] for m in pair} != {0, 1}:
            continue
        if pair[0]['id'] == pair[1]['id']:
            continue
        matches = [next((m for m in pair if m['handle'] == handle and m['event'] == event), None)
                   for handle, event in zip(handles, events)]
        if all(matches) and matches[1]['serial'] > survivor_after:
            return matches
    return None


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

def smoke_rows(session):
    rows = []
    for line in (session.out / 'hyprland.log').read_text(errors='replace').splitlines(keepends=True):
        if not line.endswith('\n'):
            continue
        if '[hyprimate] smoke-evidence ' not in line:
            continue
        text = line.split('[hyprimate] smoke-evidence ', 1)[1]
        parts = text.split()
        if not parts:
            continue
        fields = dict(part.split('=', 1) for part in parts[1:] if '=' in part)
        rows.append(dict(kind=parts[0], **fields))
    return rows
def denied_smoke(session, background, processes):
    """Deny one acquired public source without reading its protected pixels."""
    offset = len(smoke_rows(session))
    clients = []
    for index, (process, ident) in enumerate(zip(processes, IDS)):
        send(process, 'open', ident, width=SIZE[0], height=SIZE[1],
             construction='light' if index == 0 else 'dark')
        client = evidence.until(lambda: lookup(session, process, ident), process)
        session.move(client, *START[index])
        client = evidence.until(lambda: (c := lookup(session, process, ident)) and
                                tuple(c['at']) == START[index] and tuple(c['size']) == SIZE and c, session.hypr)
        clients.append(client)
    for client in clients:
        require(session.hc('getprop', 'address:' + client['address'], 'no_screen_share') == 'false',
                ('denial control did not start public', client))
    session.move(clients[0], *END[0])
    size = (SIZE[0] + 80, SIZE[1] + 56)
    selector_b = json.dumps('address:' + clients[1]['address'])
    session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={size[0]},y={size[1]},'
               f'relative=false,window={selector_b}}})).ok)')
    evidence.until(lambda: (c := lookup(session, processes[0], IDS[0])) and tuple(c['at']) == END[0],
                   session.hypr)
    evidence.until(lambda: (c := lookup(session, processes[1], IDS[1])) and tuple(c['size']) == size,
                   session.hypr)

    def mapped(index, event):
        return [row for row in smoke_rows(session)[offset:] if row['kind'] == 'mapped' and
                row.get('address', '').lower() == clients[index]['address'].lower() and
                row.get('event') == str(event) and int(row.get('output', '0')) > 0 and
                int(row.get('context', '0'), 16) > 0]

    a = evidence.until(lambda: mapped(0, 2) and mapped(0, 2)[-1], session.hypr)
    b = evidence.until(lambda: mapped(1, 3) and mapped(1, 3)[-1], session.hypr)
    require(a['window'] != b['window'] and a['handle'] != b['handle'],
            ('denial owners not independent', a, b))
    selector_a = 'address:' + clients[0]['address']
    session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",'
               f'value="1",window={json.dumps(selector_a)}}})).ok)')
    evidence.until(lambda: session.hc('getprop', selector_a, 'no_screen_share') == 'true', session.hypr)

    def denied():
        rows = smoke_rows(session)[offset:]
        denial = next((row for row in rows if row['kind'] == 'denied' and
                       row.get('window') == a['window'] and row.get('handle') == a['handle'] and
                       row.get('reason') == 'protected'), None)
        ended = next((row for row in rows[rows.index(denial) + 1:] if row['kind'] == 'end' and
                      row.get('window') == a['window'] and row.get('handle') == a['handle'] and
                      row.get('life') == '0' and row.get('why') == '1'), None) if denial else None
        return (denial, ended) if denial and ended else None
    denial, ended = evidence.until(denied, session.hypr)
    before_denial = smoke_rows(session)[offset:]
    denial_index = before_denial.index(denial)
    prior_b = [row for row in before_denial[:denial_index] if row['kind'] == 'mapped' and
               row.get('window') == b['window'] and row.get('handle') == b['handle']]
    require(prior_b, ('survivor had no accepted pose before denial', b))
    before_b = prior_b[-1]
    def public_survivor():
        current = lookup(session, processes[1], IDS[1])
        protection = session.hc('getprop', 'address:' + clients[1]['address'], 'no_screen_share')
        require(current and current['pid'] == clients[1]['pid'] and
                current['address'] == clients[1]['address'] and tuple(current['size']) == size and
                protection == 'false', ('survivor is no longer the public resized owner', current, protection))
        return dict(pid=current['pid'], address=current['address'], size=current['size'],
                    no_screen_share=protection)
    public_at_denial = public_survivor()
    send(processes[0], 'close', IDS[0])
    evidence.until(lambda: not lookup(session, processes[0], IDS[0]), processes[0])
    after_close = len(smoke_rows(session))
    survivor = evidence.until(lambda: next((row for row in smoke_rows(session)[after_close:] if
        row['kind'] == 'mapped' and row.get('window') == b['window'] and
        row.get('handle') == b['handle'] and row.get('renderer') == b['renderer'] and
        row.get('acquisition') == b['acquisition'] and row.get('event') == '3' and
        int(row.get('output', '0')) > 0 and int(row['tick']) > int(before_b['tick'])), None), session.hypr)
    public_after_denied_close = public_survivor()
    send(processes[1], 'close', IDS[1])
    evidence.until(lambda: not lookup(session, processes[1], IDS[1]), processes[1])

    def completed():
        rows = smoke_rows(session)[offset:]
        close = next((row for row in rows if row['kind'] == 'close' and
                      row.get('window') == b['window'] and row.get('revision') == '1'), None)
        end = next((row for row in rows if row['kind'] == 'end' and
                    row.get('window') == b['window'] and row.get('handle') == b['handle'] and
                    row.get('life') == '2' and row.get('ownership') == '0' and
                    row.get('why') == '0' and close and row.get('fadeout') == close['fadeout']), None)
        return (rows, close, end) if close and end else None
    rows, close, end = evidence.until(completed, session.hypr)
    denial_index = rows.index(denial)
    require(not any(row['kind'] == 'mapped' and row.get('window') == a['window']
                    for row in rows[denial_index + 1:]),
            ('protected owner continued to receive mapped poses', rows))
    require(not any(row['kind'] in ('entry', 'close') and row.get('window') == a['window']
                    for row in rows), ('protected owner acquired package Close', rows))
    entry_index, entry = next((i, row) for i, row in enumerate(rows) if row['kind'] == 'entry' and
                              row.get('window') == b['window'])
    preceding = [row for row in rows[:entry_index] if row['kind'] == 'mapped' and
                 row.get('window') == b['window']]
    require(preceding, ('survivor has no accepted predecessor', rows))
    last = preceding[-1]
    require(last['handle'] == entry['handle'] == close['handle'] == b['handle'] and
            last['renderer'] == entry['renderer'] == close['renderer'] == b['renderer'] and
            last['acquisition'] == entry['acquisition'] == close['acquisition'] == b['acquisition'] and
            last['monitor'] == entry['monitor'] == close['monitor'] and
            last['event'] == entry['previous'] == '3' and entry['retained'] == '1' and
            entry['tick'] == last['tick'] and int(entry['tick']) > 0 and
            close['tick'] == entry['incoming'] and close['event'] == '1' and
            int(close['tick']) > int(entry['tick']) and int(close['output']) > 0 and
            int(close['context'], 16) > 0 and
            entry['fadeout'] == close['fadeout'] != '0' and last['source'] == close['source'],
            ('denial survivor handoff mismatch', last, entry, close))
    require(not any(row['kind'] == 'fallback' and
                    (row.get('handle') == b['handle'] or row.get('fadeout') == close['fadeout'])
                    for row in rows), ('denial survivor used native Close', rows))
    survivor_interval = rows[rows.index(b):]
    survivor_ends = [row for row in survivor_interval
                     if row['kind'] == 'end' and row.get('window') == b['window']]
    require(survivor_ends == [end] and not any(row['kind'] in ('denied', 'bypass') and
            row.get('window') == b['window'] for row in survivor_interval),
            ('survivor lost ownership during denial control', rows))
    def clean():
        image = session.snap('denial-terminal')
        return image.mode == background.mode and image.size == background.size and \
            image.tobytes() == background.tobytes()
    evidence.until(clean, session.hypr)
    return dict(clients=clients, protected_owner=a, denial=denial, denied_end=ended,
                survivor_before=before_b, survivor_after_denied_close=survivor,
                public_at_denial=public_at_denial, public_after_denied_close=public_after_denied_close,
                last_mapped=last, entry=entry, close=close, end=end, receipts=rows,
                terminal_wallpaper_exact=True)




def strict_smoke(session, args, background, processes, clients, monitor):
    require(any(row['kind'] == 'ready' for row in smoke_rows(session)),
            'strict Smoke requires a diagnostics-enabled plugin and private receipt gate')
    manifest = json.dumps(str(args.smoke))
    params = json.dumps(json.dumps({'cfg_variation': 0}))
    selection = f'effect={manifest},effect_parameters={params}'
    configure(session, 'workspace={enabled=false},window={enabled=true,style="smoke",'
              'open={enabled=false},movement={enabled=true},'
              f'move={{{selection},effect_duration=12000}},'
              f'resize={{{selection},effect_duration=12000}},'
              f'close={{enabled=true,{selection},effect_duration=5000}}}}')
    settings = {}
    for event in ('move', 'resize', 'close'):
        for key in ('effect', 'effect_duration'):
            option = f'plugin:hyprimate:window:{event}:{key}'
            raw = json.loads(session.hc('-j', 'getoption', option))
            value = raw.get('str') if key == 'effect' else raw.get('int', raw.get('float'))
            require(value == (str(args.smoke) if key == 'effect' else
                              5000 if event == 'close' else 12000),
                    ('Smoke selection readback mismatch', option, raw))
            settings[option] = raw
    for option in ('movement:enabled', 'close:enabled'):
        key = 'plugin:hyprimate:window:' + option
        raw = json.loads(session.hc('-j', 'getoption', key))
        require(raw.get('bool') is True, ('Smoke event disabled', key, raw))
        settings[key] = raw
    offset = len(smoke_rows(session))
    session.move(clients[0], *END[0])
    moved = evidence.until(lambda: (c := lookup(session, processes[0], IDS[0])) and
                           tuple(c['at']) == END[0] and c, session.hypr)
    size = (SIZE[0] + 80, SIZE[1] + 56)
    selector = json.dumps('address:' + clients[1]['address'])
    session.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={size[0]},y={size[1]},'
               f'relative=false,window={selector}}})).ok)')
    resized = evidence.until(lambda: (c := lookup(session, processes[1], IDS[1])) and
                             tuple(c['size']) == size and c, session.hypr)

    def mapped(index, event):
        return [row for row in smoke_rows(session)[offset:] if row['kind'] == 'mapped' and
                row.get('address', '').lower() == clients[index]['address'].lower() and
                row.get('event') == str(event) and int(row.get('output', '0')) > 0 and
                int(row.get('context', '0'), 16) > 0]

    a = evidence.until(lambda: mapped(0, 2) and mapped(0, 2)[-1], session.hypr)
    b = evidence.until(lambda: mapped(1, 3) and mapped(1, 3)[-1], session.hypr)
    require(a['window'] != b['window'] and a['handle'] != b['handle'] and
            a['renderer'] != b['renderer'], ('owners not distinct', a, b))
    send(processes[0], 'close', IDS[0])
    evidence.until(lambda: not lookup(session, processes[0], IDS[0]), processes[0])

    def close_for(row):
        return next((item for item in smoke_rows(session)[offset:] if item['kind'] == 'close' and
                     item.get('window') == row['window'] and item.get('revision') == '1'), None)

    first = evidence.until(lambda: close_for(a), session.hypr)
    before_first = smoke_rows(session)[offset:]
    first_index = before_first.index(first)
    preceding_b = [row for row in before_first[:first_index] if row['kind'] == 'mapped' and
                   row.get('window') == b['window'] and row.get('handle') == b['handle']]
    require(preceding_b, ('B has no accepted pose before A Close', b))
    before_b = preceding_b[-1]
    survivor = evidence.until(lambda: next((item for item in reversed(mapped(1, 3))
        if item['handle'] == b['handle'] and item['renderer'] == b['renderer'] and
        item['acquisition'] == b['acquisition'] and int(item['tick']) > int(before_b['tick']) and
        int(item['output']) > int(first['output'])), None), session.hypr)
    current = lookup(session, processes[1], IDS[1])
    require(current and current['address'] == clients[1]['address'] and tuple(current['size']) == size,
            ('resized survivor lost', current))
    require(not any(row['kind'] == 'end' and row.get('window') == a['window']
                    for row in smoke_rows(session)[offset:]), 'A retired before B Close')
    send(processes[1], 'close', IDS[1])
    evidence.until(lambda: not lookup(session, processes[1], IDS[1]), processes[1])
    second = evidence.until(lambda: close_for(b), session.hypr)

    def completed():
        rows = smoke_rows(session)[offset:]
        return rows if all(any(row['kind'] == 'end' and row.get('window') == owner['window'] and
                               row.get('fadeout') == close['fadeout'] for row in rows)
                           for owner, close in ((a, first), (b, second))) else None
    rows = evidence.until(completed, session.hypr)
    require(first['fadeout'] != '0' and second['fadeout'] != '0' and
            first['fadeout'] != second['fadeout'], ('fadeout identity collision', first, second))
    comparisons = []
    for owner, close, event in ((a, first, 2), (b, second, 3)):
        entry_index, entry = next((i, row) for i, row in enumerate(rows) if
                                  row['kind'] == 'entry' and row.get('window') == owner['window'])
        close_index = rows.index(close)
        preceding = [row for row in rows[:entry_index] if row['kind'] == 'mapped' and
                     row.get('window') == owner['window']]
        require(preceding, ('missing accepted predecessor', owner))
        last = preceding[-1]
        require(entry_index < close_index and
                last['renderer'] == entry['renderer'] == owner['renderer'] == close['renderer'] and
                last['handle'] == entry['handle'] == owner['handle'] == close['handle'] and
                last['acquisition'] == entry['acquisition'] == owner['acquisition'] == close['acquisition'] and
                last['monitor'] == entry['monitor'] == close['monitor'] and
                last['event'] == str(event) and entry['previous'] == str(event) and
                entry['retained'] == '1' and int(entry['tick']) > 0 and
                entry['tick'] == last['tick'] and close['event'] == '1' and
                close['tick'] == entry['incoming'] and int(close['tick']) > int(entry['tick']) and
                int(close['output']) > 0 and int(last['output']) > 0 and
                int(close['context'], 16) > 0 and int(last['context'], 16) > 0 and
                entry['fadeout'] == close['fadeout'] and last['source'] == close['source'],
                ('invalid retained handoff', owner, last, entry, close))
        ends = [row for row in rows if row['kind'] == 'end' and row.get('window') == owner['window']]
        require(len(ends) == 1 and ends[0]['handle'] == owner['handle'] and
                ends[0]['fadeout'] == close['fadeout'] and ends[0]['life'] == '2' and
                ends[0]['ownership'] == '0' and ends[0]['why'] == '0',
                ('abnormal retirement', owner, ends))
        comparisons.append(dict(last_mapped=last, entry=entry, close=close, end=ends[0]))
    require(rows.index(second) < next(i for i, row in enumerate(rows) if row['kind'] == 'end' and
                                    row.get('window') == a['window']), 'A did not overlap B Close')
    require(not any(row['kind'] == 'bypass' and row.get('window') in (a['window'], b['window'])
                    for row in rows), ('native or workspace bypass', rows))
    require(not any(row['kind'] == 'fallback' for row in rows),
            ('native Close fallback during positive control', rows))
    def terminal_matches():
        image = session.snap('terminal')
        return image.mode == background.mode and image.size == background.size and \
            image.tobytes() == background.tobytes()
    evidence.until(terminal_matches, session.hypr)
    text = ((session.out / 'hyprland.log').read_text(errors='replace') + '\n' +
            session.instance_log.read_text(errors='replace'))
    failures = [line for line in text.splitlines() if 'using native fallback' in line or
                ('[hyprimate]' in line and 'external effect' in line.lower()) or
                'GL_INVALID_' in line or 'OpenGL error' in line]
    require(not failures, ('external effect failure', failures))
    denial_control = denied_smoke(session, background, processes)
    text = ((session.out / 'hyprland.log').read_text(errors='replace') + '\n' +
            session.instance_log.read_text(errors='replace'))
    require(not any(('[hyprimate]' in line and 'external effect' in line.lower()) or
                    'GL_INVALID_' in line or 'OpenGL error' in line for line in text.splitlines()),
            'external effect or GL failure during denial control')
    return dict(style='smoke', mode='package', requested_scale=args.scale, monitor=monitor,
                clients=clients, moved=moved, resized=resized, configuration=settings,
                survivor_before_first_close=before_b, survivor_after_first_close=survivor,
                comparisons=comparisons, receipts=rows, denial_control=denial_control,
                terminal_wallpaper_exact=True, qualification='synchronous-retained-handoff-observed')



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
    if args.strict_smoke:
        return strict_smoke(session, args, background, processes, clients, monitor)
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
    if args.overlap_close:
        result['limitations'][-1] = ('Private dual marker receipts identify accepted owners within one '
                                     'draw-pass batch, not display scanout timing.')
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
            previous = [m for m in markers(session) if m['handle'] == worker_handles[1] and
                        m['event'] == 'move' and m['mono_ns'] < started]
            require(previous, 'no accepted survivor pose before first Close')
            pair = evidence.until(lambda: paired_receipts(
                markers(session), worker_handles, ('close', 'move'), started, previous[-1]['serial']),
                session.hypr)
            result['first_close_survivor_presentation'] = pair
            result['survivor_after_first_close'] = pair[1]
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
        if index == 1 and args.overlap_close:
            result['overlapping_close_presentation'] = evidence.until(
                lambda: paired_receipts(markers(session), worker_handles, ('close', 'close'), started),
                session.hypr)
            evidence.save(session.out / 'progress.json', result)
    # Close draws must be observed before accepting the final matching wallpaper.
    evidence.until(lambda: (dual_exact if args.overlap_close else exact)(
        session.snap('terminal'), background), session.hypr)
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
            if args.overlap_close:
                require(comparisons[-1]['serial_matches'],
                        ('wrong owner or selected serial differs from last accepted pose', comparisons[-1]))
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
    if args.overlap_close:
        require(not result['fallback_lines'], ('fallback observed', result['fallback_lines']))
        require(not result['other_route_draws'], ('unexpected other route', result['other_route_draws']))
        result['terminal_wallpaper_exact_outside_both_markers'] = True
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
    parser.add_argument('--strict-smoke', action='store_true',
                        help='require synchronous Smoke Move/Resize to overlapping Close receipts')
    parser.add_argument('--runtime-root', type=Path, default=Path('/var/tmp'))
    args = parser.parse_args()
    if args.overlap_close and not args.worker_receipts:
        parser.error('--overlap-close requires --worker-receipts')
    if args.worker_receipts and (args.style != 'paper' or args.mode != 'package' or args.scale != 1):
        parser.error('--worker-receipts requires Paper package at scale 1')
    if args.strict_smoke and (args.style != 'smoke' or args.mode != 'package' or
                              args.worker_receipts or args.overlap_close):
        parser.error('--strict-smoke requires Smoke package and excludes worker options')
    args.plugin = args.plugin.resolve(strict=True)
    args.render_node = args.render_node.resolve(strict=True)
    require(args.render_node.is_char_device(), 'render node must be a DRM character device')
    for name in ('paper_move', 'paper_close', 'smoke', 'swarm'):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    if args.strict_smoke:
        os.environ.pop('HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE', None)
        os.environ['HYPRIMATE_SMOKE_SYNCHRONOUS_EVIDENCE'] = '1'
        package = args.smoke.parent
        manifest = json.loads(args.smoke.read_text())
        lifecycle = manifest.get('window_lifecycle', {})
        require(manifest.get('version') == 2 and
                set(manifest.get('events', ())) == {'open', 'close', 'move', 'resize'} and
                lifecycle.get('version') == 1 and 'worker_version' not in lifecycle and
                lifecycle.get('close_placement') == 'fixed' and
                manifest.get('wasm', {}).get('path') == 'simulation.wasm' and
                any(p.get('fragment') == 'smoke.frag' for p in manifest.get('passes', ())),
                'strict mode requires the ordinary synchronous Smoke package')
        require(not any(path.is_symlink() for path in package.rglob('*')),
                'strict package hashing does not accept symlinks')
        package_before = {str(path.relative_to(package)): construction.digest(path)
                          for path in sorted(package.rglob('*')) if path.is_file()}
        plugin_before = construction.digest(args.plugin)
    else:
        os.environ['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
        if args.overlap_close:
            os.environ['HYPRIMATE_WINDOW_WORKER_RECEIPT_DUAL'] = '1'
        else:
            os.environ.pop('HYPRIMATE_WINDOW_WORKER_RECEIPT_DUAL', None)
    result = evidence.session_run(args.output.resolve(), args.plugin, args.render_node, 'native',
                                  lambda session: run(session, args), runtime_root=args.runtime_root)
    result['plugin_sha256'] = construction.digest(args.plugin)
    if args.strict_smoke:
        package_after = {str(path.relative_to(package)): construction.digest(path)
                         for path in sorted(package.rglob('*')) if path.is_file()}
        require(package_before == package_after and plugin_before == result['plugin_sha256'],
                'plugin or Smoke package changed during evidence collection')
        result['smoke_package_sha256'] = package_before
    result['manifest_sha256'] = {name: construction.digest(getattr(args, name))
                                 for name in ('paper_move', 'paper_close', 'smoke', 'swarm')}
    evidence.save(args.output / 'observations.json', result)
    print(json.dumps(dict(output=str(args.output), qualification=result['qualification'])), flush=True)


if __name__ == '__main__':
    main()
