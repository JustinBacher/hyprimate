#!/usr/bin/env python3
"""Witness compositor-owned package blur on a private output.

Construction remains the default; Burn, Liquid, Cloth, and Paper exercise
declared mapped Open/Move/Resize events or a fresh Close. Receipts and output
screenshots do not establish exact scene acceptance or capture re-render eligibility.

R6 rejection acceptance (``--reject-matte``): ``HYPRIMATE_MAPPED_BLUR_REJECT_MATTE``
rejects only the first matte (production diagnostic, consumed once), so a later
pair in the same run is healthy. The production trace identity is the existing
``[hyprimate] mapped-blur phase=... handle=H:G receipt=R event=E tick=T``
line extended with ``worker_serial=W`` (the worker raster serial later named by
``window worker best-effort-present`` / ``window worker handoff`` lines).

Two fixture routes share that acceptance, distinguished by whether the exact
manifest declares ``window_lifecycle.worker``:

* No worker (e.g. Construction ``effect-unified.json``): paired blur is still
  exercised, but every trace must report ``worker_serial=0`` and no worker
  receipt/handoff line may appear. Rejection is asserted by pixel-exact native
  restoration plus a later healthy matte pair. This is explicitly **not**
  worker-receipt sign-off (``worker_receipt_signoff`` is False).
* Worker (e.g. Paper ``effect.json``, Open/Close only): after the rejected
  lifecycle is closed and erased, a second healthy Open window/lifecycle must
  run. Worker serials restart per window, so receipts are keyed exactly by
  ``(handle, serial)`` using the explicit ``handle=`` now appended to the
  stderr best-effort-present line (parsed from ``hyprland.log``, separate
  from the LOG pairing lines in ``private-hyprland.log``). Latest-log
  attribution is rejected: a delayed receipt from the rejected lifecycle
  can land after the second lifecycle's trace, and serial reuse then
  makes log position give false proof. Handoff lines carry no handle yet
  and are never sign-off: a rejected serial handed off before the second
  lifecycle starts is hard-denied, later unattributed handoffs are only
  recorded. A handle-keyed best-effort-present for a rejected identity
  anywhere fails; a healthy one from the second lifecycle is required.

Phase coverage (``--phase``): by default every manifest-declared mapped
phase is exercised and asserted. Repeatable ``--phase open|move|resize``
narrows both exercise and log assertions to exactly the selected,
manifest-declared phases; declared-but-unselected phases are recorded
as ``excluded_mapped_phases``, not silently dropped. The default is
not weakened. (Stock Construction evidence exercised Move/Resize pairs
with no Open callback, hence the filter.)

Second-transformer arm (``--second-transformer``, Open only, independent of
``--reject-matte``): a diagnostics identity transformer is registered on the
exact fixture window, so the paired-blur plan has a real second stage. The
owner must reject at ``stage_count >= 2`` before any draw/pair/receipt, the
screenshot must equal the plugin-disabled native reference exactly, and a
later Open handle (one-shot consumed) must matte healthily.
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
SECOND_TRANSFORMER_TITLE = f'PaperEvidence-{IDENT}'
STYLE_OPTIONS = ('construction', 'burn', 'liquid', 'cloth', 'paper')
SIZE = (440, 300)
ORIGIN = (96, 96)
TRANSPORT = {'crew_carry': 1, 'crane': 2, 'piece_by_piece': 3}
NEW_MAPPED_PROFILES = {'liquid', 'cloth', 'paper'}
MAPPED_EVENT_IDS = {'open': 0, 'move': 2, 'resize': 3}
MAPPED_EVENT_NAMES = {value: key for key, value in MAPPED_EVENT_IDS.items()}
SCALES = (.75, 1, 1.25, 1.5)


def logical_extent(mode_size, scale, transform):
    width, height = mode_size
    if transform % 4 in (1, 3):
        width, height = height, width
    exact = (width / scale, height / scale)
    rounded = tuple(round(value) for value in exact)
    require(all(abs(value - result) < 1e-6 for value, result in zip(exact, rounded)),
            ('monitor mode does not produce integral logical dimensions', mode_size,
             scale, transform, exact))
    return tuple(int(value) for value in rounded)


def raster_aligned(value, scale, upper=None):
    center = min(value, upper) if upper is not None else value
    low = max(0, int(center) - 4)
    high = min(int(value) + 4, int(upper)) if upper is not None else int(value) + 4
    candidates = [candidate for candidate in range(low, high + 1)
                  if abs(candidate * scale - round(candidate * scale)) < 1e-8]
    require(candidates, ('no raster-aligned logical coordinate', value, scale, upper))
    return min(candidates, key=lambda candidate: (abs(candidate - value), -candidate))


def configure_monitor(session, scale, transform):
    mode_size = (1284, 960) if scale in (.75, 1.5) else (1280, 960)
    mode = f'{mode_size[0]}x{mode_size[1]}@60'
    session.hc('eval', 'hl.monitor({output=' + json.dumps(session.output) +
               f',mode="{mode}",position="0x0",scale={scale:g},transform={transform}}})')
    monitor = evidence.until(
        lambda: (current := session.monitor()) and
        abs(current['scale'] - scale) < .001 and current['transform'] == transform and current,
        session.hypr)
    return dict(requested=dict(output=session.output, mode=mode, position='0x0',
                               scale=scale, transform=transform),
                readback=monitor, logical_extent=logical_extent(mode_size, scale, transform))


def manifest_phases(manifest, close_only=False):
    events = json.loads(manifest.read_text()).get('events', [])
    require(isinstance(events, list) and all(isinstance(event, str) for event in events),
            ('manifest events must be a string list', events))
    if close_only:
        require('close' in events, ('manifest declares no Close event', events))
        return ()
    phases = tuple(phase for phase in MAPPED_EVENT_IDS if phase in events)
    require(phases, ('manifest declares no mapped Open/Move/Resize phase', events))
    return phases


def select_phases(declared, requested=None, close_only=False):
    if requested is None:
        return tuple(declared), ()
    require(not close_only, '--phase cannot be combined with --close-only')
    requested = tuple(requested)
    require(len(set(requested)) == len(requested), ('duplicate --phase', requested))
    require(all(phase in MAPPED_EVENT_IDS for phase in requested), ('unknown --phase', requested))
    require(set(requested) <= set(declared),
            ('--phase not declared by manifest', requested, declared))
    selected = tuple(phase for phase in MAPPED_EVENT_IDS if phase in set(requested))
    excluded = tuple(phase for phase in declared if phase not in selected)
    return selected, excluded

def manifest_has_worker(declaration):
    lifecycle = declaration.get('window_lifecycle', {})
    require(isinstance(lifecycle, dict), ('window_lifecycle must be a mapping', lifecycle))
    return bool(lifecycle.get('worker'))


def paired_receipts(logs, phases, rejected=False):
    expected = set(phases)
    pending = set()
    counts = {phase: 0 for phase in MAPPED_EVENT_IDS if phase in expected}
    pattern = (r"\[hyprimate\] mapped-blur phase=(prepared|matte|fallback) "
               r"handle=(\S+) receipt=(\S+) event=(\d+)\b")
    for match in re.finditer(pattern, logs):
        outcome, handle, receipt, event = match.groups()
        event = int(event)
        phase = MAPPED_EVENT_NAMES.get(event)
        require(phase is not None, ('unexpected mapped blur event receipt', event))
        require(phase in expected, ('receipt for mapped blur phase not exercised', phase, sorted(expected)))
        key = (handle, receipt, event)
        if outcome == 'prepared':
            require(key not in pending, ('reused pending blur receipt', key))
            pending.add(key)
        else:
            wanted = 'fallback' if rejected else 'matte'
            require(outcome == wanted, ('unexpected blur outcome', outcome, phase))
            require(key in pending, ('matte without matching prepared color', key))
            pending.remove(key)
            counts[phase] += 1
    for phase in MAPPED_EVENT_IDS:
        if phase in expected:
            require(counts[phase] > 0, (phase, 'missing paired mapped blur callbacks'))
    require(not pending, ('prepared mapped blur callbacks without a stock callback', sorted(pending)))
    return counts


_BLUR_TRACE_RE = re.compile(r'\[hyprimate\] mapped-blur phase=(prepared|matte|fallback) '
                            r'handle=(\S+) receipt=(\S+) event=(\d+)\b([^\n]*)')
_WORKER_SERIAL_RE = re.compile(r'\bworker_serial=(\d+)\b')
_BEST_EFFORT_PRESENT_RE = re.compile(
    r'\[hyprimate\] window worker best-effort-present serial=(\d+) monitor=(\d+) frame=(\d+)\b([^\n]*)')
_WORKER_HANDOFF_RE = re.compile(
    r'\[hyprimate\] window worker handoff event=(\S+) serial=(\d+)\b([^\n]*)')
_HANDLE_FIELD_RE = re.compile(r'\bhandle=(\S+)')


def reject_matte_acceptance(logs, phases, worker=False, second_lifecycle=False,
                           worker_logs='', pre_second_worker_logs=None):
    # R6: the first completed pair must fall back and a later pair must matte.
    # Worker fixtures additionally prove the rejected (handle, serial) is
    # never presented/handed off while a healthy receipt is observed; worker
    # serials restart per window, so serial numbers alone never key a verdict
    # across lifecycles. No-worker fixtures must report worker_serial=0 on
    # every pair and produce no worker receipts at all: their acceptance is
    # pixel-exact native restoration (asserted in verify()) plus the healthy
    # matte pair, never worker sign-off.
    expected = set(phases)
    pending = {}
    completed = []
    for order, match in enumerate(_BLUR_TRACE_RE.finditer(logs)):
        outcome, handle, receipt, event, rest = match.groups()
        event = int(event)
        phase = MAPPED_EVENT_NAMES.get(event)
        require(phase is not None, ('unexpected mapped blur event receipt', event))
        require(phase in expected, ('receipt for mapped blur phase not exercised', phase, sorted(expected)))
        worker_match = _WORKER_SERIAL_RE.search(rest)
        require(worker_match is not None,
                ('mapped-blur trace lacks worker_serial= identity; production must '
                 'publish the worker raster serial with prepared/matte/fallback', match.group(0)))
        worker_serial = int(worker_match.group(1))
        if worker:
            require(worker_serial > 0, ('worker fixture trace has no worker serial', match.group(0)))
        else:
            require(worker_serial == 0,
                    ('no-worker fixture reported a worker serial; manifest/worker '
                     'detection and trace disagree', match.group(0)))
        key = (handle, receipt, event)
        if outcome == 'prepared':
            require(key not in pending, ('reused pending blur receipt', key))
            pending[key] = worker_serial
        else:
            require(key in pending, ('matte/fallback without matching prepared color', key))
            require(pending.pop(key) == worker_serial,
                    ('worker serial changed within a mapped blur pair', key))
            completed.append(dict(outcome=outcome, phase=phase, handle=handle,
                                  receipt=receipt, event=event,
                                  worker_serial=worker_serial, order=order))
    require(not pending, ('prepared mapped blur callbacks without a stock callback', sorted(pending)))
    rejected = [entry for entry in completed if entry['outcome'] == 'fallback']
    healthy = [entry for entry in completed if entry['outcome'] == 'matte']
    require(rejected, ('reject-matte run produced no fallback pair', completed))
    require(completed[0]['outcome'] == 'fallback',
            ('first mapped blur pair was not the rejected pair', completed[0]))
    require(healthy and healthy[0]['order'] > rejected[0]['order'],
            ('no healthy matte pair after the rejected pair', completed))
    for phase in MAPPED_EVENT_IDS:
        if phase in expected:
            require(any(entry['phase'] == phase for entry in completed),
                    (phase, 'missing mapped blur callbacks'))
    rejected_identities = {(entry['handle'], entry['worker_serial']) for entry in rejected}
    healthy_identities = {(entry['handle'], entry['worker_serial']) for entry in healthy}
    rejected_serials = {serial for _, serial in rejected_identities}
    healthy_serials = {serial for _, serial in healthy_identities}
    counts = {phase: sum(entry['phase'] == phase and entry['outcome'] == 'fallback'
                         for entry in rejected) for phase in phases}
    healthy_counts = {phase: sum(entry['phase'] == phase for entry in healthy)
                      for phase in phases}
    # Worker receipt fprintf lines go to hyprland.log (stderr), not the
    # LOG pairing stream in private-hyprland.log; parse them separately.
    receipt_source = worker_logs if worker_logs else logs
    present_matches = list(_BEST_EFFORT_PRESENT_RE.finditer(receipt_source))
    handoff_matches = list(_WORKER_HANDOFF_RE.finditer(receipt_source))
    if not worker:
        require(not present_matches and not handoff_matches,
                ('no-worker fixture produced worker receipt/handoff lines; '
                 'no worker receipts are expected from this route',
                 [match.group(0) for match in present_matches + handoff_matches]))
        return dict(mode='no-worker', worker=False, worker_receipt_signoff=False,
                    second_lifecycle=False,
                    rejected_pairs=rejected, healthy_pairs=healthy,
                    rejected_identities=sorted(rejected_identities),
                    healthy_identities=sorted(healthy_identities),
                    counts=counts, healthy_counts=healthy_counts,
                    best_effort_present_serials=[], healthy_present_serials=[],
                    rejected_handoff_serials=[], healthy_handoff_serials=[],
                    unattributed_receipts=[])
    require(not rejected_identities & healthy_identities,
            ('rejected (handle, worker serial) identity reused by a healthy pair',
             sorted(rejected_identities & healthy_identities)))
    if second_lifecycle:
        require(any(entry['handle'] != rejected[0]['handle'] for entry in healthy),
                ('no healthy matte pair from a second lifecycle handle after rejection',
                 rejected[0]['handle'], completed))
    # Attribute best-effort-present only by its explicit handle= field,
    # keyed (handle, serial). No latest-log fallback: a delayed present
    # from the rejected lifecycle can arrive after the second lifecycle
    # becomes current, and serials restart per window, so position-based
    # attribution could manufacture false proof. Handoffs have no handle
    # mapping yet: hard-deny a rejected serial in the pre-second-lifecycle
    # worker-log window only; record later unattributed handoffs, never
    # use them as sign-off.
    healthy_present = set()
    healthy_handoff = set()
    rejected_hits = []
    unattributed = []
    present_serials = set()
    for match in present_matches:
        serial = int(match.group(1))
        present_serials.add(serial)
        explicit = _HANDLE_FIELD_RE.search(match.group(4))
        if explicit is None:
            unattributed.append(['present', serial])
            continue
        identity = (explicit.group(1), serial)
        if identity in rejected_identities:
            rejected_hits.append(['present', identity[0], serial])
        elif identity in healthy_identities:
            healthy_present.add(identity)
    for match in handoff_matches:
        serial = int(match.group(2))
        explicit = _HANDLE_FIELD_RE.search(match.group(3))
        if explicit is not None:
            identity = (explicit.group(1), serial)
            if identity in rejected_identities:
                rejected_hits.append(['handoff', identity[0], serial])
            elif identity in healthy_identities:
                healthy_handoff.add(identity)
        else:
            unattributed.append(['handoff', serial])
    rejected_handoff_before_second = []
    if pre_second_worker_logs is not None:
        for match in _WORKER_HANDOFF_RE.finditer(pre_second_worker_logs):
            serial = int(match.group(2))
            if serial in rejected_serials:
                rejected_handoff_before_second.append([match.group(1), serial])
    require(not rejected_handoff_before_second,
            ('rejected worker serial was handed off before the second lifecycle',
             rejected_handoff_before_second))
    ambiguous = [entry for entry in unattributed
                 if entry[0] == 'present' and entry[1] in rejected_serials | healthy_serials]
    require(not ambiguous,
            ('best-effort-present lacks handle= key and its serial matches a '
             'rejected/healthy identity; exact handle-keyed receipts are required, '
             'latest-log attribution across lifecycles is not proof', ambiguous))
    require(not rejected_hits,
            ('rejected worker (handle, serial) was presented/handed off afterwards',
             rejected_hits))
    require(not healthy_present and not healthy_handoff,
            ('stock blurred pairs cannot authorize worker presentation or handoff',
             sorted(healthy_present), sorted(healthy_handoff)))
    # Validate that the diagnostic path was active for the rejected raster;
    # absence of a best-effort receipt alone would not establish this.
    traced_rasters = {int(serial) for serial in re.findall(
        r'window worker raster event=\S+ serial=(\d+)', receipt_source)}
    require(rejected_serials <= traced_rasters and healthy_serials & traced_rasters,
            ('worker raster trace missing from rejected or healthy pair',
             sorted(rejected_serials), sorted(traced_rasters)))
    return dict(mode='stock-blurred-worker', worker=True, worker_receipt_signoff=False,
                worker_raster_trace_active=True,
                second_lifecycle=second_lifecycle,
                rejected_pairs=rejected, healthy_pairs=healthy,
                rejected_identities=sorted(rejected_identities),
                healthy_identities=sorted(healthy_identities),
                counts=counts, healthy_counts=healthy_counts,
                best_effort_present_serials=sorted(present_serials),
                healthy_present_serials=sorted({serial for _, serial in healthy_present}),
                healthy_present_identities=sorted(healthy_present),
                attribution='exact-handle-present',
                rejected_handoff_before_second=rejected_handoff_before_second,
                healthy_handoff_serials=sorted({serial for _, serial in healthy_handoff}),
                rejected_handoff_serials=sorted({serial for _, serial in rejected_handoff_before_second}),
                serial_collisions_across_lifecycles=sorted(rejected_serials & healthy_serials),
                unattributed_receipts=unattributed)

_SECOND_STAGE_RE = re.compile(r'\[hyprimate\] mapped-blur phase=second-stage '
                              r'handle=(\S+) receipt=(\S+) stage_count=(\d+) worker_serial=(\d+)')


def second_transformer_acceptance(logs, worker=False, worker_logs=''):
    # R6 second-stage arm, independent of --reject-matte: a real second
    # transformer (diagnostics identity stage on this exact window) must be
    # rejected at the paired-blur guard before any package draw, blur pair,
    # or receipt staging for that handle. Exact native pixels are asserted
    # in verify(); here the drained traces must show stage_count >= 2 for
    # worker_serial=0, no prepared/matte/fallback pair (stale or otherwise)
    # for the rejected handle, no present/handoff naming that handle, and a
    # healthy matte from a later handle (one-shot registration consumed).
    stages = list(_SECOND_STAGE_RE.finditer(logs))
    require(stages, ('no second-stage mapped-blur rejection trace; the identity '
                     'transformer was not a real second plan stage for the owner',))
    for match in stages:
        require(int(match.group(3)) >= 2,
                ('second-stage rejection without at least two plan stages', match.group(0)))
        require(int(match.group(4)) == 0,
                ('second-stage rejection published a worker raster serial', match.group(0)))
    rejected_handles = {match.group(1) for match in stages}
    require(len(rejected_handles) == 1,
            ('second-stage rejections span multiple handles; registration is one-shot',
             sorted(rejected_handles)))
    pending = {}
    healthy_mattes = []
    for order, match in enumerate(_BLUR_TRACE_RE.finditer(logs)):
        outcome, handle, receipt, event, _rest = match.groups()
        require(handle not in rejected_handles,
                ('rejected second-stage handle produced a blur pair (stale pair)',
                 outcome, handle, receipt))
        key = (handle, receipt, event)
        if outcome == 'prepared':
            require(key not in pending, ('reused pending blur receipt', key))
            pending[key] = match.start()
        else:
            require(key in pending, ('matte/fallback without matching prepared color', key))
            del pending[key]
            if outcome == 'matte':
                healthy_mattes.append((match.start(),
                                       dict(handle=handle, receipt=receipt,
                                            event=MAPPED_EVENT_NAMES.get(int(event)),
                                            order=order)))
    require(not pending, ('healthy prepared pair without a stock callback (stale pair)',
                          sorted(pending)))
    require(healthy_mattes, ('no healthy matte pair after the second-stage rejection',))
    require(any(start > stages[-1].start() for start, _entry in healthy_mattes),
            ('no healthy matte pair after the last second-stage rejection',
             [entry for _start, entry in healthy_mattes]))
    rejected_hits = []
    unattributed = []
    present_matches = list(_BEST_EFFORT_PRESENT_RE.finditer(worker_logs))
    handoff_matches = list(_WORKER_HANDOFF_RE.finditer(worker_logs))
    if not worker:
        require(not present_matches and not handoff_matches,
                ('no-worker second-stage fixture produced worker receipt/handoff lines',
                 [m.group(0) for m in present_matches + handoff_matches]))
    for match in present_matches:
        explicit = _HANDLE_FIELD_RE.search(match.group(4))
        if explicit is None:
            unattributed.append(['present', int(match.group(1))])
        elif explicit.group(1) in rejected_handles:
            rejected_hits.append(['present', explicit.group(1), int(match.group(1))])
    for match in handoff_matches:
        explicit = _HANDLE_FIELD_RE.search(match.group(3))
        if explicit is None:
            unattributed.append(['handoff', int(match.group(2))])
        elif explicit.group(1) in rejected_handles:
            rejected_hits.append(['handoff', explicit.group(1), int(match.group(2))])
    require(not rejected_hits,
            ('rejected second-stage handle was presented/handed off afterwards',
             rejected_hits))
    return dict(mode='second-transformer', worker=worker, worker_receipt_signoff=False,
                rejected_handle=next(iter(rejected_handles)),
                second_stage_traces=[match.group(0) for match in stages],
                healthy_matte_pairs=[entry for _start, entry in healthy_mattes],
                rejected_present_or_handoff_hits=rejected_hits,
                unattributed_receipts=unattributed,
                attribution='exact-handle-present')


def verify(session, manifest, transport, style='construction', mapped_only=False,
           reject_matte=False, phases=None, scale=1, transform=0, close_only=False,
           second_transformer=False):
    declared_phases = manifest_phases(manifest, close_only)
    if phases is None:
        phases, excluded_phases = declared_phases, ()
    elif close_only:
        require(not phases, ('mapped phases cannot be combined with close_only', phases))
        phases, excluded_phases = (), ()
    else:
        phases, excluded_phases = select_phases(declared_phases, tuple(phases))
    declaration = json.loads(manifest.read_text())
    declared_events = declaration['events']
    translated_resize = 'resize' in phases and (
        declaration.get('window_lifecycle', {}).get('motion_trigger') == 'translation')
    worker_manifest = manifest_has_worker(declaration)
    # begin_mapped OPENING requires !floating, so the worker Open fixture
    # must run tiled (Construction Move/Resize keeps the floating rule).
    worker_tiled_open = worker_manifest and phases == ('open',)
    open_operations = ('open', 'shared') if worker_tiled_open else ('shared',)
    monitor_config = configure_monitor(session, scale, transform)
    logical_size = monitor_config['logical_extent']
    origin = tuple(raster_aligned(value, scale) for value in ORIGIN)
    resize_size = (500, 340)
    move_size = resize_size if 'resize' in phases else SIZE
    move_target = tuple(raster_aligned(value, scale,
                                       logical_size[index] - move_size[index] - 2)
                        for index, value in enumerate((180, 146)))
    resize_origin = move_target if 'move' in phases else origin
    if translated_resize:
        resize_origin = tuple(raster_aligned(value + 16, scale,
                                             logical_size[index] - SIZE[index] - 2)
                              for index, value in enumerate(resize_origin))
    resize_size = tuple(raster_aligned(min(value, logical_size[index] -
                                           resize_origin[index] - 2), scale)
                        for index, value in enumerate(resize_size))
    require(all(origin[index] + SIZE[index] <= logical_size[index]
                for index in range(2)), ('fixture does not fit logical output', origin, SIZE, logical_size))

    session.hc('eval', 'hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,'
               'rounding=22,shadow={enabled=false},blur={enabled=true,size=3,passes=2}}})')
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false})')
    session.hc('eval', f'hl.window_rule({{name="{IDENT}",'
               f'match={{title="^PaperEvidence-{IDENT}$"}},'
               f'float={str(not worker_tiled_open).lower()},move="{origin[0]} {origin[1]}",no_blur=false,no_screen_share=false}})')
    manifest_text = json.dumps(str(manifest))
    if style == 'construction':
        parameters_value = {'transport': TRANSPORT[transport]}
    elif style == 'liquid':
        parameters_value = {'natural_timing': False}
    else:
        parameters_value = {}
    parameters = json.dumps(parameters_value, separators=(',', ':'))
    parameters_option = json.dumps(parameters)
    event_names = set(phases)

    def configure_profile(close_enabled=None):
        if close_enabled is None:
            close_enabled = close_only or (not mapped_only and 'close' in declared_events)
        move_enabled = 'move' in event_names
        motion_enabled = move_enabled or 'resize' in event_names

        def event(effect_enabled, duration, include_enabled):
            fields = []
            if include_enabled:
                fields.append('enabled=' + str(effect_enabled).lower())
            fields.append('effect=' + manifest_text if effect_enabled else 'effect=""')
            fields.extend((f'effect_duration={duration}',
                           'effect_parameters=' + parameters_option))
            return ','.join(fields)

        opening = event('open' in event_names, 1400, True)
        closing = event(close_enabled, 1400, True)
        moving = event(move_enabled, 10000, False)
        resizing = event('resize' in event_names, 10000, False)
        window = ('enabled=true,style=' + json.dumps(style) +
                  ',movement={enabled=' + str(motion_enabled).lower() + '},' +
                  'open={' + opening + '},close={' + closing + '},' +
                  'move={' + moving + '},resize={' + resizing + '}')
        session.hc('eval', 'hl.config({plugin={hyprimate={workspace={enabled=false},window={' +
                   window + '}}}})')
        require(not session.hc('configerrors').strip(), f'{style} blur settings rejected')
        expected_effects = {
            'open': str(manifest) if 'open' in event_names else '',
            'close': str(manifest) if close_enabled else '',
            'move': str(manifest) if move_enabled else '',
            'resize': str(manifest) if 'resize' in event_names else '',
        }
        for event_name, expected in expected_effects.items():
            key = f'plugin:hyprimate:window:{event_name}:effect'
            value = json.loads(session.hc('-j', 'getoption', key))
            require(value.get('str', '') == expected, ('setting not applied', key, value))
            parameter_key = f'plugin:hyprimate:window:{event_name}:effect_parameters'
            parameter_value = session.hc('getoption', parameter_key)
            require(f'str: {parameters}' in parameter_value.splitlines(),
                    ('effect parameters not applied', event_name, parameter_value))
        for event_name, expected in (('open', 'open' in event_names),
                                     ('close', close_enabled)):
            key = f'plugin:hyprimate:window:{event_name}:enabled'
            value = json.loads(session.hc('-j', 'getoption', key))
            actual = value.get('bool', value.get('int'))
            require(actual == expected, ('event enable setting not applied', key, value))
        movement = json.loads(session.hc(
            '-j', 'getoption', 'plugin:hyprimate:window:movement:enabled'))
        require(movement.get('bool', movement.get('int')) == motion_enabled,
                ('movement enable setting not applied', movement))
        for key, expected in [('decoration:blur:enabled', True),
                              ('plugin:hyprimate:window:style', style)]:
            value = json.loads(session.hc('-j', 'getoption', key))
            actual = value.get('str') if isinstance(expected, str) else value.get('bool', value.get('int'))
            require(actual == expected, ('setting not applied', key, value))
        for key in ('decoration:active_opacity', 'decoration:inactive_opacity'):
            value = json.loads(session.hc('-j', 'getoption', key))
            require(abs(value.get('float', -1) - .82) < 1e-5,
                    ('opacity not applied', key, value))

    configure_profile()
    background = stable_wallpaper(session)
    native_reference = None
    if reject_matte or second_transformer or style == 'burn':
        session.hc('eval', 'hl.config({plugin={hyprimate={window={enabled=false}}}})')
        session.open(IDENT, image=True)
        time.sleep(.25)
        native_reference = session.snap('native-reference')
        require(native_reference.size == background.size,
                ('native reference raster changed', native_reference.size, background.size))
        session.close(IDENT)
        evidence.until(lambda: not ImageChops.difference(
            session.snap('reference-closed'), background).getbbox(), session.hypr)
        session.hc('eval', 'hl.config({plugin={hyprimate={window={enabled=true}}}})')

    def erased(label):
        def same():
            frame = session.snap(label)
            return frame if not ImageChops.difference(frame, background).getbbox() else None

        return evidence.until(same, session.hypr)

    def resize_fixture(item, start_origin):
        for index in range(1, 9):
            width = SIZE[0] + (resize_size[0] - SIZE[0]) * index // 8
            height = SIZE[1] + (resize_size[1] - SIZE[1]) * index // 8
            code = (f'assert(hl.dispatch(hl.dsp.window.resize({{x={width},y={height},'
                    f'relative=false,window="address:{item["address"]}"}})).ok)')
            if translated_resize:
                x = start_origin[0] + (resize_origin[0] - start_origin[0]) * index // 8
                y = start_origin[1] + (resize_origin[1] - start_origin[1]) * index // 8
                code += (f'; assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},'
                         f'relative=false,window="address:{item["address"]}"}})).ok)')
            session.hc('eval', code)
            time.sleep(.045)

    def protected_source_probe():
        configure_profile(close_enabled=close_only)
        session.hc('hyprimate:profile', 'start')
        protected = session.open('protected', image=True)
        selector = 'address:' + protected['address']
        protection = session.hc('getprop', selector, 'no_screen_share')
        require(protection == 'true', ('protected fixture lacks live no_screen_share', protection))
        require(tuple(protected['at']) == origin and tuple(protected['size']) == SIZE,
                ('unexpected protected fixture geometry', protected, origin))
        if 'move' in event_names:
            for index in range(1, 9):
                x = origin[0] + (move_target[0] - origin[0]) * index // 8
                y = origin[1] + (move_target[1] - origin[1]) * index // 8
                session.move(protected, x, y)
                time.sleep(.045)
        if 'resize' in event_names:
            resize_fixture(protected, move_target if 'move' in event_names else origin)
        time.sleep(1.8)
        protected_frame = session.snap('protected-active')
        require(protected_frame.size == background.size,
                ('protected screenshot raster changed', protected_frame.size, background.size))
        require(session.hc('getprop', selector, 'no_screen_share') == 'true',
                'protected source lost live no_screen_share protection')
        session.close('protected')
        report = profile(session, 'stop')
        evidence.save(session.out / 'protected-profile.json', report)
        draws = sum(count_frames(report, operation, 'shader')
                    for operation in ('open', 'move', 'resize', 'shared', 'close'))
        require(draws == 0, ('protected source reached a package shader', draws, report))
        erased('protected-erased')
        configure_profile()
        return dict(no_screen_share_readback=protection, shader_draws=draws,
                    active_screenshot='protected-active.png', profile='protected-profile.json',
                    exact_background_erase=True)

    protected = protected_source_probe()
    start_offset = session.instance_log.stat().st_size
    worker_receipt_offset = ((session.out / 'hyprland.log').stat().st_size
                             if (session.out / 'hyprland.log').exists() else 0)
    second_worker_receipt_offset = None
    counts = {}
    observed = {}

    def finish(label, expect_no_draw=False):
        report = profile(session, 'stop')
        evidence.save(session.out / (label + '-profile.json'), report)
        operations = ('close',) if label == 'close' else ('shared', label)
        drawn = sum(count_frames(report, operation, 'shader') for operation in operations)
        if expect_no_draw:
            require(drawn == 0,
                    (label, 'package published a draw for the second-stage-rejected lifecycle',
                     report))
            observed.setdefault(label, {}).update(second_stage_rejected_shader_draws=0)
            return
        require(drawn > 0, (label, 'missing owning package draw', report))
        counts[label] = counts.get(label, 0) + drawn
        require(not sum(count_frames(report, operation, style) for operation in operations),
                (label, f'built-in {style} substituted for package', report))

    def require_native_restoration(label):
        # Capture the rejected pair before disabling the plugin for its reference.
        actual = session.snap(label + '-native-restored')
        session.hc('eval', 'hl.config({plugin={hyprimate={window={enabled=false}}}})')
        time.sleep(.25)
        reference = session.snap(label + '-native-reference')
        session.hc('eval', 'hl.config({plugin={hyprimate={window={enabled=true}}}})')
        require(not ImageChops.difference(actual, reference).getbbox(),
                (label, 'rejected pair did not restore native presentation exactly'))
        observed[label]['exact_native_restoration'] = True

    # --reject-matte rejects only the first pair; later pairs are the healthy
    # control. Native restoration is therefore asserted exactly once, at the
    # first exercised mapped phase, not at every phase.
    rejection_pending = reject_matte or second_transformer
    second_lifecycle = None
    second_transformer_lifecycle = None

    def restore_rejected_once(label):
        nonlocal rejection_pending
        if rejection_pending:
            rejection_pending = False
            require_native_restoration(label)

    item = None
    if 'open' in event_names:
        session.hc('hyprimate:profile', 'start')
        item = session.open(IDENT, image=True)
        opened_at = time.monotonic()
        if style != 'liquid' and not worker_tiled_open:
            require(tuple(item['at']) == origin and tuple(item['size']) == SIZE,
                    ('unexpected initial geometry', item, origin))
        if worker_tiled_open:
            observed['open'] = dict(tiled_worker_open=True, floating=False,
                                    actual_origin=tuple(item['at']),
                                    actual_size=tuple(item['size']))
        if not second_transformer:
            evidence.until(lambda: any(count_frames(profile(session, 'report'), operation, 'shader') > 0
                                       for operation in open_operations),
                           session.hypr)
        opening = None
        # Sample within the configured 1400ms Open interval, not at one instant.
        while time.monotonic() - opened_at < 1.4:
            candidate = session.snap('open-active')
            require(candidate.size == background.size,
                    ('Open screenshot raster changed', candidate.size, background.size))
            if ImageChops.difference(candidate, background).getbbox():
                opening = candidate
                break
            time.sleep(.05)
        require(opening is not None,
                'blurred Open has no visible pixels within its configured animation interval')
        if rejection_pending:
            # The rejected Open pair must already present native pixels; the
            # settle below also gives any delayed present its chance to land,
            # which the drained-log receipt assertions then check by serial.
            rejection_pending = False
            evidence.until(lambda: not ImageChops.difference(
                session.snap('native-restored'), native_reference).getbbox(), session.hypr)
            observed.setdefault('open', {}).update(exact_native_restoration=True)
        time.sleep(1.8)
        session.snap('open-settled')
        if style == 'liquid':
            item = evidence.until(
                lambda: (current := session.lookup(IDENT)) and
                tuple(current['at']) == origin and tuple(current['size']) == SIZE and current,
                session.hypr)
        finish('open', expect_no_draw=second_transformer)
    else:
        item = session.open(IDENT, image=True)
        if style == 'liquid':
            item = evidence.until(
                lambda: (current := session.lookup(IDENT)) and
                tuple(current['at']) == origin and tuple(current['size']) == SIZE and current,
                session.hypr)
        else:
            require(tuple(item['at']) == origin and tuple(item['size']) == SIZE,
                    ('unexpected setup geometry', item, origin))
        time.sleep(.65)

    if 'move' in event_names:
        session.hc('hyprimate:profile', 'start')
        for index in range(1, 9):
            x = origin[0] + (move_target[0] - origin[0]) * index // 8
            y = origin[1] + (move_target[1] - origin[1]) * index // 8
            session.move(item, x, y)
            time.sleep(.045)
        item = session.lookup(IDENT)
        require(item and tuple(item['at']) == move_target,
                ('Move did not reach requested logical pose', move_target, item))
        shot = session.snap('move-active')
        require(shot.size == background.size, ('Move screenshot raster changed', shot.size, background.size))
        bounds = ImageChops.difference(shot, background).getbbox()
        require(bounds and 0 <= bounds[0] < bounds[2] <= shot.width and
                0 <= bounds[1] < bounds[3] <= shot.height,
                ('Move missing or invalid output raster bounds', bounds, shot.size))
        observed['move'] = dict(active_bounds=bounds, screenshot_size=shot.size,
                                logical_origin=tuple(item['at']), logical_size=tuple(item['size']),
                                expected_fixture_raster_bounds=tuple(
                                    round(value * scale) for value in
                                    (move_target[0], move_target[1],
                                     move_target[0] + SIZE[0], move_target[1] + SIZE[1])))
        time.sleep(1.4)
        restore_rejected_once('move')
        finish('move')

    if 'resize' in event_names:
        if translated_resize:
            # End retained Move before testing a new translation-triggered Resize.
            session.hc('eval', 'hl.config({plugin={hyprimate={window={movement={enabled=false}}}}})')
            session.hc('eval', 'hl.config({plugin={hyprimate={window={movement={enabled=true}}}}})')
        session.hc('hyprimate:profile', 'start')
        resize_fixture(item, tuple(item['at']))
        item = session.lookup(IDENT)
        require(item and tuple(item['size']) == resize_size,
                ('Resize did not reach requested logical extent', resize_size, item))
        require(not translated_resize or tuple(item['at']) == resize_origin,
                ('Resize did not include the required translation', resize_origin, item))
        shot = session.snap('resize-active')
        require(shot.size == background.size,
                ('Resize screenshot raster changed', shot.size, background.size))
        bounds = ImageChops.difference(shot, background).getbbox()
        require(bounds and 0 <= bounds[0] < bounds[2] <= shot.width and
                0 <= bounds[1] < bounds[3] <= shot.height,
                ('Resize missing or invalid output raster bounds', bounds, shot.size))
        observed['resize'] = dict(active_bounds=bounds, screenshot_size=shot.size,
                                  logical_origin=tuple(item['at']), logical_size=tuple(item['size']),
                                  translation_triggered=translated_resize,
                                  expected_fixture_raster_bounds=tuple(
                                      round(value * scale) for value in
                                      (item['at'][0], item['at'][1],
                                       item['at'][0] + resize_size[0],
                                       item['at'][1] + resize_size[1])))
        time.sleep(1.4)
        restore_rejected_once('resize')
        finish('resize')

    if mapped_only:
        session.hc('eval', 'hl.config({plugin={hyprimate={window={close={enabled=false,effect=""}}}}})')
    else:
        session.hc('hyprimate:profile', 'start')
    session.close(IDENT)
    close_bounds = None
    if not mapped_only:
        time.sleep(.35)
        close = session.snap('close-active')
        close_bounds = ImageChops.difference(close, background).getbbox()
        require(close_bounds, 'blurred Close has no visible pixels')
    erased('closed')
    if reject_matte and worker_manifest and phases == ('open',):
        # Worker route (Paper: Open/Close only): the healthy control is a new
        # Open window/lifecycle after the one-shot rejection, not later frames
        # of the rejected lifecycle. That lifecycle gets its own handle while
        # worker serials restart, which is exactly the collision the receipt
        # acceptance keys on (handle, serial). The first window is already
        # closed and erased above, so lifecycles never overlap.
        session.hc('hyprimate:profile', 'start')
        second_worker_receipt_offset = ((session.out / 'hyprland.log').stat().st_size
                                        if (session.out / 'hyprland.log').exists() else None)
        second = session.open(IDENT, image=True)
        if style != 'liquid' and not worker_tiled_open:
            require(tuple(second['at']) == origin and tuple(second['size']) == SIZE,
                    ('unexpected second-lifecycle geometry', second, origin))
        evidence.until(lambda: any(count_frames(profile(session, 'report'), operation, 'shader') > 0
                                   for operation in open_operations),
                       session.hypr)
        time.sleep(1.8)
        settled = session.snap('open-second-settled')
        require(settled.size == background.size,
                ('second Open screenshot raster changed', settled.size, background.size))
        require(ImageChops.difference(settled, background).getbbox(),
                'second healthy Open lifecycle has no visible pixels')
        finish('open')
        session.close(IDENT)
        erased('open-second-closed')
        second_lifecycle = dict(after_rejection_close=True,
                                settled_screenshot='open-second-settled.png',
                                exact_background_erase=True,
                                tiled_worker_open=worker_tiled_open,
                                actual_origin=tuple(second['at']),
                                actual_size=tuple(second['size']))
    if second_transformer:
        # Healthy arm: one-shot registration was consumed by the rejected
        # lifecycle, so this later Open handle plans a single stage and must
        # matte through the ordinary paired-blur path.
        session.hc('hyprimate:profile', 'start')
        healthy = session.open(IDENT, image=True)
        if style != 'liquid' and not worker_tiled_open:
            require(tuple(healthy['at']) == origin and tuple(healthy['size']) == SIZE,
                    ('unexpected healthy-arm geometry', healthy, origin))
        evidence.until(lambda: any(count_frames(profile(session, 'report'), operation, 'shader') > 0
                                   for operation in open_operations),
                       session.hypr)
        time.sleep(1.8)
        settled = session.snap('open-second-stage-healthy-settled')
        require(settled.size == background.size,
                ('healthy-arm screenshot raster changed', settled.size, background.size))
        require(ImageChops.difference(settled, background).getbbox(),
                'healthy-arm Open lifecycle has no visible pixels')
        finish('open')
        session.close(IDENT)
        erased('open-second-stage-healthy-closed')
        second_transformer_lifecycle = dict(after_rejection_close=True,
                                            settled_screenshot='open-second-stage-healthy-settled.png',
                                            exact_background_erase=True,
                                            tiled_worker_open=worker_tiled_open,
                                            actual_origin=tuple(healthy['at']),
                                            actual_size=tuple(healthy['size']))
    if not mapped_only:
        finish('close')
    return dict(manifest=str(manifest), manifest_events=declared_events,
                manifest_mapped_phases=list(declared_phases),
                exercised_mapped_phases=list(phases),
                excluded_mapped_phases=list(excluded_phases),
                phase_coverage='explicit-phase-filter' if excluded_phases else 'full-manifest-default',
                tiled_worker_open=worker_tiled_open, disabled_mapped_phases=[
                    phase for phase in MAPPED_EVENT_IDS if phase not in event_names],
                transport=transport, counts=counts, move_resize=observed,
                mapped_only=mapped_only, close_only=close_only, reject_matte=reject_matte,
                reject_matte_worker=worker_manifest,
                second_open_lifecycle=second_lifecycle,
                second_transformer=second_transformer,
                second_transformer_healthy_lifecycle=second_transformer_lifecycle,
                _receipt_offset=start_offset,
                _worker_receipt_offset=worker_receipt_offset,
                _second_worker_receipt_offset=second_worker_receipt_offset,
                native_reference_captured=native_reference is not None,
                protected_source=protected, close_active_bounds=close_bounds,
                exact_background_erase=True, blur_enabled=True, opacity=.82, rounding=22,
                monitor=monitor_config, scale=scale, transform=transform,
                screenshot_capture='normal full-output screenshots via Session.snap/grim',
                capture_rerender_eligibility='not evaluated; output screenshots are not source re-render evidence',
                version=json.loads(session.hc('-j', 'version')),
                limitations=["Callback pairing and Close submission do not establish exact scene acceptance.",
                             "No phase-matched blur or dynamic pre-blur alpha comparison.",
                             "Capture re-render eligibility was not tested."])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--render-node', type=Path, default=None,
                        help='optional explicit DRM render node; defaults to the compositor GPU')
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--transport', choices=tuple(TRANSPORT), default='crew_carry')
    parser.add_argument('--style', choices=STYLE_OPTIONS, default='construction')
    parser.add_argument('--phase', action='append', choices=('open', 'move', 'resize'), default=None,
                        help='repeatable mapped phase to exercise; default: every manifest-declared mapped phase. Declared-but-unselected phases are recorded as excluded, not silently dropped')
    parser.add_argument('--scale', type=float, choices=SCALES, default=1)
    parser.add_argument('--transform', type=int, choices=range(8), default=0)
    parser.add_argument('--mapped-only', action='store_true',
                        help='use ordinary Close for cleanup; default for Burn, Liquid, Cloth, and Paper')
    parser.add_argument('--close-only', action='store_true',
                        help='exercise a fresh package Close after ordinary compositor Open')
    parser.add_argument('--reject-matte', action='store_true',
                        help='reject only the first mapped matte diagnostically; require native restoration and a later healthy pair (worker manifests: a second healthy Open lifecycle whose (handle, serial) receipts are non-vacuous and rejected (handle, serial) is never presented/handed off; no-worker manifests: worker_serial=0 with no worker receipts expected)')
    parser.add_argument('--second-transformer', action='store_true',
                        help='diagnostics arm: register one identity transformer on the exact fixture window so the paired-blur plan has a real second stage; require stage_count>=2 owner rejection, pixel-exact native restoration, no pair/receipt/handoff for the rejected handle, then a healthy matte from a later Open handle. Scoped to --phase open; independent of --reject-matte')
    args = parser.parse_args()
    require(not args.close_only or not (args.mapped_only or args.reject_matte),
            '--close-only cannot be combined with mapped-only or matte rejection')
    require(not args.phase or not args.close_only,
            '--phase cannot be combined with --close-only')
    mapped_only = not args.close_only and (
        args.mapped_only or args.style == 'burn' or args.style in NEW_MAPPED_PROFILES)
    require(not args.reject_matte or mapped_only, '--reject-matte requires --mapped-only')
    require(not args.second_transformer or mapped_only, '--second-transformer requires --mapped-only')
    require(not args.second_transformer or not (args.reject_matte or args.close_only),
            '--second-transformer cannot be combined with --reject-matte or --close-only')
    require(args.render_node is None or args.render_node.is_char_device(), 'expected DRM render node')
    manifest = args.manifest.resolve(strict=True)
    if not manifest.is_file():
        parser.error('expected a package manifest file')
    try:
        declared_phases = manifest_phases(manifest, args.close_only)
        phases, excluded_phases = select_phases(declared_phases, args.phase, args.close_only)
    except (OSError, json.JSONDecodeError, RuntimeError) as error:
        parser.error(str(error))
    require(not args.second_transformer or phases == ('open',),
            '--second-transformer is scoped to --phase open')
    plugin = args.plugin.resolve(strict=True)
    child_env = {'HYPRIMATE_MAPPED_BLUR_TRACE': '1'}
    if args.reject_matte:
        child_env['HYPRIMATE_MAPPED_BLUR_REJECT_MATTE'] = '1'
        # Worker receipt/handoff serial lines are the R6 late-present oracle.
        child_env['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
    if args.second_transformer:
        child_env['HYPRIMATE_MAPPED_BLUR_SECOND_TRANSFORMER'] = SECOND_TRANSFORMER_TITLE
        # Receipt/handoff lines are the wrongly-staged oracle for this handle.
        child_env['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
    result = evidence.session_run(
        args.output.resolve(), plugin,
        args.render_node.resolve(strict=True) if args.render_node is not None else None, 'native',
        lambda session: verify(session, manifest, args.transport, args.style, mapped_only,
                                args.reject_matte, phases, args.scale, args.transform, args.close_only,
                                second_transformer=args.second_transformer),
        compute=False, child_env=child_env)
    # Validate complete receipts only after cleanup drains the compositor logger.
    with (args.output / 'private-hyprland.log').open('rb') as stream:
        stream.seek(result.pop('_receipt_offset'))
        logs = stream.read().decode(errors='replace')
    worker_receipt_offset = result.pop('_worker_receipt_offset', 0)
    second_worker_receipt_offset = result.pop('_second_worker_receipt_offset', None)
    worker_logs = ''
    pre_second_worker_logs = None
    worker_log_path = args.output / 'hyprland.log'
    if worker_log_path.is_file():
        raw_worker_logs = worker_log_path.read_bytes()
        worker_logs = raw_worker_logs[worker_receipt_offset:].decode(errors='replace')
        if second_worker_receipt_offset is not None:
            pre_second_worker_logs = raw_worker_logs[
                worker_receipt_offset:second_worker_receipt_offset].decode(errors='replace')
    if not args.reject_matte and not args.second_transformer:
        require('using native fallback' not in logs, 'unexpected package fallback')
    if args.second_transformer:
        worker = manifest_has_worker(json.loads(manifest.read_text()))
        acceptance = second_transformer_acceptance(
            logs, worker=worker, worker_logs=worker_logs)
        result['second_transformer_acceptance'] = acceptance
        result['limitations'].append(
            'Second-stage rejection is asserted by the drained stage_count trace, '
            'pixel-exact native restoration in verify(), and handle-keyed absence of '
            'present/handoff lines; it is not worker-receipt sign-off.')
        result['paired_mapped_callbacks'] = None
        result['native_repair_callbacks'] = None
    elif args.reject_matte:
        # Whole drained log: a rejected serial confirmed by any present after
        # this point (including after Close) fails the acceptance.
        worker = manifest_has_worker(json.loads(manifest.read_text()))
        acceptance = reject_matte_acceptance(
            logs, phases, worker=worker, second_lifecycle=worker and phases == ('open',),
            worker_logs=worker_logs, pre_second_worker_logs=pre_second_worker_logs)
        result['mapped_blur_rejection_acceptance'] = acceptance
        if worker:
            result['limitations'].append(
                'Healthy mattes confirm the paired callback only; stock denies blurred worker '
                'present receipts and predecessor handoff, even for healthy pairs.')
        result['paired_mapped_callbacks'] = None
        result['native_repair_callbacks'] = acceptance['counts']
    else:
        pairs = paired_receipts(logs, phases) if phases else None
        result['paired_mapped_callbacks'] = pairs
        result['native_repair_callbacks'] = None
    if not mapped_only:
        policy = json.loads(manifest.read_text()).get('window_lifecycle', {}).get('close_blur', 'posed')
        routes = [line for line in logs.splitlines() if 'shader close blur queued:' in line]
        require(any(f'shader close blur queued: {policy}' in line for line in routes),
                ('missing compositor-owned Close blur receipt', policy, routes))
        result['close_blur_routes'] = routes
    result['requested_mapped_phases'] = list(args.phase) if args.phase else None
    result['manifest_mapped_phases'] = list(declared_phases)
    result['excluded_mapped_phases'] = list(excluded_phases)
    result['phase_coverage'] = 'explicit-phase-filter' if args.phase else 'full-manifest-default'
    if excluded_phases:
        result['limitations'].append(
            'Explicit --phase filter excluded manifest-declared mapped phase(s) '
            f'{list(excluded_phases)}; those phases were not exercised or asserted.')
    evidence.save(args.output / 'observations.json', result)
    print(f'{args.style.title()} blur evidence written to {args.output}')


if __name__ == '__main__':
    main()
