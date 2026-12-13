#!/usr/bin/env python3
"""Run one private Smoke live lifecycle pair on guest VKMS and Mesa."""
import os
from pathlib import Path
import sys

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import smoke_live_phase_evidence as live


class GuestDrmSession(evidence.DrmSession):
    def wrap_argv(self, argv):
        return argv


def main():
    if any(Path('/dev/input').glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    evidence.DrmSession = GuestDrmSession
    manifest = Path('/mnt/artifacts/smoke') / Path('/mnt/smoke-manifest').read_text().strip()
    sys.argv = ['smoke_live_phase_evidence.py', '--out', '/evidence/smoke-live',
                '--plugin', '/mnt/artifacts/hyprimate.so', '--package', str(manifest),
                '--native-plugin', '/mnt/artifacts/hyprimate-native.so',
                '--recorder', '/usr/bin/wf-recorder', '--mesa-es30', '--receipts', '--phase-marker']
    live.main()


if __name__ == '__main__':
    main()
