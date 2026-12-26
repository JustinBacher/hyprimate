#!/usr/bin/env python3
"""Run the independent retained Close fixtures with stock guest VKMS and Mesa."""
import os
from pathlib import Path
import sys

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import retained_close_recenter_witness as retained
from vkms_guest import install_guest_drm_session, require_no_input_devices


def main():
    require_no_input_devices()
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    install_guest_drm_session()
    node = evidence.vkms_device()
    for name, checks in (('glsl', []), ('wasm', ['--fault-first'])):
        sys.argv = ['retained_close_recenter_witness.py', f'/evidence/{name}',
                    '--plugin', '/mnt/artifacts/hyprimate.so',
                    '--package', f'/mnt/artifacts/retained-close/{name}/effect.json',
                    '--render-node', str(node), '--runtime-root', '/tmp', '--mesa-es30', *checks]
        retained.main()
    print('HYPR_RETAINED_CLOSE_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
