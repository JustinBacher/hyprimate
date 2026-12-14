#!/usr/bin/env python3
"""Unload and reload with a live wallpaper pass on an isolated virtual output."""
import argparse
import json
from pathlib import Path
import tempfile

from construction_evidence import Session, until


def verify(session):
    session.boot()
    manifest = session.runtime / 'wallpaper.json'
    manifest.write_text(json.dumps({'version': 1, 'events': ['wallpaper'], 'fragment': 'wallpaper.frag'}))
    (manifest.parent / 'wallpaper.frag').write_text(
        'layout(location = 0) out vec4 color;\nvoid main() { color = vec4(1., 0., 1., 1.); }\n')
    marker = (255, 0, 255)

    def palette(name):
        image = session.snap(name)
        area = image.width * image.height
        return {color: count for count, color in image.getcolors(area)}, area

    baseline, _ = palette('native-wallpaper')
    if marker in baseline:
        raise RuntimeError('the native fixture already contains the shader marker')
    native = max(baseline, key=baseline.get)

    def enable(name):
        session.hc('eval', f'hl.config({{plugin={{hyprimate={{wallpaper={{effect={json.dumps(str(manifest))},'
                   'source_namespace="burn-evidence",effect_duration=0}}}})')
        until(lambda: session.snap(name).getextrema() == ((255, 255), (0, 0), (255, 255)), session.hypr)

    def unload(name):
        session.hc('plugin', 'unload', str(session.plugin))
        names = {entry['name'].lower() for entry in json.loads(session.hc('-j', 'plugin', 'list'))}
        if 'hyprimate' in names or not session.monitor():
            raise RuntimeError('unload did not leave a working native output')
        # Plugin reload triggers a native config reload, which can reposition
        # the test layer. Require native wallpaper color and no shader pixels
        # anywhere, without pinning the phase of the native contour pattern.
        def restored():
            colors, area = palette(name)
            return marker not in colors and colors.get(native, 0) > area // 4

        until(restored, session.hypr)

    enable('active-wallpaper')
    unload('native-after-unload')
    session.hc('plugin', 'load', str(session.plugin))
    enable('active-after-reload')
    unload('native-after-reload-unload')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True)
    # Hyprland's socket path includes the full instance signature.
    with tempfile.TemporaryDirectory(prefix='hc.', dir='/tmp') as runtime:
        session = Session(Path(runtime), args.output.resolve(), args.plugin.resolve(strict=True), None,
                          capture_boot=False)
        try:
            verify(session)
        finally:
            session.cleanup()
    print('Wallpaper active on load and reload; native wallpaper restored with no shader pixels after both unloads.')


if __name__ == '__main__':
    main()
