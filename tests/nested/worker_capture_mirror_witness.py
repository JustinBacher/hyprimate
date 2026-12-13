#!/usr/bin/env python3
"""Private stock worker capture and mirror revocation witnesses.

The selected GPU runs isolated with a headless output. Both predecessor and
protected observations use output screencopy; this is not an independent
display witness. The mirror case establishes a headless mirror edge before
revocation. No exact receipt, replay advancement, first mirror image, ordinary
display, or other transport claim is made.
"""
import argparse
import json
from pathlib import Path
import time

from PIL import ImageChops

import compute_evidence as evidence
import smoke_gpu_session as gpu
from retained_close_recenter_witness import MARKS, mean, patch, require
import worker_handoff_witness as worker


DESTINATION = 'worker-mirror'


def mirrored(session):
    rows = {row['name']: row for row in json.loads(session.hc('-j', 'monitors', 'all'))}
    source = rows.get(session.output)
    target = rows.get(DESTINATION)
    return rows if source and target and str(target.get('mirrorOf')) == str(source['id']) else None


def verify(session, manifests, mirror):
    # Long enough to induce the transport boundary while the worker is active.
    worker.DURATION_MS = 12000
    background = worker.setup(session)
    worker.configure_case(session, manifests, 'move-close')
    client = session.open('handoff-move-close', evidence_marks=MARKS)
    placed = session.lookup('handoff-move-close')
    require(placed and placed.get('floating') and tuple(placed['at']) == worker.ORIGIN,
            ('worker owner placement not established', placed))
    motion_started = time.monotonic()
    session.move(client, 300, 200)
    evidence.until(lambda: (item := session.lookup('handoff-move-close')) and
                   tuple(item['at']) == (300, 200), session.hypr)
    box = (300, 200, worker.W, worker.H)
    _, _, alpha, hits = worker.poll_predecessor(session, 'capture-move', [box])
    require(hits >= 3 and alpha >= worker.ALPHA_MIN_PREDECESSOR,
            ('no active worker predecessor', alpha, hits))
    session.snap('inner-before-protection')

    mirror_rows = None
    if mirror:
        require(session.hc('output', 'create', 'headless', DESTINATION) == 'ok',
                'headless mirror output creation failed')
        session.hc('eval', f'hl.monitor({{output={json.dumps(DESTINATION)},mode="1280x960@60",'
                   f'position="1280x0",scale=1,mirror={json.dumps(session.output)}}})')
        mirror_rows = evidence.until(lambda: mirrored(session), session.hypr)

    try:
        address = 'address:' + client['address']
        before_revoke, before_hits = worker.estimate_alpha(session.snap('before-revocation'), box)
        require(before_revoke is not None and before_hits >= 3 and
                time.monotonic() - motion_started < 10,
                ('worker no longer visibly active at transport boundary', before_revoke, before_hits))
        session.hc('eval', 'assert(hl.dispatch(hl.dsp.window.set_prop({prop="no_screen_share",'
                   'value="1",window=' + json.dumps(address) + '})).ok)')
        require(session.hc('getprop', address, 'no_screen_share') == 'true',
                'mapped protection was not applied')

        require(time.monotonic() - motion_started < 11,
                'worker duration may have elapsed before protection was applied')
        captured = session.snap('inner-protected')
        # Stock output protection redacts this fixture to black. Checking the
        # actual patches also avoids treating black as a zero-alpha match for
        # the worker's R/B-permuted fiducials.
        protected_pixels = [mean(captured, patch(*box, u, v)) for _, u, v in MARKS]
        require(all(max(rgb) <= 2 for rgb in protected_pixels),
                ('protected fiducial patches are not black', protected_pixels))
        if mirror:
            require(mirrored(session), 'mirror edge disappeared before protected capture')
        session.close('handoff-move-close')
        time.sleep(1)
    finally:
        if mirror and session.hypr.poll() is None:
            session.hc('eval', f'hl.monitor({{output={json.dumps(DESTINATION)},mode="1280x960@60",'
                       'position="1280x0",scale=1,mirror=""})')
            evidence.until(lambda: any(row['name'] == DESTINATION and row['mirrorOf'] == 'none'
                                       for row in json.loads(session.hc('-j', 'monitors'))), session.hypr)
            require(session.hc('output', 'remove', DESTINATION) == 'ok', 'mirror output removal failed')
            evidence.until(lambda: all(row['name'] != DESTINATION
                                       for row in json.loads(session.hc('-j', 'monitors', 'all'))), session.hypr)
    time.sleep(1)
    erased = session.snap('retired-output')
    require(ImageChops.difference(background, erased).getbbox() is None,
            'worker owner left pixels after protected retirement')
    return {'predecessor_alpha': alpha, 'predecessor_fiducials': hits,
            'protected_fiducial_pixels': protected_pixels, 'exact_output_copy_erasure': True,
            'mirror_monitors': mirror_rows,
            'scope': 'One headless mapped worker and protected output screencopy' +
                     (' with a live headless mirror edge' if mirror else '') +
                     '; no independent display, exact receipt, first mirror image, replay-advance or other transport claim.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--package-dir', type=Path, required=True)
    parser.add_argument('--gpu-private-libs', type=Path, required=True)
    parser.add_argument('--case', choices=('capture', 'mirror'), required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    package = args.package_dir.resolve(strict=True)
    manifests = {name: (package / f'effect.{name}.json').resolve(strict=True)
                 for name in ('move', 'close')}
    plugin = args.plugin.resolve(strict=True)
    result = gpu.session_run(out / 'session', plugin,
                             lambda session: verify(session, manifests, args.case == 'mirror'),
                             private_lib=args.gpu_private_libs, child_env={})
    evidence.save(out / 'observations.json', {
        'case': args.case, 'result': result,
        'plugin_sha256': evidence.construction.digest(plugin),
        'manifest_sha256': {name: evidence.construction.digest(path) for name, path in manifests.items()},
        'wasm_sha256': evidence.construction.digest(package / 'simulation.wasm')})
    print('Worker capture/mirror witness written to', out)


if __name__ == '__main__':
    main()
