#!/usr/bin/env python3
"""Run the independent worker handoff witness with stock guest VKMS and Mesa."""
import os
from pathlib import Path
import sys

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import worker_handoff_witness as handoff


class GuestDrmSession(evidence.DrmSession):
    # The VM has its own devices, runtime and input namespace.
    def wrap_argv(self, argv):
        return argv


def main():
    if any(Path('/dev/input').glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    evidence.DrmSession = GuestDrmSession
    node = evidence.vkms_device()
    sys.argv = ['worker_handoff_witness.py', '/evidence/worker-handoff',
                '--plugin', '/mnt/artifacts/hyprimate.so',
                '--package-dir', '/mnt/artifacts/worker-handoff',
                '--render-node', str(node), '--runtime-root', '/tmp', '--mesa-es30']
    handoff.main()
    print('HYPR_WORKER_HANDOFF_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
