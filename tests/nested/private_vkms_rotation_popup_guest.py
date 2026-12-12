#!/usr/bin/env python3
"""Run the Rotation live popup/blur visual comparison on guest Mesa vkms."""
import os
from pathlib import Path
import re
import sys
import traceback

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import rotation_popup_blur_evidence as popup

OUT = Path('/evidence/rotation-popup')
PLUGIN = Path('/mnt/artifacts/hyprimate.so')
MANIFEST = Path('/mnt/artifacts/rotation/effect-live-layers.json')
os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'


class GuestDrmSession(evidence.DrmSession):
    def wrap_argv(self, argv):
        return argv


evidence.DrmSession = GuestDrmSession


def main():
    if list(Path('/dev/input').glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
    root_file = Path('/mnt/rotation-bundled-root')
    routes = ('native', 'package')
    if root_file.exists():
        root = Path(root_file.read_text().strip())
        root.parent.mkdir(parents=True, exist_ok=True)
        root.symlink_to('/mnt/artifacts', target_is_directory=True)
        if not (root / 'rotation/effect.json').is_file():
            raise RuntimeError('installed Rotation manifest missing from compile-time root')
        routes = ('default', 'package')
    node = Path(evidence.vkms_device())
    modes = tuple(Path('/mnt/rotation-modes').read_text().strip().split(','))
    try:
        result = evidence.session_run(
            OUT, PLUGIN, node, 'native',
            lambda session: popup.verify(session, MANIFEST, Path('/usr/bin/wf-recorder'), None, modes, routes),
            es30=True)
        lines = '\n'.join(result['device']['lines'])
        if (result['evidence_backend'] != 'drm-vkms'
                or not re.search(r'Renderer: (?:llvmpipe|softpipe)', lines)
                or not re.search(r'Using: OpenGL ES 3\.0 Mesa', lines)):
            raise RuntimeError(('compositor did not use Mesa GLES 3.0 on vkms', lines))
        result['selection'] = ('installed default style=rotation versus explicit live-layer package'
                               if root_file.exists() else 'native versus explicit live-layer package diagnostic')
        result['plugin_sha256'] = evidence.construction.digest(PLUGIN)
        result['manifest_sha256'] = evidence.construction.digest(MANIFEST)
        result['limitations'] = ['Explicit package route is diagnostic and distinct from default selection.',
                                 'Private guest Mesa software GLES 3.0 and vkms, not hardware presentation or timing.']
        evidence.save(OUT / 'observations.json', result)
    except Exception:
        OUT.mkdir(parents=True, exist_ok=True)
        (OUT / 'failure.txt').write_text(traceback.format_exc())
        raise
    print('HYPR_ROTATION_POPUP_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
