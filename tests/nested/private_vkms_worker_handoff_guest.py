#!/usr/bin/env python3
"""Run the independent worker handoff witness with stock guest VKMS and Mesa."""
import os
from pathlib import Path
import sys

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import worker_handoff_witness as handoff
from vkms_guest import install_guest_drm_session, require_no_input_devices


def main():
    require_no_input_devices()
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    install_guest_drm_session()
    node = evidence.vkms_device()
    sys.argv = ['worker_handoff_witness.py', '/evidence/worker-handoff',
                '--plugin', '/mnt/artifacts/hyprimate.so',
                '--package-dir', '/mnt/artifacts/worker-handoff',
                '--render-node', str(node), '--runtime-root', '/tmp', '--mesa-es30']
    handoff.main()
    print('HYPR_WORKER_HANDOFF_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
