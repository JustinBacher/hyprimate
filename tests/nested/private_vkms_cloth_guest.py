#!/usr/bin/env python3
"""Sample stock-default Cloth on isolated guest vkms and Mesa GLES 3.0.

Snapshots are not continuous video and cannot establish gap-free presentation or
scene-accepted handoff continuity. The stock compositor has no exact scene receipt.
"""
import json
import os
from pathlib import Path
import sys
import time

sys.path.insert(0, '/mnt/project/tests/nested')
from PIL import ImageChops, ImageStat
import compute_evidence as evidence
import cloth_transition_evidence as cloth
from cube_package_evidence import configure
from private_vkms_liquid_guest import require_mesa
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import ORIGIN, SIZE, stable_wallpaper

OUT = Path('/evidence')
PLUGIN = Path('/mnt/artifacts/hyprimate.so')
IDENT = cloth.IDENT


class GuestDrmSession(evidence.DrmSession):
    def wrap_argv(self, argv):
        return argv


def select(session, opening, movement, closing):
    # Select the installed bundles, but extend the windows for software sampling.
    configure(session, 'workspace={enabled=false},window={enabled=true,style="cloth",'
              f'open={{enabled={str(opening).lower()},options={{cloth={{duration=1800}}}}}},'
              f'close={{enabled={str(closing).lower()},options={{cloth={{duration=1400}}}}}},'
              f'movement={{enabled={str(movement).lower()}}},'
              'move={effect_duration=12000},resize={effect_duration=12000}}')


def difference(a, b):
    return sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3


def raster_serials(session, event, offset):
    trace = (session.out / 'hyprland.log').read_text(errors='replace')[offset:]
    return [int(match[2]) for match in cloth.RASTER.finditer(trace) if match[1] == event]


def wait_erased(session, label, background):
    def erased():
        image = session.snap(label)
        return image if ImageChops.difference(image, background).getbbox() is None else None
    evidence.until(erased, session.hypr)


def run_case(session, case, fade):
    label = f'{case}-fade-{int(fade)}'
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               f'hl.animation({{leaf="fade",enabled={str(fade).lower()},speed=20,bezier="liquidLinear"}}); '
               'hl.config({decoration={blur={enabled=false}}})')
    tiled_open = case in ('open', 'interrupted')
    session.hc('eval', 'hl.config({general={gaps_out=' + ('170' if tiled_open else '20') + '}})')
    rule = 'float=false' if tiled_open else 'float=true,move="96 96"'
    session.hc('eval', f'hl.window_rule({{name="cloth-evidence-fixture",'
               f'match={{title="^PaperEvidence-{IDENT}$"}},{rule}}})')
    select(session, False, False, False)
    background = stable_wallpaper(session)
    client = session.open(IDENT, image=True)
    if tiled_open:
        require(not client['floating'], (label, 'Open fixture must be tiled', client))
    else:
        require(tuple(client['at']) == ORIGIN and tuple(client['size']) == SIZE, (label, client))
    time.sleep(.7)
    flat = session.snap(label + '-flat')
    require(difference(flat, background) > .1, (label, 'flat source not visible'))
    if case in ('move', 'resize'):
        at, size = ((cloth.MOVE_END, SIZE) if case == 'move' else (cloth.RESIZE_AT, cloth.RESIZED))
        cloth.geometry(session, client, at, size)
        time.sleep(.5)
        flat = session.snap(label + '-final-flat')
        cloth.geometry(session, client, ORIGIN, SIZE)
        time.sleep(.5)
    if case in ('open', 'interrupted'):
        session.close(IDENT)
        wait_erased(session, label + '-initial-erased', background)
        select(session, True, False, True)
    else:
        select(session, False, case in ('move', 'resize'), True)
    trace = session.out / 'hyprland.log'
    offset = len(trace.read_text(errors='replace'))
    profile(session, 'start')
    nonflat_sample = None
    if case in ('open', 'interrupted'):
        client = session.open(IDENT, image=True)
        require(not client['floating'], (label, 'Open fixture must remain tiled', client))
        event = 'open'
    elif case == 'move':
        event = 'move'
        for step in range(1, 15):
            session.move(client, *(round(a + (b - a) * step / 14)
                                   for a, b in zip(ORIGIN, cloth.MOVE_END)))
            time.sleep(.035)
    elif case == 'resize':
        event = 'resize'
        for step in range(1, 9):
            location = tuple(round(a + (b - a) * step / 8) for a, b in zip(ORIGIN, cloth.RESIZE_AT))
            size = tuple(round(a + (b - a) * step / 8) for a, b in zip(SIZE, cloth.RESIZED))
            cloth.geometry(session, client, location, size)
            time.sleep(.04)
    else:
        event = 'close'
    if event != 'close':
        evidence.until(lambda: raster_serials(session, event, offset), session.hypr)
        def visible():
            image = session.snap(label + '-active')
            return image if difference(image, background) > .1 and (
                event != 'open' or difference(image, flat) > .01) else None

        active = evidence.until(visible, session.hypr)
        nonflat_sample = difference(active, flat) > .01
        if case == 'open':
            time.sleep(2.0)
    session.close(IDENT)
    samples = []
    started = time.monotonic()
    while time.monotonic() - started < 2.5:
        image = session.snap(f'{label}-close-{len(samples):02d}')
        samples.append({'seconds': round(time.monotonic() - started, 3),
                        'background_difference': difference(image, background)})
        time.sleep(.15)
    wait_erased(session, label + '-erased', background)
    report = profile(session, 'stop')
    evidence.save(session.out / (label + '-profile.json'), report)
    rasters = {name: raster_serials(session, name, offset) for name in ('open', 'move', 'resize', 'close')}
    if case == 'fresh':
        require(rasters['close'], (label, 'no Close worker raster', report))
        require(any(sample['background_difference'] > .1 for sample in samples),
                (label, 'no visible Close sample', samples))
    log = trace.read_text(errors='replace')[offset:]
    require(not any(row['domain'] == 'window' and row['style'] == 'cloth' and
                    row['drawn_frames'] for row in report['styles']), (label, 'native fallback used'))
    result = {'case': case, 'fade': fade, 'rasters': rasters, 'samples': samples,
            'nonflat_sample': nonflat_sample,
            'draws': {name: count_frames(report, name, 'shader') for name in rasters},
            'scene_receipt_unavailable': 'window worker scene receipt unavailable' in log,
            'handoff_serials': [int(m[2]) for m in cloth.HANDOFF.finditer(log)],
            'exact_erasure': True}
    evidence.save(session.out / (label + '-result.json'), result)
    return result


def protected_case(session):
    select(session, True, False, True)
    private = session.open('protected', image=True)
    require(session.hc('getprop', 'address:' + private['address'], 'no_screen_share') == 'true',
            'protected fixture rule missing')
    time.sleep(.4)
    image = session.snap('protected-capture')
    mean = sum(ImageStat.Stat(image.crop(evidence.client_box(private))).mean) / 3
    require(mean <= 140, ('protected source visible in screencopy', mean))
    session.close('protected')
    time.sleep(2.0)
    return {'no_screen_share': True, 'capture_mean': mean,
            'scope': 'screencopy protection only; not a direct scanout privacy proof'}


def verify(session):
    monitor = session.monitor()
    require(monitor['scale'] == 1 and monitor['transform'] == 0, monitor)
    observations = [run_case(session, case, fade) for fade in (False, True)
                    for case in ('open', 'move', 'resize', 'interrupted', 'fresh')]
    return {'monitor': monitor, 'observations': observations,
            'protection': protected_case(session),
            'limitations': ['periodic snapshots cannot exclude intermediate gaps',
                            'stock scene receipts do not establish accepted-pose continuity',
                            'software vkms is not physical GPU or display evidence']}

def main():
    if list(Path('/dev/input').glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
    root = Path('/mnt/cloth-mode').read_text().strip()
    target = Path(root)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.symlink_to('/mnt/artifacts/cloth', target_is_directory=True)
    evidence.DrmSession = GuestDrmSession
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    os.environ['HYPRIMATE_WINDOW_WORKER_RECEIPT_TRACE'] = '1'
    os.environ.pop('HYPRIMATE_WINDOW_WORKER_RECEIPT_DUAL', None)
    output = OUT / 'cloth-stock'
    result = evidence.session_run(output, PLUGIN, None, 'native', verify, es30=True, compute=False)
    require_mesa(result, output)
    evidence.save(output / 'observations.json', result)
    print('HYPR_CLOTH_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
