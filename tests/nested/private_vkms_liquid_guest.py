#!/usr/bin/env python3
"""Run matched Liquid timing on the private stock-Hyprland vkms output."""
import json
import os
from pathlib import Path
import re
import sys

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import window_package_bench as bench


class GuestDrmSession(evidence.DrmSession):
    # The guest has no input passthrough; keep Hyprland's peer credentials direct.
    def wrap_argv(self, argv):
        return argv


def main():
    if list(Path('/dev/input').glob('event*')):
        raise RuntimeError('unexpected guest input devices')
    evidence.DrmSession = GuestDrmSession
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    options = json.loads(Path('/mnt/liquid-mode').read_text())
    output = Path('/evidence/liquid-bench')
    sys.argv = ['window_package_bench.py', '--style', 'liquid',
                '--manifest', '/mnt/artifacts/liquid/effect.json',
                '--plugin', '/mnt/artifacts/hyprimate.so',
                '--es30',
                '--output', str(output), '--phase', 'all',
                '--pairs', str(options['pairs']),
                '--warmup', str(options['warmup']),
                '--duration-ms', str(options['duration_ms']),
                '--min-samples', str(options['min_samples'])]
    if options['diagnostic_short']:
        sys.argv.append('--diagnostic-short')
    bench.main()
    results = list(output.rglob('paired-result.json'))
    if len(results) != options['pairs']:
        raise RuntimeError(('missing compositor evidence for Liquid pairs', len(results)))
    for path in results:
        result = json.loads(path.read_text())
        lines = '\n'.join(result['device']['lines'])
        if (result['evidence_backend'] != 'drm-vkms'
                or not re.search(r'Renderer: (?:llvmpipe|softpipe)', lines)
                or not re.search(r'Using: OpenGL ES 3\.0 Mesa', lines)):
            raise RuntimeError(('compositor itself did not use Mesa GLES 3.0', path, lines))
    print('HYPR_LIQUID_BENCH_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
