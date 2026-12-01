#!/usr/bin/env python3
"""Run real Swarm evidence cases against the disposable guest's vkms output."""
import json
import os
from pathlib import Path
import sys
import traceback

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import swarm_open_evidence as opening
import swarm_close_evidence as closing
import swarm_move_evidence as moving
import swarm_resize_evidence as resizing

OUT = Path('/evidence')
PLUGIN = Path('/mnt/artifacts/hyprimate.so')
PACKAGE = Path('/mnt/artifacts/swarm/effect.json')
NODE = Path('/dev/dri/card0')
os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'

class GuestDrmSession(evidence.DrmSession):
    # The VM has its own devtmpfs and no input device passthrough. Avoid a
    # bubblewrap supervisor so peer credential checks identify Hyprland itself.
    def wrap_argv(self, argv):
        return argv


evidence.DrmSession = GuestDrmSession


def main():
    if list(Path('/dev/input').glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
    modes = {p.parent.name: p.read_text() for p in Path('/sys/class/drm').glob('card*-*/modes')}
    (OUT / 'available-modes.json').write_text(json.dumps(modes, indent=2) + '\n')
    print('HYPR_VKMS_MODES', json.dumps(modes), flush=True)
    cases = [
        ('open-075', lambda s: opening.verify(s, PACKAGE, .75, output_size=(1920, 1440))),
        ('close-075', lambda s: closing.verify(s, PACKAGE, .75, output_size=(1920, 1440))),
        ('open-150', lambda s: opening.verify(s, PACKAGE, 1.5, output_size=(1920, 1440))),
        ('close-150', lambda s: closing.verify(s, PACKAGE, 1.5, output_size=(1920, 1440))),
        ('move-100', lambda s: moving.verify(s, PACKAGE)),
        ('resize-100', lambda s: resizing.verify(s, PACKAGE)),
    ]
    selection = Path('/mnt/swarm-mode').read_text().strip()
    if selection != 'all':
        cases = [case for case in cases if case[0] == selection]
        if not cases:
            raise ValueError('unknown Swarm case: ' + selection)
    failed = []
    for name, workload in cases:
        print('HYPR_SWARM_CASE', name, flush=True)
        output = OUT / name
        try:
            result = evidence.session_run(output, PLUGIN, NODE, 'native', workload, es30=True)
            evidence.save(output / 'session.json', result)
        except Exception:
            failed.append(name)
            output.mkdir(exist_ok=True)
            (output / 'failure.txt').write_text(traceback.format_exc())
            traceback.print_exc()
    (OUT / 'summary.json').write_text(json.dumps({'failed': failed, 'cases': [n for n, _ in cases]}, indent=2) + '\n')
    if failed:
        raise SystemExit(1)
    print('HYPR_SWARM_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
