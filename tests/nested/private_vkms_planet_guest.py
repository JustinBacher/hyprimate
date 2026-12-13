#!/usr/bin/env python3
"""Run the Planet live-layer witness only inside a private Mesa/vkms guest."""
import hashlib
import json
import os
import shutil
from pathlib import Path
import sys

sys.path.insert(0, '/mnt/project/tests/nested')
import compute_evidence as evidence
import planet_popup_blur_evidence as planet

OUT = Path('/evidence')
OPTIONS = Path('/mnt/planet-live.json')
PACKAGE_PLUGIN = Path('/mnt/artifacts/hyprimate.so')
NATIVE_PLUGIN = Path('/mnt/artifacts/hyprimate-planet-native.so')
RECORDER = Path('/usr/bin/wf-recorder')
BUNDLE_ROOT = Path('/usr/local/share/hyprimate/shaders')
BUNDLE_METADATA = Path('/mnt/planet-bundle.json')
SOURCE_PRESENT_SHA256 = 'c55068f31f64084f45eba64731f147d443471b6cefe824e60875e9e948bb6b0c'
MARKED_PRESENT_SHA256 = 'd3648f32976775c52c1f7043772514fa440afcc0d0343d55e65f6e2a8049e431'
HUD_MANIFEST_SHA256 = {'focused': '18a0000f691e49d3552f99740320db5f2c81a09bd85944cbe17daded845717f2',
                       'wide': '8cd7ac14b566a83da0e06ce80375e59244fffb28705749c757c50c3e9521d013'}


class GuestDrmSession(evidence.DrmSession):
    # The VM's devtmpfs contains only guest vkms, never host GPU devices.
    def wrap_argv(self, argv):
        return argv

    def cleanup(self):
        try:
            super().cleanup()
        finally:
            # Boot can fail before the instance is identified; retain the real flushed log.
            for index, source in enumerate(sorted(self.runtime.glob('hypr/*/hyprland*.log'))):
                shutil.copyfile(source, self.out / f'boot-instance-{index}.log')


evidence.DrmSession = GuestDrmSession


def guest_preflight():
    if not OPTIONS.is_file() or not OUT.is_dir() or 'rdinit=/init' not in Path('/proc/cmdline').read_text():
        raise RuntimeError('Planet witness requires the private vkms guest transport')
    if list(Path('/dev/input').glob('event*')) or list(Path('/dev').glob('nvidia*')):
        raise RuntimeError('guest unexpectedly exposes input or NVIDIA devices')
    node = Path(evidence.vkms_device())
    sysdev = (Path('/sys/class/drm') / node.name / 'device').resolve(strict=True)
    if '/vkms' not in str(sysdev):
        raise RuntimeError(f'guest DRM node is not vkms: {node} {sysdev}')
    return {'node': str(node), 'sysfs_device': str(sysdev), 'input_event_devices': [],
            'nvidia_devices': [], 'proc_cmdline': Path('/proc/cmdline').read_text().strip()}


def check_software_device(device):
    lines = device.get('lines') or []
    if (device.get('hardware') is not False or
            not any('Renderer:' in line and 'llvmpipe' in line.lower() for line in lines) or
            not any('OpenGL ES 3.0' in line for line in lines)):
        raise RuntimeError(f'guest lacks a verified llvmpipe GLES 3.0 context: {device}')


def automatic_bundle(layout):
    metadata = json.loads(BUNDLE_METADATA.read_text())
    variant = 'effect-live-layers' if layout == 'focused' else 'effect-wide-live-layers'
    relative = 'planet-hop/' + variant + '.json'
    if (metadata.get('selection') != 'automatic' or metadata.get('compiled_bundle_root') != str(BUNDLE_ROOT) or
            metadata.get('expected_selector') != 'bundled:planet-hop/' + variant or
            metadata.get('manifest_relative') != relative or metadata.get('source_present_sha256') != SOURCE_PRESENT_SHA256 or
            metadata.get('plugin_sha256') != evidence.construction.digest(PACKAGE_PLUGIN)):
        raise RuntimeError('Planet automatic bundle metadata mismatch')
    root = BUNDLE_ROOT.resolve(strict=True)
    if BUNDLE_ROOT.is_symlink() or root != BUNDLE_ROOT:
        raise RuntimeError('Planet automatic bundle root must be the canonical private path')
    manifest = (root / relative).resolve(strict=True)
    if not manifest.is_relative_to(root) or not manifest.is_file():
        raise RuntimeError('Planet automatic manifest is outside the bundle')
    actual = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink():
            raise RuntimeError(f'Planet automatic bundle has symlink: {path}')
        if path.is_file():
            actual[str(path.relative_to(root))] = hashlib.sha256(path.read_bytes()).hexdigest()
        elif not path.is_dir():
            raise RuntimeError(f'Planet automatic bundle has nonregular entry: {path}')
    original, staged = metadata.get('source_files'), metadata.get('staged_files')
    shader = 'planet-hop/present.frag'
    if (not isinstance(original, dict) or not isinstance(staged, dict) or actual != staged or
            set(original) != set(staged) or original.get(shader) != SOURCE_PRESENT_SHA256 or
            staged.get(shader) != MARKED_PRESENT_SHA256 or
            staged.get(shader) != metadata.get('marked_present_sha256') or
            any(staged[key] != value for key, value in original.items() if key != shader) or
            original.get(relative) != metadata.get('manifest_sha256') or
            original.get(relative) != HUD_MANIFEST_SHA256['focused' if layout == 'focused' else 'wide']):
        raise RuntimeError('Planet automatic marked bundle content mismatch')
    return manifest, metadata


def main():
    if not OPTIONS.is_file():
        raise RuntimeError('Planet guest options are missing')
    options = json.loads(OPTIONS.read_text())
    layout, window_mode = options['layout'], options['window_mode']
    if (layout not in ('focused', 'monitor', 'all', 'solar_system') or
            window_mode not in ('surface', 'floating', 'fade') or
            (layout == 'focused' and window_mode == 'floating')):
        raise RuntimeError('invalid Planet layout/window mode')
    if not PACKAGE_PLUGIN.is_file() or not NATIVE_PLUGIN.is_file():
        raise RuntimeError('both staged Planet plugins must be regular files')
    package_mode = options.get('package_mode', 'explicit')
    duration_ms = options.get('duration_ms', 8000)
    if package_mode not in ('explicit', 'automatic'):
        raise RuntimeError('invalid Planet package mode')
    if type(duration_ms) is not int or duration_ms not in (8000, 16000):
        raise RuntimeError('invalid Planet duration')
    if package_mode == 'automatic':
        manifest, bundle_metadata = automatic_bundle(layout)
    else:
        bundle_metadata = None
        manifest = None
    preflight = guest_preflight()
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    if package_mode == 'explicit':
        manifest = planet.marked_package(OUT / 'marked-package', layout)
    recordings = {}
    for route in ('native', 'native-no-blur', 'package'):
        plugin = PACKAGE_PLUGIN if route == 'package' else NATIVE_PLUGIN
        print(f'HYPR_PLANET_ROUTE {route}', flush=True)
        result = evidence.session_run(
            OUT / route, plugin, Path(preflight['node']), 'native',
            lambda session: planet.record_route(session, manifest, RECORDER, layout, window_mode,
                                                route, output_name=session.output, duration_ms=duration_ms,
                                                package_mode=package_mode,
                                                bundle_root=BUNDLE_ROOT if package_mode == 'automatic' else None),
            es30=True, child_env={'HYPRIMATE_PLANET_PHASE_MARKER': '1'})
        check_software_device(result['device'])
        result['plugin_sha256'] = evidence.construction.digest(plugin)
        evidence.save(OUT / route / 'route.json', result)
        recordings[route] = result
    comparison = planet.compare_recordings(recordings)
    summary = {'witness': 'planet-live-popup-blur', 'layout': layout, 'window_mode': window_mode,
               'package_mode': package_mode, 'bundle_provenance': bundle_metadata,
               'duration_ms': duration_ms, 'attempts_per_route': 4,
               'backend': 'private guest drm-vkms / Mesa llvmpipe GLES 3.0',
               'preflight': preflight, 'routes': recordings, 'comparison': comparison,
               'native_plugin_sha256': evidence.construction.digest(NATIVE_PLUGIN),
               'package_plugin_sha256': evidence.construction.digest(PACKAGE_PLUGIN),
               'marked_manifest_sha256': evidence.construction.digest(manifest),
               'marked_present_sha256': evidence.construction.digest(manifest.parent / 'present.frag'),
               'scope': ('Matched raster phase, two live HUD states, popup and native blur control; '
                         'sparse frames unwitnessed. Bundle selector and input path are expected from '
                         'source/configuration, not a runtime resolved-path receipt. Guest PTS are not '
                         'physical presentation timestamps.') }
    evidence.save(OUT / 'observations.json', summary)
    print('HYPR_PLANET_LIVE_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
