#!/usr/bin/env python3
"""Run private guest-vkms Hyprimate presentation evidence.

The guest receives only a purpose-built read-only runtime snapshot over 9p;
no host DRM, home, compositor sockets, input devices or network are exported.
The default is a scripted smoke. For the preregistered Cube solid pairs use:

    flock -n /tmp/hyprimate-compute-timing.lock python tests/nested/private_vkms_hypr_evidence.py \\
        --plugin /path/to/pinned/hyprimate.so --cube-pairs --timeout 1050

Cube pairs use eight interleaved native/native controls and native/package
pairs, fresh compositors, two warmup and four measured workspace turns.
The timestamps are output-wide, not exact-image commits. Mesa software/vkms
is not the NVIDIA or physical-display retirement gate; host interference
is uncontrolled even when the cooperative timing lock is held.

For Rotation per-style Mesa timing (all four gap fills, same bench protocol):

    flock -n /tmp/hyprimate-compute-timing.lock python tests/nested/private_vkms_hypr_evidence.py \
        --plugin /path/to/pinned/hyprimate.so --rotation-native-plugin /path/to/native/hyprimate.so --rotation-pairs --timeout 3600

Worker owner proof (private patched host and plugin built against its complete
matching headers, plus the worker fixture built with build.sh --worker):

    python tests/nested/private_vkms_hypr_evidence.py --worker-proof \\
        --hyprland /path/to/patched/Hyprland --hyprctl /path/to/matching/hyprctl \\
        --private-libs /path/to/matching/libs --plugin /path/to/patched/hyprimate.so \\
        --worker-package /path/to/worker-package/effect.json --timeout 600

The guest runs independent disabled, delayed-worker, owner-loss and revoked
cases. Missing capabilities or receipts fail the run; its software vkms
result is not physical-display, hardware, or production authorization proof.
"""
import ast
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import tempfile
import sysconfig

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def run(argv, **kwargs):
    return sp.run([str(x) for x in argv], check=True, **kwargs)

def validate_smoke_resume(args):
    resumable = args.smoke_resize_pairs or args.smoke_close_pairs or args.smoke_move_concurrency
    if (args.smoke_resume_evidence is not None or args.smoke_max_new_pairs is not None) and not resumable:
        raise ValueError('--smoke-resume-evidence and --smoke-max-new-pairs require a Close, Resize or Move paired Smoke mode')
    if args.smoke_max_new_pairs is not None and args.smoke_max_new_pairs <= 0:
        raise ValueError('--smoke-max-new-pairs must be positive')
    if args.smoke_resume_evidence is None:
        return None
    source = args.smoke_resume_evidence.resolve()
    phase = 'close' if args.smoke_close_pairs else 'resize' if args.smoke_resize_pairs else 'move'
    provenance_path = source / f'{phase}-pairs' / 'provenance.json'
    if not source.is_dir() or not provenance_path.is_file():
        raise ValueError(f'--smoke-resume-evidence must contain {phase}-pairs/provenance.json')
    if any(path.is_symlink() for path in source.rglob('*')):
        raise ValueError('--smoke-resume-evidence must not contain symbolic links')
    try:
        with provenance_path.open() as stream:
            provenance = json.load(stream)
        if not isinstance(provenance, dict):
            raise ValueError('provenance must be a JSON object')
    except (OSError, ValueError) as exc:
        raise ValueError(f'invalid resume provenance: {exc}') from exc
    return source


def seed_smoke_resume(source, output):
    evidence_output = output / 'evidence'
    if source is None:
        evidence_output.mkdir(mode=0o700)
    else:
        shutil.copytree(source, output / 'resume-input')
        shutil.copytree(output / 'resume-input', evidence_output)
        old_provenance = evidence_output / 'provenance.json'
        if old_provenance.exists():
            index = 1
            while (evidence_output / f'provenance.previous-{index}.json').exists():
                index += 1
            old_provenance.rename(evidence_output / f'provenance.previous-{index}.json')
    return evidence_output



def smoke_guest_script(guest_script, private_diagnostics=None):
    return ('#!/usr/bin/bash\nset -eu\n'
            'export PATH=/usr/bin HOME=/tmp/home XDG_RUNTIME_DIR=/tmp/runtime\n'
            'export PYTHONDONTWRITEBYTECODE=1\n'
            + (f'export HYPRIMATE_WINDOW_PRIVATE_DIAGNOSTICS={private_diagnostics}\n'
               if private_diagnostics else '')
            + f'exec /usr/bin/python /mnt/{guest_script}\n')
PLANET_BUNDLE_ROOT = Path('/usr/local/share/hyprimate/shaders')
PLANET_PRESENT_SOURCE_SHA256 = 'c55068f31f64084f45eba64731f147d443471b6cefe824e60875e9e948bb6b0c'
PLANET_PRESENT_MARKED_SHA256 = 'd3648f32976775c52c1f7043772514fa440afcc0d0343d55e65f6e2a8049e431'
PLANET_FROZEN_ASSETS = {
    "capture.glsl": "0b32cbd076f7b6168b155dc7e7f4c19386a6057850171d7759645899d30aa27a",
    "config.json": "b8ba267df2a6153704bc7967f8617543807eb0e3a453a77b2469c0b79ab221f2",
    "depth.png": "1956eeb0cfb30d1826cde450986a0132097c07c6dd345e087087d2331bb8e8b6",
    "effect-live-layers.json": "18a0000f691e49d3552f99740320db5f2c81a09bd85944cbe17daded845717f2",
    "effect-wide-live-layers.json": "8cd7ac14b566a83da0e06ce80375e59244fffb28705749c757c50c3e9521d013",
    "effect-wide.json": "f12bc26146d57c18e7d4f1a138f58458dd5c61c84bcb2b93a6f5927bc1e06044",
    "effect.json": "d803871875d2443f8c757bbac732147f97f23a43f4f7442e92deb0cb1e15cc95",
    "foreground-indices.u32le": "5d4a80f5627b8758f72a11a2803572e0024d34bf87e6f8f4b5ad503ac3a4b333",
    "foreground.frag": "a25087a1acfd8dfc8985bbf31da593b9ead0600d36eb01cf76d8467b96f3d164",
    "planet-foreground.vert": "f5af31d71354ec761a7f1c0d2ea69b7e536c2a6803ba396c42ddee726a195798",
    "planet-geometry.glsl": "d0f719c1c1ffc42fcf04de69beedc86a40c5f5cc1112e163cb4b7f7e0ef19108",
    "planet-opaque.vert": "58886b8fecb5389713cfe55d3bf26285165dee2f80116ce89e22c37e6bccfbda",
    "planet.frag": "2e7a3846a0890de3190e80062067c9b12ee2e5f12da037680be5dd55290cccfe",
    "present.frag": "c55068f31f64084f45eba64731f147d443471b6cefe824e60875e9e948bb6b0c",
    "scene.frag": "f9131905dfde17b8cd50453367b0ad6bf4953fbff318ce2ef57983a7a44de9a0",
    "sky.frag": "0f5794c1dc917c21ffa7382477ceab1d7e8397a44d62d303e140a1102a4695f4",
    "wide-foreground.frag": "f0372405d4882def20a9fafc0ae6b10f0fadbb27c59fc18c958ee9225df3bdc6",
    "wide-foreground.vert": "0a59c4084e13b42a42fa64e30d5f2a5ffd7370378cf07634d724f36e5a5114f2",
    "wide-geometry.glsl": "ed71d492f3237cd99226a89d073ef0d149ce79e0cb36d636bf71e365e1f084e7",
    "wide-opaque.vert": "373b39058551e524a2a934672dddba5fb2904f983821264d1daf7fc3365992bc",
    "wide-planet.frag": "69a1906a2f1b6eca5a509ae3f625a49b0ca9dc69d16bba8d4995a8adc5b12ec0",
    "wide-preview.frag": "f510f95f9b280cd3d522bdb129e46e9d974796d72416914d5732ee1b00c6b59f",
    "wide-preview.vert": "f5cc47856492301b8f1b1149c202f417aa8a150fdb7b12e9a6e865826d63d89c",
    "wide-sky.frag": "681ff3bdb24a75bbd0d4d56e3bdc0faa75a48a88d65ad3a44438cec37ee2948b",
    "worlds-indices.u32le": "f47da1808b07b998159ea61958b68781cdac237ede48438f7837c0a8ef3273c5"
}


def planet_expected_manifest(layout):
    variant = 'effect-live-layers' if layout == 'focused' else 'effect-wide-live-layers'
    return variant + '.json', 'bundled:planet-hop/' + variant


def planet_bundle_digests(root):
    root = Path(root)
    files = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink():
            raise RuntimeError(f'Planet bundle contains symlink: {path}')
        if path.is_file():
            files[str(path.relative_to(root))] = hashlib.sha256(path.read_bytes()).hexdigest()
        elif not path.is_dir():
            raise RuntimeError(f'Planet bundle contains nonregular entry: {path}')
    return files


def prepare_planet_auto_bundle(source, destination, layout, plugin):
    """Stage the installed tree; instrument only its byte-verified present shader."""
    from planet_popup_blur_evidence import marked_package

    source, destination, plugin = Path(source), Path(destination), Path(plugin)
    if not source.is_dir() or source.is_symlink():
        raise RuntimeError('Planet installed bundle root is not a regular directory')
    if (str(PLANET_BUNDLE_ROOT).encode() + b'\0') not in plugin.read_bytes():
        raise RuntimeError('Planet plugin does not contain the expected bundled root')
    original = planet_bundle_digests(source)
    shader = 'planet_hop/present.frag'
    manifest, selector = planet_expected_manifest(layout)
    manifest_key = 'planet_hop/' + manifest
    planet_files = {key.removeprefix('planet_hop/'): value for key, value in original.items()
                    if key.startswith('planet_hop/')}
    if (planet_files != PLANET_FROZEN_ASSETS or original.get(shader) != PLANET_PRESENT_SOURCE_SHA256 or
            manifest_key not in original):
        raise RuntimeError('Planet normal bundle does not match the frozen present/manifest contract')
    if hashlib.sha256((ROOT / 'effects/planet-hop/present.frag').read_bytes()).hexdigest() != original[shader]:
        raise RuntimeError('marked Planet shader source differs from the installed bundle')
    parsed = json.loads((source / manifest_key).read_text())
    capture = parsed.get('workspace_capture') or {}
    scene_invalid = ('scene' in capture) if layout == 'focused' else capture.get('scene') != 'planet_hop'
    if (capture.get('profile') != 'scene_stack' or scene_invalid or
            capture.get('live_layers') is not True or
            not any(p.get('name') == 'present' and p.get('fragment') == 'present.frag'
                    for p in parsed.get('passes', []))):
        raise RuntimeError('selected Planet manifest is not the frozen live-HUD scene-stack variant')
    refs = list(parsed.get('helpers', []))
    for item in parsed.get('textures', {}).values():
        if 'path' in item:
            refs.append(item['path'])
    for item in parsed.get('meshes', {}).values():
        if 'path' in item.get('indices', {}):
            refs.append(item['indices']['path'])
    for item in parsed.get('passes', []):
        refs.extend(item[key] for key in ('vertex', 'fragment') if key in item)
    planet_root = (source / 'planet_hop').resolve(strict=True)
    for ref in refs:
        if not isinstance(ref, str) or not ref or Path(ref).is_absolute() or '..' in Path(ref).parts:
            raise RuntimeError('Planet manifest contains an invalid asset reference')
        path = (planet_root / ref).resolve(strict=True)
        if not path.is_relative_to(planet_root) or not path.is_file() or 'planet_hop/' + ref not in original:
            raise RuntimeError(f'Planet manifest asset is missing or outside the bundle: {ref}')
    shutil.copytree(source, destination)
    with tempfile.TemporaryDirectory(prefix='planet-marked-') as temp:
        marked_manifest = marked_package(Path(temp) / 'planet-hop', layout)
        shutil.copyfile(marked_manifest.parent / 'present.frag', destination / shader)
    staged = planet_bundle_digests(destination)
    if (set(staged) != set(original) or staged[shader] != PLANET_PRESENT_MARKED_SHA256 or
            any(staged[k] != v for k, v in original.items() if k != shader)):
        raise RuntimeError('Planet instrumentation changed the bundle beyond present.frag')
    return {'selection': 'automatic', 'expected_selector': selector,
            'compiled_bundle_root': str(PLANET_BUNDLE_ROOT), 'manifest_relative': manifest_key,
            'plugin_sha256': hashlib.sha256(plugin.read_bytes()).hexdigest(),
            'source_present_sha256': original[shader], 'marked_present_sha256': staged[shader],
            'manifest_sha256': original[manifest_key], 'source_files': original, 'staged_files': staged}


def validate_planet_auto_bundle(root, metadata, layout, plugin):
    manifest, selector = planet_expected_manifest(layout)
    if (not isinstance(metadata, dict) or metadata.get('selection') != 'automatic' or
            metadata.get('compiled_bundle_root') != str(PLANET_BUNDLE_ROOT) or
            metadata.get('expected_selector') != selector or
            metadata.get('manifest_relative') != 'planet_hop/' + manifest or
            metadata.get('source_present_sha256') != PLANET_PRESENT_SOURCE_SHA256 or
            metadata.get('plugin_sha256') != hashlib.sha256(Path(plugin).read_bytes()).hexdigest()):
        raise RuntimeError('Planet automatic bundle provenance mismatch')
    actual = planet_bundle_digests(root)
    original = metadata.get('source_files')
    staged = metadata.get('staged_files')
    shader = 'planet_hop/present.frag'
    if (not isinstance(original, dict) or not isinstance(staged, dict) or actual != staged or
            set(original) != set(staged) or original.get(shader) != PLANET_PRESENT_SOURCE_SHA256 or
            {key.removeprefix('planet_hop/'): value for key, value in original.items()
             if key.startswith('planet_hop/')} != PLANET_FROZEN_ASSETS or
            staged.get(shader) != PLANET_PRESENT_MARKED_SHA256 or
            staged.get(shader) != metadata.get('marked_present_sha256') or
            any(staged[k] != v for k, v in original.items() if k != shader) or
            original.get(metadata['manifest_relative']) != metadata.get('manifest_sha256')):
        raise RuntimeError('Planet automatic staged files or marked manifest differ')
    return metadata


def validate_planet_package_mode(item, mode, layout, stage, plugin, source_root=None, duration_ms=8000):
    if type(duration_ms) is not int or duration_ms not in (8000, 16000):
        raise RuntimeError('unsupported Planet witness duration')
    if mode not in ('explicit', 'automatic') or item.get('package_mode') != mode:
        raise RuntimeError('Planet requested and observed package modes differ')
    routes = item.get('routes') or {}
    if set(routes) != {'native', 'native-no-blur', 'package'}:
        raise RuntimeError('Planet package mode lacks all three routes')
    def option(config, name):
        value = config.get(name) or {}
        return next((value[key] for key in ('str', 'bool', 'int', 'float') if key in value), None)
    for route, receipt in routes.items():
        if receipt.get('package_mode') != mode:
            raise RuntimeError('Planet route package mode mismatch')
        common = receipt.get('effective_config') or {}
        if (option(common, 'enabled') is not True or option(common, 'options:planet_hop:curve') != 'linear' or
                option(common, 'options:planet_hop:duration') != duration_ms or
                option(common, 'options:planet_hop:overlay_mode') != 'hud' or
                option(common, 'options:planet_hop:planet_layout') != layout):
            raise RuntimeError('Planet route native options do not match the witness')
        if route != 'package' and ((receipt.get('effective_config') or {}).get('effect') or {}).get('str') != '':
            raise RuntimeError('Planet native route has a custom effect')
        if route != 'package' and receipt.get('bundle_receipt') is not None:
            raise RuntimeError('Planet native route unexpectedly reports a bundle')
    package = routes['package']
    config = package.get('effective_config') or {}
    manifest, selector = planet_expected_manifest(layout)
    if mode == 'explicit':
        if (option(config, 'effect') != '/evidence/marked-package/' + manifest or
                option(config, 'effect_duration') != duration_ms or package.get('bundle_receipt') is not None or
                item.get('bundle_provenance') is not None):
            raise RuntimeError('Planet explicit package selection mismatch')
        return
    if source_root is None:
        raise RuntimeError('Planet automatic mode lacks a frozen source bundle')
    staged_root = Path(stage) / str(PLANET_BUNDLE_ROOT).lstrip('/')
    if staged_root.is_symlink() or not staged_root.resolve(strict=True).is_relative_to(Path(stage).resolve(strict=True)):
        raise RuntimeError('Planet staged bundle escapes its private stage')
    metadata_path = Path(stage) / 'planet-bundle.json'
    metadata = json.loads(metadata_path.read_text())
    validate_planet_auto_bundle(staged_root, metadata, layout, plugin)
    if planet_bundle_digests(source_root) != metadata['source_files'] or item.get('bundle_provenance') != metadata:
        raise RuntimeError('Planet staged provenance does not match the frozen normal bundle')
    if (option(config, 'effect') != '' or option(config, 'effect_parameters') != '{}' or
            option(config, 'effect_duration') != 600):
        raise RuntimeError('Planet automatic mode does not retain default custom-effect settings')
    manifest_path = str(PLANET_BUNDLE_ROOT / 'planet_hop' / manifest)
    receipt = {'bundle_root': str(PLANET_BUNDLE_ROOT), 'expected_selector': selector,
               'manifest_path': manifest_path, 'manifest_sha256': metadata['manifest_sha256'],
               'present_path': str(PLANET_BUNDLE_ROOT / 'planet_hop/present.frag'),
               'present_sha256': metadata['marked_present_sha256']}
    if (package.get('bundle_receipt') != receipt or
            item.get('marked_manifest_sha256') != metadata['manifest_sha256'] or
            item.get('marked_present_sha256') != metadata['marked_present_sha256']):
        raise RuntimeError('Planet automatic expected manifest/marker receipt mismatch')


def validate_planet_matches(evidence_output, routes, matched):
    """Bind each comparison to real per-route frames, PTS and independent coverage."""
    import math
    import numpy as np
    from PIL import Image, UnidentifiedImageError
    from smoke_live_phase_compare import marker as decode_marker

    def number(value):
        return type(value) in (int, float) and math.isfinite(value)

    def image_file(route, value):
        if not isinstance(value, str):
            raise RuntimeError('Planet image path is not a string')
        image = Path(value)
        if (not image.is_absolute() or image.parts[:3] != ('/', 'evidence', route) or
                '..' in image.parts or image.suffix.lower() != '.png'):
            raise RuntimeError(f'Planet image path is outside its route: {value}')
        base = evidence_output.resolve(strict=True)
        route_path = evidence_output / route
        root = route_path.resolve(strict=True)
        actual = (evidence_output / image.relative_to('/evidence')).resolve(strict=True)
        if (route_path.is_symlink() or not root.is_relative_to(base) or
                not actual.is_relative_to(root) or not actual.is_file()):
            raise RuntimeError(f'Planet image is missing or escapes its route: {value}')
        try:
            with Image.open(actual) as opened:
                if opened.format != 'PNG':
                    raise RuntimeError(f'Planet image is not PNG: {value}')
                opened.verify()
        except (OSError, UnidentifiedImageError) as error:
            raise RuntimeError(f'Planet image cannot be decoded: {value}') from error
        stat = actual.stat()
        return (stat.st_dev, stat.st_ino), actual

    decoded = {}
    def verify_pixels(identity, actual, receipt, phase, hud, expected_marker):
        width, height, sf = receipt.get('width'), receipt.get('height'), receipt.get('scale_factor')
        if (type(width) is not int or type(height) is not int or width <= 0 or height <= 0 or
                not number(sf) or sf <= 0):
            raise RuntimeError('Planet route dimensions are invalid')
        key = (identity, width, height, sf)
        if key not in decoded:
            try:
                with Image.open(actual) as opened:
                    image = opened.convert('RGB')
                    image.load()
            except (OSError, UnidentifiedImageError) as error:
                raise RuntimeError(f'Planet frame cannot be decoded: {actual}') from error
            if image.size != (round(width * sf), round(height * sf)):
                raise RuntimeError(f'Planet frame dimensions do not match its route: {actual}')
            pixels = np.asarray(image)
            tagged = (decode_marker(pixels, (0, max(0, image.height - 70), 70, image.height)) or
                      decode_marker(pixels, (0, 0, 70, min(70, image.height))))
            px = round((width - 460 + 187) * sf)
            py = round((int(height * .47) + 82) * sf)
            if not (0 <= px < image.width and 0 <= py < image.height):
                raise RuntimeError('Planet HUD sample is outside the frame')
            rgb = image.getpixel((px, py))
            observed_hud = 0 if rgb[0] > 220 and rgb[2] < 35 else 1 if rgb[2] > 220 and rgb[0] < 35 else None
            decoded[key] = (tagged, observed_hud)
        tagged, observed_hud = decoded[key]
        if (tagged is None or tagged[0] != phase or list(tagged[1]) != list(expected_marker) or
                observed_hud != hud):
            raise RuntimeError(f'Planet frame pixels do not match phase/marker/HUD receipt: {actual}')

    independent = []
    used = {'native': set(), 'package': set(), 'native-no-blur': set()}
    for row in matched:
        hud = row.get('hud_frame')
        fields = ('native_phase', 'package_phase', 'no_blur_phase', 'blur_control_top_mad',
                  'blur_control_outside_mad', 'planet_mask_overlap', 'native_control_overlap')
        if (type(hud) is not int or hud not in (0, 1) or any(not number(row.get(k)) for k in fields) or
                not row.get('native_popup') or not row.get('package_popup') or
                abs(row['native_phase'] - row['package_phase']) > .003 or
                abs(row['native_phase'] - row['no_blur_phase']) > .005 or
                row['blur_control_top_mad'] <= max(1.0, 2 * row['blur_control_outside_mad']) or
                row['planet_mask_overlap'] < max(.70, row['native_control_overlap'] - .15)):
            raise RuntimeError('Planet matched popup/blur/landmark controls incomplete')
        pts = row.get('native_package_control_recording_pts_seconds')
        if not isinstance(pts, list) or len(pts) != 3 or not all(number(value) for value in pts):
            raise RuntimeError('Planet matched frame PTS are not three finite numbers')
        identities = {}
        for index, (route, prefix) in enumerate((('native', 'native'), ('package', 'package'),
                                                  ('native-no-blur', 'no_blur'))):
            phase, image, marker = row.get(prefix + '_phase'), row.get(prefix + '_image'), row.get(prefix + '_marker')
            if not isinstance(marker, (list, tuple)) or len(marker) != 4 or not all(number(x) for x in marker):
                raise RuntimeError(f'Planet {route} marker is invalid')
            receipt = routes[route]
            sample = [phase, hud, image, list(marker)]
            if sample not in receipt.get('samples', []):
                raise RuntimeError(f'Planet {route} matched frame is not a route sample')
            recorded = receipt.get('frame_pts', {}).get(image)
            if not number(recorded) or recorded != pts[index]:
                raise RuntimeError(f'Planet {route} PTS does not match its frame')
            identities[route], actual = image_file(route, image)
            verify_pixels(identities[route], actual, receipt, phase, hud, marker)
        if len(set(identities.values())) != 3:
            raise RuntimeError('Planet comparison reused the same file across routes')
        if not any(identities[route] in used[route] for route in used):
            independent.append(row)
            for route in used:
                used[route].add(identities[route])
    if (any(sum(row['hud_frame'] == state for row in independent) < 2 for state in (0, 1)) or
            any(not any(lo <= row['native_phase'] < hi for row in independent)
                for lo, hi in ((.05, .30), (.30, .70), (.70, .95)))):
        raise RuntimeError('Planet independent HUD/phase frame coverage incomplete')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plugin', type=Path, required=True, help='prebuilt Hyprimate plugin (read-only)')
    parser.add_argument('--modules', type=Path, default=Path('/usr/lib/modules') / os.uname().release)
    parser.add_argument('--timeout', type=int, default=120)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--cube-pairs', action='store_true',
                      help='run the preregistered solid Cube paired workload instead of smoke')
    mode.add_argument('--cube-preflight', action='store_true',
                      help='check one native and one package route without a comparison')
    mode.add_argument('--cube-coverage', action='store_true',
                      help='run Cube queued-turn, HDR-requested and gesture coverage in the guest')
    mode.add_argument('--lava-cutover', action='store_true',
                      help='run Lava scale/reload/gesture/boundary/concurrency checks in the guest')
    parser.add_argument('--lava-case', choices=('retreat', 'cancel', 'reverse', 'queued', 'callbacks', 'privacy', 'scale', 'transform', 'reload', 'output-recreate', 'larger', 'concurrent'),
                        help='run one bounded Lava lifecycle witness')
    parser.add_argument('--lava-route', choices=('native', 'package'), default='package')
    parser.add_argument('--lava-mode', choices=('melt', 'burn-up'), default='burn-up')
    parser.add_argument('--lava-variant', choices=('cooling_flow', 'basalt_flow', 'pahoehoe', 'crust_plates'), default='crust_plates')
    mode.add_argument('--planet-live-witness', action='store_true',
                      help='run the native/control/package Planet popup witness in a private Mesa vkms guest')
    parser.add_argument('--planet-native-plugin', type=Path, help='frozen marked native Planet plugin')
    parser.add_argument('--planet-layout', choices=('focused', 'monitor', 'all', 'solar_system'))
    parser.add_argument('--planet-window-mode', choices=('surface', 'floating', 'fade'))
    parser.add_argument('--planet-package-mode', choices=('explicit', 'automatic'), default='explicit')
    parser.add_argument('--planet-duration-ms', type=int, choices=(8000, 16000), default=8000,
                        help='bounded matched Planet diagnostic duration per route')
    parser.add_argument('--planet-bundled-root', type=Path, help='frozen installed bundle root for automatic Planet')
    mode.add_argument('--rotation-pairs', action='store_true',
                      help='run Rotation per-style paired timing (all four gap fills) in the guest')
    parser.add_argument('--rotation-native-plugin', type=Path,
                        help='frozen native Rotation plugin for --rotation-pairs')
    mode.add_argument('--rotation-popup', action='store_true',
                      help='run Rotation live HUD popup and blur visual evidence in the private guest')
    parser.add_argument('--rotation-bundled-root', type=Path,
                        help='compile-time bundled shader root for Rotation popup or Smoke workspace evidence')
    parser.add_argument('--rotation-modes', default='morph,background,wallpaper,still',
                        help='comma-separated popup gap fills')
    parser.add_argument('--cube-variant', choices=('solid', 'inside_out'), default='solid',
                        help='Cube variant for --cube-pairs/--cube-preflight (default: solid)')
    mode.add_argument('--swarm', action='store_true', help='run the private Swarm capture workload')
    mode.add_argument('--swarm-case', choices=('open-075', 'close-075', 'open-150', 'close-150',
                                                'move-100', 'resize-100'),
                      help='run one Swarm case for staging diagnostics')
    mode.add_argument('--liquid-bench', type=Path, metavar='MANIFEST',
                      help='run matched Liquid native/package timing on stock Mesa GLES 3.0')
    parser.add_argument('--liquid-diagnostic-short', action='store_true')
    parser.add_argument('--liquid-visual-only', action='store_true',
                        help='capture native/package Liquid visuals instead of timing')
    parser.add_argument('--liquid-pairs', type=int, default=8)
    parser.add_argument('--liquid-duration-ms', type=int, default=2400)
    parser.add_argument('--liquid-warmup', type=int, default=1)
    parser.add_argument('--liquid-min-samples', type=int, default=100)
    parser.add_argument('--liquid-phase', choices=('open', 'move', 'close', 'all'), default='all',
                      help='run only the specified Liquid phase (default: all)')
    mode.add_argument('--paper', metavar='SCALE:FADE_OR_all', nargs='?', const='all',
                      help='run Paper Move/Resize-to-Close snapshot evidence (e.g. 1.25:0, or all)')
    mode.add_argument('--cloth', action='store_true', help='run stock Cloth snapshot evidence on guest Mesa')
    parser.add_argument('--cloth-transition', type=Path, help='built Cloth transition effect.json')
    parser.add_argument('--cloth-move', type=Path, help='built Cloth Move effect.json')
    parser.add_argument('--cloth-resize', type=Path, help='built Cloth Resize effect.json')
    parser.add_argument('--cloth-bundled-root', type=Path, help='absolute bundled shader root compiled into plugin, beneath /var/tmp')
    mode.add_argument('--swarm-acceptance', action='store_true',
                      help='run the native Swarm acceptance probe on guest vkms')
    mode.add_argument('--smoke-evidence', action='store_true',
                      help='run native and package Smoke captures in the private guest')
    mode.add_argument('--smoke-workspace-only', action='store_true',
                      help='run only selected Smoke workspace scales, without visual or concurrency cases')
    mode.add_argument('--smoke-live', action='store_true',
                      help='record one native/package Smoke lifecycle on guest Mesa VKMS')
    mode.add_argument('--smoke-resize-pairs', action='store_true',
                      help='run the existing paired Smoke Resize benchmark in the private guest')
    mode.add_argument('--smoke-close-pairs', action='store_true',
                      help='run the existing paired Smoke Close benchmark in the private guest')
    mode.add_argument('--smoke-move-concurrency', action='store_true',
                      help='run paired Smoke Move with concurrency 1, 2, 4 and 8 in the private guest')
    mode.add_argument('--smoke-cold-pairs', action='store_true',
                      help='run fresh-compositor cold and warm Smoke Open diagnostics in the private guest')
    mode.add_argument('--bubble', action='store_true',
                      help='run the Bubble package lifecycle witness in the private guest')
    mode.add_argument('--bubble-wake', action='store_true',
                      help='run the Bubble wake and retirement witness on the private patched host')
    mode.add_argument('--bubble-stock', action='store_true',
                      help='run stock-default bundled Bubble lifecycle evidence on guest Mesa (not the patched --bubble-wake host)')
    mode.add_argument('--worker-proof', action='store_true',
                      help='run private patched delayed-owner worker proof and revocation on guest vkms')
    mode.add_argument('--retained-close', type=Path, metavar='WASM_MANIFEST',
                      help='run independent GLSL and built WASM retained Close fixtures on stock guest Mesa')
    mode.add_argument('--worker-handoff', type=Path, metavar='PACKAGE_DIR',
                      help='run independent built worker-handoff-witness package dir (Open/Move/Resize->Close) on stock guest Mesa')
    parser.add_argument('--hyprland', type=Path, help='private patched Hyprland executable')
    parser.add_argument('--hyprctl', type=Path, help='matching private hyprctl executable')
    parser.add_argument('--private-libs', type=Path, help='complete matching private runtime library directory')
    parser.add_argument('--worker-package', type=Path, help='built worker witness effect.json')
    parser.add_argument('--private-capture-timing', action='store_true',
                        help='use a private timing-patched host for paired Smoke diagnostics')
    parser.add_argument('--smoke-private-diagnostics', choices=('lifecycle', 'timing'),
                        help='enable lifecycle or timing diagnostics for regular paired Smoke Close only')
    parser.add_argument('--smoke-output-timing', action='store_true',
                        help='enable output timing for paired Smoke benchmark modes')
    parser.add_argument('--close-diagnostics', action='store_true',
                        help='enable existing synchronous close evidence in the Bubble guest')
    parser.add_argument('--smoke-pairs', type=int, default=8,
                        help='independent pairs for paired Smoke benchmarks (minimum 8)')
    parser.add_argument('--smoke-warmup', type=int, default=1,
                        help='warmup transitions per route and phase for paired Smoke')
    parser.add_argument('--smoke-resume-evidence', type=Path, metavar='HOST_EVIDENCE_DIR',
                        help='copy a previous paired Smoke evidence directory into the new guest')
    parser.add_argument('--smoke-max-new-pairs', type=int, metavar='N',
                        help='run at most N missing pairs in a paired Smoke benchmark')
    parser.add_argument('--smoke-duration-ms', type=int, metavar='MS',
                        help='override the regular paired Smoke phase duration (1–60000 ms)')
    parser.add_argument('--four-window-smoke', action='store_true',
                        help='run the four-owner Smoke witness in the private guest')
    parser.add_argument('--workspace-smoke', action='store_true',
                        help='run the Smoke workspace witness in the private guest')
    parser.add_argument('--smoke-workspace-scales', nargs='+', choices=('075', '150'),
                        help='workspace-only cases: 075 and/or 150 (default: both)')
    parser.add_argument('--smoke-workspace-cases', nargs='+',
                        choices=('native-during-false', 'native-during-true',
                                 'package-during-false', 'package-during-true'),
                        help='workspace-only route/policy cases (default: all four)')
    parser.add_argument('--workspace-probe', type=Path,
                        help='matching BUILD_TESTING workspace swipe probe')
    parser.add_argument('--paper-close', type=Path, help='Paper crumple Close package effect.json')
    parser.add_argument('--paper-move', type=Path, help='Paper Move package effect.json')
    parser.add_argument('--paper-resize', type=Path, help='Paper Resize package effect.json')
    parser.add_argument('--swarm-package', type=Path, help='ordinary Swarm package effect.json')
    parser.add_argument('--swarm-acceptance-probe', type=Path,
                        help='prebuilt native Swarm acceptance probe DSO')
    parser.add_argument('--smoke-package', type=Path, help='ordinary Smoke package effect.json')
    parser.add_argument('--smoke-native-plugin', type=Path, help='frozen native Smoke reference plugin')
    parser.add_argument('--bubble-package', type=Path, help='built Bubble package effect.json')
    parser.add_argument('--bubble-bundled-root', type=Path, help='absolute bundled shader root compiled into plugin, beneath /var/tmp')
    args = parser.parse_args()
    if args.smoke_workspace_scales is not None and not args.smoke_workspace_only:
        parser.error('--smoke-workspace-scales requires --smoke-workspace-only')
    if args.smoke_workspace_cases is not None and not args.smoke_workspace_only:
        parser.error('--smoke-workspace-cases requires --smoke-workspace-only')
    if args.smoke_workspace_cases and len(args.smoke_workspace_cases) != len(set(args.smoke_workspace_cases)):
        parser.error('--smoke-workspace-cases must not contain duplicates')
    if args.smoke_workspace_only:
        if args.workspace_smoke or args.four_window_smoke or args.close_diagnostics:
            parser.error('--smoke-workspace-only cannot be combined with other witnesses')
        args.workspace_smoke = True
    rotation_modes = args.rotation_modes.split(',')
    if not rotation_modes or not set(rotation_modes) <= {'morph', 'background', 'wallpaper', 'still'}:
        parser.error('--rotation-modes must name Rotation gap fills')
    if args.rotation_bundled_root:
        root = args.rotation_bundled_root
        if not (args.rotation_popup or args.workspace_smoke) or not root.is_absolute() or root.parts[:3] != ('/', 'var', 'tmp') or '..' in root.parts or len(root.parts) < 5:
            parser.error('--rotation-bundled-root requires Rotation popup or Smoke workspace evidence and an absolute path beneath /var/tmp')
        if not (root / 'rotation/effect.json').is_file():
            parser.error('--rotation-bundled-root must contain rotation/effect.json')
    if args.liquid_visual_only and not args.liquid_bench:
        parser.error('--liquid-visual-only requires --liquid-bench')
    if args.liquid_bench:
        if args.liquid_bench.name != 'effect.json' or not args.liquid_bench.is_file():
            parser.error('--liquid-bench must name an existing effect.json')
        if args.liquid_diagnostic_short:
            args.liquid_pairs, args.liquid_duration_ms = 1, 800
            args.liquid_warmup, args.liquid_min_samples = 0, 8
    private_host = args.worker_proof or args.bubble_wake or args.private_capture_timing
    host_inputs = (args.hyprland, args.hyprctl, args.private_libs)
    if private_host and not all(host_inputs):
        parser.error('private host requires --hyprland, --hyprctl and --private-libs')
    if args.worker_proof and not args.worker_package:
        parser.error('--worker-proof requires --worker-package')
    if not args.worker_proof and args.worker_package:
        parser.error('--worker-package requires --worker-proof')
    if not private_host and any(host_inputs):
        parser.error('private host inputs require --worker-proof, --bubble-wake or --private-capture-timing')
    if args.smoke_private_diagnostics and not args.smoke_close_pairs:
        parser.error('--smoke-private-diagnostics requires regular paired --smoke-close-pairs')
    if args.smoke_private_diagnostics and args.smoke_cold_pairs:
        parser.error('--smoke-private-diagnostics cannot be combined with cold Smoke pairs')
    if args.smoke_private_diagnostics and (
            args.smoke_resize_pairs or args.smoke_move_concurrency or args.smoke_cold_pairs
            or args.smoke_evidence or args.four_window_smoke or args.workspace_smoke
            or args.cube_pairs or args.cube_preflight or args.cube_coverage or args.swarm or args.swarm_case
            or args.swarm_acceptance or args.bubble or args.bubble_wake or args.bubble_stock or args.worker_proof):
        parser.error('--smoke-private-diagnostics requires regular paired Close only')
    if args.private_capture_timing and not (args.smoke_resize_pairs or args.smoke_close_pairs or args.smoke_move_concurrency or args.smoke_cold_pairs):
        parser.error('--private-capture-timing requires a paired Smoke mode')
    if args.smoke_output_timing and not (args.smoke_resize_pairs or args.smoke_close_pairs
                                         or args.smoke_move_concurrency or args.smoke_cold_pairs):
        parser.error('--smoke-output-timing requires a paired Smoke mode')
    if args.smoke_duration_ms is not None:
        if not (args.smoke_resize_pairs or args.smoke_close_pairs or args.smoke_move_concurrency):
            parser.error('--smoke-duration-ms requires a regular paired Close, Resize or Move Smoke mode')
        if not 1 <= args.smoke_duration_ms <= 60000:
            parser.error('--smoke-duration-ms must be between 1 and 60000')
    if args.worker_proof and (args.four_window_smoke or args.workspace_smoke or args.close_diagnostics):
        parser.error('--worker-proof cannot be combined with other witnesses')
    swarm = args.swarm or bool(args.swarm_case)
    if args.cloth:
        if not all((args.cloth_transition, args.cloth_move, args.cloth_resize, args.cloth_bundled_root)):
            parser.error('--cloth requires all three manifests and --cloth-bundled-root')
        root = args.cloth_bundled_root
        if not root.is_absolute() or root.parts[:3] != ('/', 'var', 'tmp') or '..' in root.parts or len(root.parts) < 5:
            parser.error('--cloth-bundled-root must be an absolute path beneath /var/tmp')
    if args.bubble_stock:
        if not args.bubble_bundled_root:
            parser.error('--bubble-stock requires --bubble-bundled-root (the compile-time bundled shader root, as for --cloth)')
        root = args.bubble_bundled_root
        if not root.is_absolute() or root.parts[:3] != ('/', 'var', 'tmp') or '..' in root.parts or len(root.parts) < 5:
            parser.error('--bubble-bundled-root must be an absolute path beneath /var/tmp')
    if args.paper:
        if not (args.paper_close and args.paper_move and args.paper_resize):
            parser.error('--paper requires --paper-close, --paper-move and --paper-resize')
        if args.paper != 'all' and not re.fullmatch(r'(0\.75|1|1\.25|1\.5):[01]', args.paper):
            parser.error('--paper must be all or SCALE:FADE with scale 0.75, 1, 1.25 or 1.5')
    if args.lava_case and not args.lava_cutover:
        parser.error('--lava-case requires --lava-cutover')
    if args.planet_live_witness:
        if not args.planet_native_plugin or not args.planet_native_plugin.is_file():
            parser.error('--planet-live-witness requires an existing --planet-native-plugin')
        if not args.planet_layout or not args.planet_window_mode:
            parser.error('--planet-live-witness requires --planet-layout and --planet-window-mode')
        if args.planet_layout == 'focused' and args.planet_window_mode == 'floating':
            parser.error('focused Planet does not support floating window mode')
        if args.planet_package_mode == 'automatic':
            root = args.planet_bundled_root
            if (not root or not root.is_absolute() or root.parts[:3] != ('/', 'var', 'tmp') or
                    '..' in root.parts or root.is_symlink() or not root.is_dir() or
                    not root.resolve().is_relative_to(Path('/var/tmp'))):
                parser.error('automatic Planet requires --planet-bundled-root beneath /var/tmp')
        elif args.planet_bundled_root:
            parser.error('--planet-bundled-root requires automatic Planet mode')
    elif (any((args.planet_native_plugin, args.planet_layout, args.planet_window_mode, args.planet_bundled_root)) or
          args.planet_package_mode != 'explicit' or args.planet_duration_ms != 8000):
        parser.error('Planet options require --planet-live-witness')
    if args.rotation_pairs and (not args.rotation_native_plugin or not args.rotation_native_plugin.is_file()):
        parser.error('--rotation-pairs requires an existing --rotation-native-plugin')
    if args.rotation_native_plugin and not args.rotation_pairs:
        parser.error('--rotation-native-plugin requires --rotation-pairs')
    cube = args.cube_pairs or args.cube_preflight or args.cube_coverage
    if (args.cube_coverage or args.lava_cutover) and not args.workspace_probe:
        parser.error('--workspace-probe is required for --cube-coverage or --lava-cutover')
    if args.workspace_smoke and not args.workspace_probe:
        parser.error('--workspace-probe is required for --workspace-smoke')
    if args.smoke_live and (args.four_window_smoke or args.workspace_smoke or args.close_diagnostics):
        parser.error('--smoke-live records one lifecycle only; run other witnesses separately')
    smoke_pairs = args.smoke_resize_pairs or args.smoke_close_pairs or args.smoke_move_concurrency or args.smoke_cold_pairs
    smoke_guest = args.smoke_evidence or args.smoke_live or args.four_window_smoke or args.workspace_smoke or smoke_pairs
    guest_evidence = bool(args.cloth or args.retained_close or args.worker_handoff or args.liquid_bench or args.paper or
                          args.swarm_acceptance or smoke_guest or args.bubble or args.bubble_wake or args.bubble_stock or
                          args.worker_proof or args.cube_coverage or args.lava_cutover or args.rotation_pairs or args.rotation_popup or args.planet_live_witness)
    try:
        resume_source = validate_smoke_resume(args)
    except ValueError as exc:
        parser.error(str(exc))
    if args.smoke_move_concurrency and args.smoke_pairs != 8:
        parser.error('--smoke-pairs must be 8 for --smoke-move-concurrency')
    if swarm and not args.swarm_package:
        parser.error('--swarm-package is required for Swarm workloads')
    if args.swarm_acceptance:
        if not args.swarm_package or not args.swarm_acceptance_probe:
            parser.error('--swarm-acceptance requires --swarm-package and --swarm-acceptance-probe')
        if args.swarm_package.name != 'effect.json' or not args.swarm_package.is_file():
            parser.error('--swarm-package must name an existing effect.json')
        if not args.swarm_acceptance_probe.is_file():
            parser.error('--swarm-acceptance-probe must name an existing file')
        if not args.plugin.is_file():
            parser.error('--plugin must name an existing file')
        if args.four_window_smoke or args.workspace_smoke or args.close_diagnostics:
            parser.error('--swarm-acceptance cannot be combined with other witnesses')
    elif args.swarm_acceptance_probe:
        parser.error('--swarm-acceptance-probe requires --swarm-acceptance')
    if smoke_guest and not args.smoke_package:
        parser.error('--smoke-package is required for Smoke evidence')
    if (args.bubble or args.bubble_wake or args.bubble_stock) and not args.bubble_package:
        parser.error('--bubble-package is required for Bubble evidence')
    if args.bubble and (args.four_window_smoke or args.workspace_smoke):
        parser.error('--bubble cannot be combined with Smoke witnesses')
    if args.bubble_wake and (args.four_window_smoke or args.workspace_smoke or args.close_diagnostics):
        parser.error('--bubble-wake cannot be combined with other witnesses')
    if args.bubble_stock and (args.four_window_smoke or args.workspace_smoke or args.close_diagnostics):
        parser.error('--bubble-stock cannot be combined with other witnesses; it is stock-host evidence, not --bubble-wake or --bubble close diagnostics')
    if args.close_diagnostics and not args.bubble:
        parser.error('--close-diagnostics requires --bubble')
    if args.retained_close and (args.retained_close.name != 'effect.json' or
            not args.retained_close.is_file() or not (args.retained_close.parent / 'simulation.wasm').is_file()):
        parser.error('--retained-close requires the built retained-close-lifecycle effect.json')
    if args.worker_handoff and not (args.worker_handoff.is_dir() and
            (args.worker_handoff / 'simulation.wasm').is_file() and all(
                (args.worker_handoff / name).is_file() for name in (
                    'effect.open-close.json', 'effect.move.json',
                    'effect.resize.json', 'effect.close.json'))):
        parser.error('--worker-handoff requires the built worker-handoff-witness package directory')
    if args.timeout <= 0:
        parser.error('--timeout must be positive')
    modules = args.modules.resolve(strict=True)
    kernel = (modules / 'vmlinuz').resolve(strict=True)
    plugin = args.plugin.resolve(strict=True)
    output = Path(tempfile.mkdtemp(prefix='hyprimate-hypr-vkms-vm-', dir='/var/tmp'))
    print(f'Private evidence directory: {output}', flush=True)
    stage, init = output / 'runtime', output / 'initramfs-root'
    stage.mkdir(mode=0o700)
    init.mkdir(mode=0o700)

    def copy(source, destination=None):
        source = Path(source)
        destination = stage / str(destination or source).lstrip('/')
        destination.parent.mkdir(parents=True, exist_ok=True)
        if not destination.exists():
            shutil.copy2(source.resolve(strict=True), destination)

    def executable(source, destination=None, library_path=None):
        copy(source, destination)
        env = os.environ.copy()
        if private_host:
            env['LD_LIBRARY_PATH'] = str(args.private_libs.resolve(strict=True))
        if library_path:
            env['LD_LIBRARY_PATH'] = str(library_path)
        deps = run(['ldd', source], capture_output=True, text=True, env=env).stdout
        if 'not found' in deps:
            raise RuntimeError(f'missing dependency for {source}: {deps}')
        if library_path:
            match = re.search(r'^\s*hyprimate\.so\s+=>\s+(\S+)', deps, re.MULTILINE)
            if not match or Path(match.group(1)).resolve() != plugin:
                raise RuntimeError('probe must link to the supplied hyprimate.so')
        for path in re.findall(r'(?<!\S)(/[^\s]+)\s+\(0x[0-9a-fA-F]+\)', deps):
            if library_path and Path(path).resolve() == plugin:
                continue
            copy(path, '/usr/lib/' + Path(path).name if not path.startswith('/usr/') else None)
            if private_host and path.startswith('/nix/store/'):
                copy(path)
        if private_host:
            headers = run(['readelf', '-l', source], capture_output=True, text=True).stdout
            interpreter = re.search(r'Requesting program interpreter: ([^]]+)', headers)
            if interpreter and interpreter.group(1).startswith('/nix/store/'):
                copy(interpreter.group(1))

    for binary in ('hyprctl', 'Hyprland', 'weston-simple-shm', 'bash', 'cat', 'sleep', 'jq', 'awk', 'nm'):
        source = (getattr(args, binary.lower()) if private_host and binary in ('Hyprland', 'hyprctl')
                  else Path('/usr/bin') / binary)
        executable(source, '/usr/bin/' + binary)
    if private_host:
        libs = args.private_libs.resolve(strict=True)
        if not libs.is_dir():
            parser.error('--private-libs must be a directory')
        shutil.copytree(libs, stage / 'private-lib', symlinks=False)
        for library in libs.rglob('*.so*'):
            if library.is_file() and not library.is_symlink():
                executable(library, '/private-lib/' + str(library.relative_to(libs)))
    if args.private_capture_timing:
        (stage / 'private-capture-timing').touch()
    if args.worker_proof:
        package = args.worker_package.resolve(strict=True)
        if package.name != 'effect.json':
            parser.error('--worker-package must name effect.json')
        for name in ('effect.json', 'witness.wasm', 'foreground.frag', 'marker.vert', 'marker.frag'):
            if not (package.parent / name).is_file():
                parser.error(f'missing worker fixture asset: {name}')
        shutil.copytree(package.parent, stage / 'artifacts/worker')
        (stage / 'worker-proof').write_text('hyprimate-worker-vkms-v1\n')
        copy(HERE / 'private_vkms_worker_guest.py', '/private_vkms_worker_guest.py')
    if smoke_pairs or args.liquid_bench or args.rotation_pairs:
        executable('/usr/bin/ps')
    executable(plugin, '/artifacts/hyprimate.so')
    if args.swarm_acceptance:
        probe = args.swarm_acceptance_probe.resolve(strict=True)
        executable(probe, '/artifacts/swarm-native-pass-probe.so', plugin.parent)
    for library in ('/usr/lib/libEGL_mesa.so.0', '/usr/lib/gbm/dri_gbm.so',
                    '/usr/lib/dri/kms_swrast_dri.so', '/usr/lib/dri/swrast_dri.so',
                    '/usr/lib/dri/vkms_dri.so', *map(str, Path('/usr/lib').glob('libgallium-*.so'))):
        executable(library)
    copy('/usr/lib64/ld-linux-x86-64.so.2', '/usr/lib/ld-linux-x86-64.so.2')
    copy('/usr/share/glvnd/egl_vendor.d/50_mesa.json')
    shutil.copytree('/usr/share/xkeyboard-config-2', stage / 'usr/share/X11/xkb')
    shutil.copytree(ROOT / 'effects/diffusion', stage / 'artifacts/diffusion')
    if cube:
        shutil.copytree(ROOT / 'effects/cube', stage / 'artifacts/cube')
        (stage / 'cube-mode').write_text('preflight\n' if args.cube_preflight else 'pairs\n')
        (stage / 'cube-variant').write_text(args.cube_variant + '\n')
    if args.cube_coverage:
        copy(HERE / 'private_vkms_cube_guest.py', '/private_vkms_cube_guest.py')
        copy(args.workspace_probe, '/artifacts/workspace-swipe-probe.so')
    if args.lava_cutover:
        shutil.copytree(ROOT / 'effects/lava', stage / 'artifacts/lava')
        (stage / 'lava-mode').write_text('cutover\n')
        if args.lava_case:
            (stage / 'lava-case.json').write_text(json.dumps(dict(
                case=args.lava_case, route=args.lava_route, mode=args.lava_mode,
                variant=args.lava_variant)))
        copy(HERE / 'private_vkms_lava_guest.py', '/private_vkms_lava_guest.py')
        copy(args.workspace_probe, '/artifacts/workspace-swipe-probe.so')
    if args.planet_live_witness:
        executable(args.planet_native_plugin.resolve(strict=True), '/artifacts/hyprimate-planet-native.so')
        if args.planet_package_mode == 'automatic':
            source_root = args.planet_bundled_root.resolve(strict=True)
            metadata = prepare_planet_auto_bundle(source_root, stage / str(PLANET_BUNDLE_ROOT).lstrip('/'),
                                                  args.planet_layout, plugin)
            validate_planet_auto_bundle(stage / str(PLANET_BUNDLE_ROOT).lstrip('/'), metadata, args.planet_layout, plugin)
            (stage / 'planet-bundle.json').write_text(json.dumps(metadata, sort_keys=True))
            shutil.copytree(source_root / 'planet_hop', stage / 'artifacts/planet')
        else:
            shutil.copytree(ROOT / 'effects/planet-hop', stage / 'artifacts/planet')
        (stage / 'project/effects').mkdir(parents=True, exist_ok=True)
        (stage / 'project/effects/planet-hop').symlink_to('../../artifacts/planet', target_is_directory=True)
        (stage / 'planet-live.json').write_text(json.dumps({'layout': args.planet_layout,
                    'window_mode': args.planet_window_mode, 'package_mode': args.planet_package_mode,
                    'duration_ms': args.planet_duration_ms}))
        # Existing guest init uses this marker solely to mount evidence and fonts.
        (stage / 'rotation-pairs').write_text('visual\n')
        copy(HERE / 'private_vkms_planet_guest.py', '/private_vkms_planet_guest.py')
        executable(ROOT / '.project-manager/tools/usr/bin/wf-recorder', '/usr/bin/wf-recorder')
        executable('/usr/bin/ffmpeg')
        executable('/usr/bin/ffprobe')
    if args.rotation_pairs:
        executable(args.rotation_native_plugin.resolve(strict=True), '/artifacts/hyprimate-rotation-native.so')
        shutil.copytree(ROOT / 'effects/rotation', stage / 'artifacts/rotation')
        (stage / 'rotation-pairs').write_text('8\n')
        copy(HERE / 'private_vkms_rotation_guest.py', '/private_vkms_rotation_guest.py')
    if args.rotation_popup:
        rotation = (args.rotation_bundled_root / 'rotation' if args.rotation_bundled_root
                    else ROOT / 'effects/rotation')
        shutil.copytree(rotation, stage / 'artifacts/rotation')
        if args.rotation_bundled_root:
            (stage / 'rotation-bundled-root').write_text(str(args.rotation_bundled_root) + '\n')
        (stage / 'rotation-pairs').write_text('visual\n')  # Mount writable evidence and fonts.
        (stage / 'rotation-modes').write_text(args.rotation_modes + '\n')
        copy(HERE / 'private_vkms_rotation_popup_guest.py', '/private_vkms_rotation_popup_guest.py')
        executable(ROOT / '.project-manager/tools/usr/bin/wf-recorder', '/usr/bin/wf-recorder')
        executable('/usr/bin/ffmpeg')
    if swarm:
        package = args.swarm_package.resolve(strict=True)
        shutil.copytree(package.parent, stage / 'artifacts/swarm')
        (stage / 'swarm-mode').write_text((args.swarm_case or 'all') + '\n')
        copy(HERE / 'private_vkms_swarm_guest.py', '/private_vkms_swarm_guest.py')
    if args.liquid_bench:
        shutil.copytree(args.liquid_bench.resolve(strict=True).parent, stage / 'artifacts/liquid')
        (stage / 'liquid-mode').write_text(json.dumps({
            'pairs': args.liquid_pairs, 'duration_ms': args.liquid_duration_ms,
            'warmup': args.liquid_warmup, 'min_samples': args.liquid_min_samples,
            'diagnostic_short': args.liquid_diagnostic_short,
            'visual_only': args.liquid_visual_only,
            'phase': args.liquid_phase}))
        copy(HERE / 'private_vkms_liquid_guest.py', '/private_vkms_liquid_guest.py')
    if args.paper:
        for name, source in (('close', args.paper_close), ('move', args.paper_move),
                             ('resize', args.paper_resize)):
            source = source.resolve(strict=True)
            if source.name != 'effect.json':
                parser.error('Paper packages must name effect.json')
            shutil.copytree(source.parent, stage / 'artifacts/paper' / name)
        (stage / 'paper-mode').write_text(args.paper + '\n')
        copy(HERE / 'private_vkms_paper_guest.py', '/private_vkms_paper_guest.py')
    if args.cloth:
        for name, source in (('cloth-transition', args.cloth_transition),
                             ('cloth-gpu', args.cloth_move), ('cloth-resize', args.cloth_resize)):
            source = source.resolve(strict=True)
            if source.name != 'effect.json' or not (source.parent / 'simulation.wasm').is_file():
                parser.error('Cloth packages must name a built effect.json with simulation.wasm')
            shutil.copytree(source.parent, stage / 'artifacts/cloth' / name)
        (stage / 'cloth-mode').write_text(str(args.cloth_bundled_root) + '\n')
        copy(HERE / 'private_vkms_cloth_guest.py', '/private_vkms_cloth_guest.py')
    if args.swarm_acceptance:
        # PID 1 uses the Swarm marker to mount writable evidence and staged fonts.
        (stage / 'swarm-mode').write_text('acceptance\n')
        shutil.copytree(args.swarm_package.resolve(strict=True).parent, stage / 'artifacts/swarm')
        copy(HERE / 'private_vkms_swarm_acceptance_guest.py', '/private_vkms_swarm_acceptance_guest.py')
    if args.bubble_stock:
        # Stock-default route: stage the built package as bubble beneath
        # artifacts/bubble so the guest can symlink the plugin's compile-time
        # bundled root (like Cloth) to it. No bubble-manifest: nothing here
        # selects this package explicitly, and this is not --bubble-wake.
        package = args.bubble_package.resolve(strict=True)
        if package.name != 'effect.json' or not (package.parent / 'simulation.wasm').is_file():
            parser.error('--bubble-stock requires the built bubble effect.json with simulation.wasm')
        shutil.copytree(package.parent, stage / 'artifacts/bubble/bubble')
        (stage / 'bubble-stock-mode').write_text(str(args.bubble_bundled_root) + '\n')
        copy(HERE / 'private_vkms_bubble_stock_guest.py', '/private_vkms_bubble_stock_guest.py')
    if args.bubble:
        package = args.bubble_package.resolve(strict=True)
        shutil.copytree(package.parent, stage / 'artifacts/bubble')
        (stage / 'bubble-manifest').write_text(package.name + '\n')
        if args.close_diagnostics:
            (stage / 'close-diagnostics').touch()
        copy(HERE / 'private_vkms_bubble_guest.py', '/private_vkms_bubble_guest.py')
    if args.bubble_wake:
        package = args.bubble_package.resolve(strict=True)
        if package.name != 'effect.json':
            parser.error('--bubble-package must name effect.json')
        shutil.copytree(package.parent, stage / 'artifacts/bubble')
        (stage / 'bubble-manifest').write_text(package.name + '\n')
        copy(HERE / 'private_vkms_bubble_wake_guest.py', '/private_vkms_bubble_wake_guest.py')
    if args.retained_close:
        directory = stage / 'artifacts/retained-close'
        shutil.copytree(HERE / 'fixtures/retained-close-glsl', directory / 'glsl')
        shutil.copytree(args.retained_close.resolve(strict=True).parent, directory / 'wasm')
        (stage / 'retained-close').touch()
        copy(HERE / 'private_vkms_retained_close_guest.py', '/private_vkms_retained_close_guest.py')
    if args.worker_handoff:
        shutil.copytree(args.worker_handoff.resolve(strict=True),
                        stage / 'artifacts/worker-handoff')
        (stage / 'worker-handoff').touch()
        copy(HERE / 'private_vkms_worker_handoff_guest.py', '/private_vkms_worker_handoff_guest.py')
    if smoke_guest:
        if args.smoke_native_plugin is None:
            parser.error('Smoke evidence requires --smoke-native-plugin for frozen native reference routes')
        from smoke_native_evidence import require_native_smoke
        require_native_smoke(args.smoke_native_plugin.resolve(strict=True))
        copy(args.smoke_native_plugin, '/artifacts/hyprimate-native.so')
        package = args.smoke_package.resolve(strict=True)
        shutil.copytree(package.parent, stage / 'artifacts/smoke')
        if args.workspace_smoke:
            bundled = (stage / 'artifacts/smoke' if args.rotation_bundled_root else
                       stage / 'usr/local/share/hyprimate/shaders/smoke')
            shutil.copytree(package.parent, bundled)
        (stage / 'smoke-manifest').write_text(package.name + '\n')
        copy(HERE / 'private_vkms_smoke_guest.py', '/private_vkms_smoke_guest.py')
        if args.smoke_live:
            copy(HERE / 'private_vkms_smoke_live_guest.py', '/private_vkms_smoke_live_guest.py')
            executable(ROOT / '.project-manager/tools/usr/bin/wf-recorder', '/usr/bin/wf-recorder')
            executable('/usr/bin/ffprobe')
        if args.workspace_smoke:
            copy(args.workspace_probe, '/artifacts/workspace-swipe-probe.so')
            if args.rotation_bundled_root:
                shutil.copytree(args.rotation_bundled_root / 'rotation', stage / 'artifacts/rotation')
                (stage / 'rotation-bundled-root').write_text(str(args.rotation_bundled_root) + '\n')
            else:
                shutil.copytree(ROOT / 'effects/rotation', stage / 'usr/local/share/hyprimate/shaders/rotation')
        (stage / 'smoke-witnesses').write_text(json.dumps({
            'four_window': args.four_window_smoke,
            'workspace': args.workspace_smoke,
            'workspace_only': args.smoke_workspace_only,
            'workspace_scales': args.smoke_workspace_scales or ['075', '150'],
            'workspace_cases': args.smoke_workspace_cases,
            'cold_pairs': args.smoke_cold_pairs,
            'close_pairs': args.smoke_close_pairs,
            'resize_pairs': args.smoke_resize_pairs,
            'move_concurrency': args.smoke_move_concurrency,
            'output_timing': args.smoke_output_timing,
            'private_diagnostics': args.smoke_private_diagnostics,
            'resume': resume_source is not None,
            'max_new_pairs': args.smoke_max_new_pairs,
            'duration_ms': args.smoke_duration_ms}))
        if smoke_pairs:
            (stage / 'smoke-pairs').write_text(str(args.smoke_pairs) + '\n')
            (stage / 'smoke-warmup').write_text(str(args.smoke_warmup) + '\n')
    if guest_evidence or swarm:
        # Include the session's subprocess entry points as well as Python imports;
        # construction_evidence starts both by filename, not through imports.
        pending = (['cloth_transition_evidence', 'private_vkms_liquid_guest', 'paper_scene', 'burn_evidence'] if args.cloth else
                   ['retained_close_recenter_witness', 'paper_scene', 'burn_evidence'] if args.retained_close else
                   ['worker_handoff_witness', 'paper_scene', 'burn_evidence'] if args.worker_handoff else
                   ['lava_cutover_evidence', 'paper_scene', 'burn_evidence'] if args.lava_cutover else
                   ['planet_popup_blur_evidence', 'paper_scene', 'burn_evidence'] if args.planet_live_witness else
                   ['rotation_popup_blur_evidence', 'paper_scene', 'burn_evidence'] if args.rotation_popup else
                   ['workspace_package_bench', 'paper_scene', 'burn_evidence'] if args.rotation_pairs else
                   ['window_package_bench', 'paper_scene', 'burn_evidence'] if args.liquid_bench else
                   ['paper_close_package_evidence', 'paper_scene', 'burn_evidence'] if args.paper else
                   ['private_vkms_bubble_stock_guest', 'paper_scene', 'burn_evidence'] if args.bubble_stock else
                   ['first_export_continuation_evidence', 'paper_scene', 'burn_evidence'] if args.worker_proof or args.bubble_wake else
                   ['bubble_package_evidence', 'paper_scene', 'burn_evidence'] if args.bubble else
                   ['cube_coverage_evidence', 'workspace_swipe_evidence', 'paper_scene',
                    'burn_evidence'] if args.cube_coverage else
                   ['swarm_acceptance_evidence', 'paper_scene', 'burn_evidence'] if args.swarm_acceptance else
                   ['swarm_open_evidence', 'swarm_close_evidence', 'swarm_move_evidence',
                    'swarm_resize_evidence', 'paper_scene'] if swarm else
                   ['smoke_native_evidence', 'concurrent_window_evidence', 'paper_scene',
                    'smoke_package_bench'] if smoke_pairs else
                   ['smoke_native_evidence', 'concurrent_window_evidence', 'paper_scene'])
        if args.smoke_live:
            pending.append('smoke_live_phase_evidence')
        if args.smoke_cold_pairs:
            pending.append('smoke_cold_bench')
        if args.four_window_smoke:
            pending.append('smoke_four_window_evidence')
        if args.workspace_smoke:
            pending.append('smoke_workspace_evidence')
        seen = set()
        while pending:
            name = pending.pop()
            source = HERE / (name + '.py')
            if name in seen or not source.is_file():
                continue
            seen.add(name)
            copy(source, '/project/tests/nested/' + source.name)
            for node in ast.walk(ast.parse(source.read_text())):
                if isinstance(node, ast.Import):
                    pending.extend(alias.name.split('.')[0] for alias in node.names)
                elif isinstance(node, ast.ImportFrom) and node.module:
                    pending.append(node.module.split('.')[0])
        copy(HERE / 'hyprland.lua', '/project/tests/nested/hyprland.lua')
        for binary in ('python', 'grim'):
            executable(Path('/usr/bin') / binary)
        stdlib = Path(sysconfig.get_path('stdlib'))
        target = stage / str(stdlib).lstrip('/')
        shutil.copytree(stdlib, target, ignore=shutil.ignore_patterns(
            'site-packages', '__pycache__', 'test', 'tests', 'idlelib', 'tkinter', 'turtledemo',
            'ensurepip', 'venv'))
        site = stdlib / 'site-packages'
        for name in ('gi', 'cairo', 'PIL', 'numpy', 'numpy.libs'):
            if (site / name).exists():
                shutil.copytree(site / name, target / 'site-packages' / name,
                                ignore=shutil.ignore_patterns('__pycache__', 'tests', 'test'))
        for library in list(stdlib.joinpath('lib-dynload').glob('*.so')) + [
                p for name in ('gi', 'cairo', 'PIL', 'numpy', 'numpy.libs')
                if (site / name).exists() for p in (site / name).rglob('*.so')]:
            deps = sp.run(['ldd', str(library)], capture_output=True, text=True).stdout
            for path in re.findall(r'(?<!\S)(/[^\s]+)\s+\(0x[0-9a-fA-F]+\)', deps):
                if path.startswith('/usr/lib/') and '/site-packages/' not in path:
                    copy(path)
        for library in ('libgtk-3.so.0', 'libgtk-layer-shell.so.0'):
            executable('/usr/lib/' + library)
        for name in ('Atk-1.0', 'GLib-2.0', 'GLibUnix-2.0', 'GObject-2.0', 'Gio-2.0', 'GioUnix-2.0', 'GModule-2.0',
                     'Gdk-3.0', 'GdkPixbuf-2.0', 'Gtk-3.0', 'GtkLayerShell-0.1',
                     'Pango-1.0', 'PangoCairo-1.0', 'PangoFT2-1.0', 'HarfBuzz-0.0',
                     'cairo-1.0', 'fontconfig-2.0', 'freetype2-2.0', 'xlib-2.0'):
            copy('/usr/lib/girepository-1.0/' + name + '.typelib')
        for path in ('/etc/fonts', '/usr/share/fontconfig', '/usr/share/fonts/cantarell',
                     '/usr/share/glib-2.0/schemas', '/usr/lib/gtk-3.0'):
            shutil.copytree(path, stage / path.lstrip('/'), symlinks=True)
        for library in (stage / 'usr/lib/gtk-3.0').rglob('*.so'):
            original = Path('/') / library.relative_to(stage)
            executable(original)
        if args.workspace_smoke or args.cube_coverage:
            for binary in ('kitty', 'kitten', 'objdump'):
                executable(Path('/usr/bin') / binary)
            kitty = Path('/usr/lib/kitty')
            shutil.copytree(kitty, stage / 'usr/lib/kitty',
                            ignore=shutil.ignore_patterns('__pycache__'))
            for library in kitty.rglob('*.so'):
                executable(library)
            fonts = Path('/usr/share/fonts')
            for font_dir in fonts.iterdir():
                destination = stage / str(font_dir).lstrip('/')
                if font_dir.is_dir() and not destination.exists():
                    shutil.copytree(font_dir, destination, symlinks=True)
        evidence_output = seed_smoke_resume(resume_source, output)
    if guest_evidence:
        guest_script = ('private_vkms_cloth_guest.py' if args.cloth else
                        'private_vkms_retained_close_guest.py' if args.retained_close else
                        'private_vkms_worker_handoff_guest.py' if args.worker_handoff else
                        'private_vkms_smoke_live_guest.py' if args.smoke_live else
                        'private_vkms_lava_guest.py' if args.lava_cutover else
                        'private_vkms_planet_guest.py' if args.planet_live_witness else
                        'private_vkms_rotation_popup_guest.py' if args.rotation_popup else
                        'private_vkms_rotation_guest.py' if args.rotation_pairs else
                        'private_vkms_cube_guest.py' if args.cube_coverage else
                        'private_vkms_liquid_guest.py' if args.liquid_bench else
                        'private_vkms_paper_guest.py' if args.paper else
                        'private_vkms_swarm_acceptance_guest.py' if args.swarm_acceptance else
                        'private_vkms_worker_guest.py' if args.worker_proof else
                        'private_vkms_bubble_stock_guest.py' if args.bubble_stock else
                        'private_vkms_bubble_wake_guest.py' if args.bubble_wake else
                        'private_vkms_bubble_guest.py' if args.bubble else 'private_vkms_smoke_guest.py')
        (stage / 'smoke.sh').write_text(
            smoke_guest_script(guest_script, args.smoke_private_diagnostics))
    else:
        script = ('private_vkms_swarm_guest.sh' if swarm else
                  'private_vkms_cube_pairs.sh' if cube else 'private_vkms_hypr_smoke.sh')
        copy(HERE / script, '/smoke.sh')
    (stage / 'hyprland.lua').write_text('''hl.monitor({output="",mode="preferred",position="auto",scale=1})
    hl.config({debug={disable_logs=false},cursor={invisible=true},general={border_size=0},
      decoration={rounding=0,shadow={enabled=false},blur={enabled=false}},
      animations={enabled=true},misc={disable_hyprland_logo=true,force_default_wallpaper=0}})
    hl.animation({leaf="windowsIn",enabled=true,speed=4.1,bezier="default"})
''')
    run(['gcc', '-static', '-O2', '-Wall', '-Wextra', HERE / 'private_vkms_hypr_guest.c', '-o', init / 'init'],
        env=os.environ | {'TMPDIR': str(output)})
    for name, relative in {
        'netfs': 'kernel/fs/netfs/netfs.ko.zst', '9pnet': 'kernel/net/9p/9pnet.ko.zst',
        '9pnet_virtio': 'kernel/net/9p/9pnet_virtio.ko.zst', '9p': 'kernel/fs/9p/9p.ko.zst',
        'vkms': 'kernel/drivers/gpu/drm/vkms/vkms.ko.zst',
    }.items():
        with (init / (name + '.ko')).open('wb') as target:
            run(['zstd', '-q', '-d', '-c', modules / relative], stdout=target)
    image = output / 'initramfs.cpio'
    with image.open('wb') as target:
        files = run(['find', '.', '-print0'], cwd=init, stdout=sp.PIPE).stdout
        run(['cpio', '--null', '-o', '--format=newc', '--quiet'], cwd=init, input=files, stdout=target)
    command = ['qemu-system-x86_64', '-no-user-config', '-nodefaults', '-machine', 'q35,accel=kvm',
               '-cpu', 'host', '-m', '2048', '-smp', '4', '-nic', 'none', '-display', 'none',
               '-monitor', 'none', '-serial', 'stdio', '-no-reboot',
               '-virtfs', f'local,path={stage},mount_tag=runtime,security_model=none,readonly=on',
               '-kernel', str(kernel), '-initrd', str(image),
               '-append', 'console=ttyS0 rdinit=/init quiet panic=1']
    if guest_evidence or swarm:
        command[command.index('-kernel'):command.index('-kernel')] = [
            '-virtfs', f'local,path={evidence_output},mount_tag=evidence,security_model=none']
        def sha256(path):
            with path.open('rb') as stream:
                return hashlib.file_digest(stream, 'sha256').hexdigest()
        kind = 'planet' if args.planet_live_witness else 'cloth' if args.cloth else 'retained-close' if args.retained_close else 'worker-handoff' if args.worker_handoff else 'rotation' if args.rotation_pairs or args.rotation_popup else 'lava' if args.lava_cutover else 'cube' if args.cube_coverage else 'liquid' if args.liquid_bench else 'paper' if args.paper else 'worker' if args.worker_proof else 'bubble' if args.bubble or args.bubble_wake or args.bubble_stock else 'swarm' if swarm or args.swarm_acceptance else 'smoke'
        guest_name = ('smoke_live' if args.smoke_live else 'bubble_stock' if args.bubble_stock else 'retained_close' if args.retained_close else 'worker_handoff' if args.worker_handoff else 'swarm_acceptance' if args.swarm_acceptance
                      else 'bubble_wake' if args.bubble_wake else 'rotation_popup' if args.rotation_popup else kind)
        sources = [stage / 'artifacts/hyprimate.so', stage / f'private_vkms_{guest_name}_guest.py',
                   stage / 'smoke.sh', *sorted((stage / f'artifacts/{kind}').rglob('*')),
                   *sorted((stage / 'project/tests/nested').glob('*.py'))]
        if args.planet_live_witness:
            sources.extend([stage / 'artifacts/hyprimate-planet-native.so', stage / 'planet-live.json'])
            if args.planet_package_mode == 'automatic':
                sources.extend([stage / 'planet-bundle.json',
                    *sorted((stage / str(PLANET_BUNDLE_ROOT).lstrip('/')).rglob('*'))])
        if args.swarm_acceptance:
            sources.append(stage / 'artifacts/swarm-native-pass-probe.so')
        if args.lava_cutover:
            sources.append(stage / 'artifacts/workspace-swipe-probe.so')
        if args.workspace_smoke:
            sources.extend([stage / 'artifacts/workspace-swipe-probe.so', stage / 'smoke-witnesses'])
            rotation_assets = (stage / 'artifacts/rotation' if args.rotation_bundled_root else
                               stage / 'usr/local/share/hyprimate/shaders/rotation')
            sources.extend(sorted(rotation_assets.rglob('*')))
            if args.rotation_bundled_root:
                sources.append(stage / 'rotation-bundled-root')
        if args.cloth:
            sources.append(stage / 'cloth-mode')
        if args.bubble_stock:
            sources.append(stage / 'bubble-stock-mode')
        if args.liquid_bench:
            sources.append(stage / 'liquid-mode')
        if args.rotation_pairs:
            sources.extend([stage / 'rotation-pairs', stage / 'artifacts/hyprimate-rotation-native.so'])
        if smoke_pairs:
            sources.extend(stage / name for name in ('smoke-pairs', 'smoke-warmup', 'smoke-witnesses'))
        if args.private_capture_timing:
            sources.append(stage / 'private-capture-timing')
        if private_host:
            sources.extend([stage / 'usr/bin/Hyprland', stage / 'usr/bin/hyprctl',
                            *sorted((stage / 'private-lib').rglob('*'))])
        paired_smoke = 'private KVM guest paired Smoke diagnostics; verified DRM device/software GLES 3.0 path, not physical-display or hardware performance evidence'
        provenance = {'scope': (paired_smoke if smoke_pairs else
                                'private KVM guest, Mesa software GLES 3.0 and vkms; not hardware evidence'),
                      'private_capture_timing': args.private_capture_timing,
                      'kernel_sha256': sha256(kernel), 'qemu_argv': command,
                      'staged_sha256': {str(p.relative_to(stage)): sha256(p) for p in sources if p.is_file()}}
        (evidence_output / 'provenance.json').write_text(json.dumps(provenance, indent=2) + '\n')
    if cube:
        def digest_file(path):
            with path.open('rb') as stream:
                return hashlib.file_digest(stream, 'sha256').hexdigest()
        registration = {
            'scope': 'private KVM guest, Mesa llvmpipe and vkms; not physical retirement evidence',
            'attribution': 'output-wide timestamped cadence during style draws, not exact-image commits',
            'plugin_source': str(plugin), 'plugin_sha256': digest_file(stage / 'artifacts/hyprimate.so'),
            'kernel_sha256': digest_file(kernel),
            'fixture_sha256': {p.name: digest_file(p) for p in sorted((stage / 'artifacts/cube').iterdir()) if p.is_file()},
            'guest_script_sha256': digest_file(stage / 'smoke.sh'),
            'guest_config_sha256': digest_file(stage / 'hyprland.lua'),
            'qemu_argv': command,
            'mode': 'preflight' if args.cube_preflight else 'coverage' if args.cube_coverage else 'pairs',
            'variant': args.cube_variant,
            'pairs': 1 if args.cube_preflight else 8, 'warmup_legs': 2, 'measured_legs': 4,
            'schedule': ('one native and one package preflight' if args.cube_preflight else
                         'interleaved control A/B and native/package pairs, reversed each pair'),
            'scene': 'two weston-simple-shm clients, one per workspace; 1024x768 scale 1 fixed vkms 60.004 Hz',
            'workload': (f'Cube {args.cube_variant}, linear 1400ms, tilt -20 degrees; deterministic, no seed'
                         if not args.cube_coverage else
                         'Cube queued-turn, HDR-requested and gesture coverage, both variants'),
            'minimum_samples': 100, 'control_gate': 'CV <= 0.10 and median drift < 0.03',
            'comparison': 'exact paired sign-order >=95% interval; two-sided 3% margin',
            'memory': 'guest compositor smaps_rollup RSS/PSS sampled every 0.5 s; peaks are sampled',
            'interference': 'host scheduler and other jobs are uncontrolled; QEMU software rendering',
        }
        (output / 'preregistration.json').write_text(json.dumps(registration, indent=2) + '\n')
    log = output / 'serial.log'
    try:
        if cube:
            print('Starting private vkms Cube measurements; other host workloads may interfere.', flush=True)
        proc = sp.run(command, stdin=sp.DEVNULL, stdout=sp.PIPE, stderr=sp.STDOUT, timeout=args.timeout)
        text = proc.stdout.decode(errors='replace')
    except sp.TimeoutExpired as error:
        text = (error.stdout or b'').decode(errors='replace')
        log.write_text(text)
        if cube and not args.cube_coverage:
            from private_vkms_cube_report import report
            try:
                report(output, stage, kernel, command, -1, text)
            except RuntimeError:
                pass  # The partial result is deliberately inconclusive on timeout.
        raise RuntimeError(f'guest timed out; serial log: {log}') from error
    log.write_text(text)
    if args.cloth:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_CLOTH_COMPLETE' not in text:
            raise RuntimeError(f'Cloth workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Cloth evidence: {evidence_output}')
        return
    if args.liquid_bench:
        marker = ('HYPR_LIQUID_VISUAL_COMPLETE' if args.liquid_visual_only
                  else 'HYPR_LIQUID_BENCH_COMPLETE')
        result = ('liquid-visual/observations.json' if args.liquid_visual_only
                  else 'liquid-bench/summary.json')
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or marker not in text:
            raise RuntimeError(f'Liquid workload failed; evidence: {evidence_output}; serial log: {log}')
        if not (evidence_output / result).is_file():
            raise RuntimeError(f'Liquid result missing: {evidence_output / result}')
        print(f'Private Liquid evidence: {evidence_output / result}')
        return
    if args.worker_proof:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_WORKER_PROOF_COMPLETE' not in text:
            raise RuntimeError(f'worker proof failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private worker proof receipts: {evidence_output}')
        return
    if args.bubble_stock:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_BUBBLE_STOCK_COMPLETE' not in text:
            raise RuntimeError(f'stock Bubble workload failed (stock host, not patched --bubble-wake); evidence: {evidence_output}; serial log: {log}')
        if not (evidence_output / 'bubble-stock' / 'observations.json').is_file():
            raise RuntimeError(f'stock Bubble result missing: {evidence_output}')
        print(f'Private stock Bubble evidence: {evidence_output / "bubble-stock"}')
        return
    if args.bubble_wake:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPRPRIMATE_WAKE_COMPLETE' not in text:
            raise RuntimeError(f'Bubble wake witness failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Bubble wake receipts: {evidence_output}')
        return
    if args.paper:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_PAPER_COMPLETE' not in text:
            raise RuntimeError(f'Paper workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Paper evidence: {evidence_output}')
        return
    if args.swarm_acceptance:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SWARM_ACCEPTANCE_COMPLETE' not in text:
            raise RuntimeError(f'Swarm acceptance failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Swarm acceptance evidence: {evidence_output / "swarm-acceptance"}')
        return
    if swarm:
        from PIL import Image, ImageDraw
        for folder in sorted(p for p in evidence_output.iterdir() if p.is_dir()):
            images = sorted(folder.glob('*.png'))
            if not images:
                continue
            width, height = 320, 240
            sheet = Image.new('RGB', (width * 3, (height + 24) * ((len(images) + 2) // 3)), 'white')
            draw = ImageDraw.Draw(sheet)
            for index, path in enumerate(images):
                with Image.open(path) as image:
                    image.thumbnail((width, height))
                    x, y = index % 3 * width, index // 3 * (height + 24)
                    sheet.paste(image.convert('RGB'), (x, y))
                draw.text((x + 2, y + height + 2), path.stem, fill='black')
            sheet.save(folder / 'contact-sheet.png')
    if args.planet_live_witness:
        path = evidence_output / 'observations.json'
        if (proc.returncode or 'HYPR_PLANET_LIVE_COMPLETE' not in text or
                'HYPR_GUEST_EXIT 0' not in text or not path.is_file()):
            raise RuntimeError(f'Planet live guest failed; evidence: {evidence_output}; serial log: {log}')
        item = json.loads(path.read_text())
        if (item.get('witness') != 'planet-live-popup-blur' or item.get('layout') != args.planet_layout or
                item.get('window_mode') != args.planet_window_mode or
                item.get('package_mode') != args.planet_package_mode or
                item.get('duration_ms') != args.planet_duration_ms or item.get('attempts_per_route') != 4 or
                item.get('backend') != 'private guest drm-vkms / Mesa llvmpipe GLES 3.0'):
            raise RuntimeError(f'Planet witness identity mismatch: {path}')
        preflight = item.get('preflight') or {}
        if (not str(preflight.get('node', '')).startswith('/dev/dri/card') or
                '/vkms' not in str(preflight.get('sysfs_device', '')) or
                preflight.get('input_event_devices') != [] or preflight.get('nvidia_devices') != []):
            raise RuntimeError(f'Planet guest device isolation incomplete: {path}')
        if (item.get('native_plugin_sha256') != sha256(stage / 'artifacts/hyprimate-planet-native.so') or
                item.get('package_plugin_sha256') != sha256(stage / 'artifacts/hyprimate.so')):
            raise RuntimeError(f'Planet plugin hash mismatch: {path}')
        routes = item.get('routes') or {}
        required = ('native', 'native-no-blur', 'package')
        if set(routes) != set(required):
            raise RuntimeError(f'Planet route set incomplete: {path}')
        for route in required:
            receipt = routes[route]
            expected_style = 'shader' if route == 'package' else 'planet_hop'
            device = receipt.get('device') or {}
            lines = device.get('lines') or []
            samples = receipt.get('samples') or []
            config = receipt.get('effective_config') or {}
            if (receipt.get('route') != route or receipt.get('layout') != args.planet_layout or
                    receipt.get('window_mode') != args.planet_window_mode or
                    receipt.get('evidence_backend') != 'drm-vkms' or device.get('hardware') is not False or
                    not any('Renderer:' in line and 'llvmpipe' in line.lower() for line in lines) or
                    not any('OpenGL ES 3.0' in line for line in lines) or
                    receipt.get('plugin_sha256') != item['package_plugin_sha256' if route == 'package' else 'native_plugin_sha256'] or
                    set(receipt.get('draws') or {}) != {expected_style} or
                    receipt['draws'][expected_style] < 4 or not receipt.get('topology') or not config or
                    len(receipt.get('attempt_draws') or []) != 4 or
                    any(set(draws) != {expected_style} or draws[expected_style] < 4
                        for draws in receipt['attempt_draws']) or
                    (config.get('options:planet_hop:planet_layout') or {}).get('str') != args.planet_layout or
                    (config.get('options:planet_hop:window_mode') or {}).get('str') != args.planet_window_mode or
                    {sample[1] for sample in samples} != {0, 1} or not receipt.get('frame_pts')):
                raise RuntimeError(f'Planet {route} receipt incomplete: {path}')
        validate_planet_package_mode(item, args.planet_package_mode, args.planet_layout,
                                     stage, plugin, args.planet_bundled_root, duration_ms=args.planet_duration_ms)
        compare = item.get('comparison') or {}
        matched = compare.get('matched_frames') or []
        if compare.get('layout') != args.planet_layout or compare.get('window_mode') != args.planet_window_mode:
            raise RuntimeError(f'Planet comparison identity mismatch: {path}')
        validate_planet_matches(evidence_output, routes, matched)
        print(f'Private Planet popup/blur evidence: {path}')
        return
    if args.rotation_popup:
        if proc.returncode or 'HYPR_ROTATION_POPUP_COMPLETE' not in text or 'HYPR_GUEST_EXIT 0' not in text:
            raise RuntimeError(f'Rotation popup workload failed; evidence: {evidence_output}; serial log: {log}')
        print('Private Rotation popup evidence:', evidence_output / 'rotation-popup')
        return
    if args.rotation_pairs:
        if proc.returncode or 'HYPR_ROTATION_COMPLETE' not in text or 'HYPR_GUEST_EXIT 0' not in text:
            raise RuntimeError(f'Rotation guest pairs failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Rotation guest evidence: {evidence_output / "summary.json"}')
        return
    if args.lava_cutover:
        if args.lava_case:
            path = evidence_output / 'observations.json'
            if (proc.returncode or 'HYPR_LAVA_CASE_COMPLETE' not in text or
                    'HYPR_GUEST_EXIT 0' not in text or not path.is_file()):
                raise RuntimeError(f'Lava bounded case failed; evidence: {evidence_output}; serial log: {log}')
            item = json.loads(path.read_text())
            expected = {'case': args.lava_case, 'route': args.lava_route,
                        'mode': args.lava_mode, 'variant': args.lava_variant, 'status': 'verified'}
            if (any(item.get(key) != value for key, value in expected.items()) or
                    not item.get('configuration_before_dispatch')):
                raise RuntimeError(f'Lava bounded case identity/configuration mismatch: {path}')
            case = args.lava_case
            if case in ('retreat', 'cancel', 'reverse'):
                control = item.get('positive_control') or {}
                if (item.get('active_after') != 11 or item.get('endpoint_difference', float('inf')) > 2 or
                        any((control.get(leg) or {}).get('route_frames', 0) <= 0 for leg in ('outward', 'returning')) or
                        (control.get('outward') or {}).get('active_after') != 12 or
                        (control.get('returning') or {}).get('active_after') != 11 or
                        (case == 'cancel' and not any('phase=cancel' in line for line in item.get('probe_diagnostics', [])))):
                    raise RuntimeError(f'Lava gesture lacks positive route/control evidence: {path}')
            elif case == 'queued':
                first = item.get('legs_before_queue') or []
                legs = item.get('legs_after_queue') or []
                if (len(first) != 1 or item.get('landed_before_queue') or
                        item.get('workspace_before_queue') != 12 or item.get('active_after') != 13 or
                        not any(leg[0] == first[0][1] and leg[1] not in first[0] for leg in legs)):
                    raise RuntimeError(f'Lava queued handoff evidence incomplete: {path}')
            elif case == 'privacy':
                if (item.get('no_screen_share') != 'true' or item.get('protected_workspace') != 11 or
                        any((item.get('protected_frames') or {'missing': 1}).values()) or
                        item.get('recovery_workspace') != 11):
                    raise RuntimeError(f'Lava privacy evidence incomplete: {path}')
            elif case == 'reload':
                if (not (item.get('unload_receipt') or {}).get('plugin_unloaded') or
                        (item.get('after_reload') or {}).get('route_frames', 0) <= 0):
                    raise RuntimeError(f'Lava reload evidence incomplete: {path}')
            elif case == 'output-recreate':
                if (not item.get('old_absent') or not item.get('finalized_removal_boundary') or
                        not item.get('finalized_old_presented') or item.get('finalized_old_landed_before_removal') or
                        item.get('finalized_old_late_receipts') or not item.get('finalized_new_presented') or
                        not item.get('blank_baseline_equal') or item.get('old_baseline_clients') or
                        item.get('new_baseline_clients') or (item.get('new_turn') or {}).get('route_frames', 0) <= 0):
                    raise RuntimeError(f'Lava output recreation evidence incomplete: {path}')
            elif case == 'concurrent':
                if len(item.get('presented_to_landed_indices') or {}) != 2:
                    raise RuntimeError(f'Lava concurrency evidence incomplete: {path}')
            elif (item.get('route_frames', 0) <= 0 or
                  (case == 'callbacks' and not item.get('callback_delivery'))):
                raise RuntimeError(f'Lava route draw evidence incomplete: {path}')
            print(f'Private Lava bounded evidence: {path}')
            return
        if (proc.returncode or 'HYPR_LAVA_CUTOVER_COMPLETE' not in text
                or 'HYPR_GUEST_EXIT 0' not in text):
            raise RuntimeError(f'Lava cutover checks failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Lava cutover evidence: {evidence_output / "observations.json"}')
        return
    if args.cube_coverage:
        if proc.returncode or 'HYPR_CUBE_COVERAGE_COMPLETE' not in text or 'HYPR_GUEST_EXIT 0' not in text:
            raise RuntimeError(f'Cube coverage failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Cube coverage evidence: {evidence_output / "summary.json"}')
        return
    if cube:
        from private_vkms_cube_report import report
        report(output, stage, kernel, command, proc.returncode, text)
        return
    if swarm:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SWARM_COMPLETE' not in text:
            raise RuntimeError(f'Swarm workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Swarm captures: {evidence_output}')
        return
    if smoke_guest:
        if args.smoke_live:
            if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SMOKE_LIVE_PHASE_COMPLETE' not in text:
                raise RuntimeError(f'Smoke live workload failed; evidence: {evidence_output}; serial log: {log}')
            if not (evidence_output / 'smoke-live' / 'result.json').is_file():
                raise RuntimeError(f'Smoke live result missing: {evidence_output}')
            print(f'Private Smoke live captures: {evidence_output}')
            return
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SMOKE_EVIDENCE_COMPLETE' not in text:
            raise RuntimeError(f'Smoke workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Smoke captures: {evidence_output}')
        return
    if args.retained_close:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_RETAINED_CLOSE_COMPLETE' not in text:
            raise RuntimeError(f'Retained Close witness failed; evidence: {evidence_output}; serial log: {log}')
        if not all((evidence_output / case / 'observations.json').is_file() for case in ('glsl', 'wasm')):
            raise RuntimeError(f'Retained Close result missing: {evidence_output}')
        print(f'Private retained Close captures: {evidence_output}')
        return
    if args.worker_handoff:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_WORKER_HANDOFF_COMPLETE' not in text:
            raise RuntimeError(f'Worker handoff witness failed; evidence: {evidence_output}; serial log: {log}')
        if not (evidence_output / 'worker-handoff' / 'observations.json').is_file():
            raise RuntimeError(f'Worker handoff result missing: {evidence_output}')
        print(f'Private worker handoff captures: {evidence_output}')
        return
    if args.bubble:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPRPRIMATE_EVIDENCE_COMPLETE' not in text:
            raise RuntimeError(f'Bubble workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Bubble captures: {evidence_output}')
        return
    match = re.search(r'^HYPR_PROFILE (\{[^\r\n]*\})', text, re.MULTILINE)
    if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SMOKE_COMPLETE' not in text or not match:
        raise RuntimeError(f'virtual compositor smoke failed (QEMU status {proc.returncode}); serial log: {log}')
    profile = json.loads(match.group(1))
    (output / 'profile.json').write_text(json.dumps(profile, indent=2) + '\n')
    rows = [row for row in profile.get('styles', []) if row.get('domain') == 'window'
            and row.get('style') == 'shader' and row.get('operation') == 'shared'
            and row.get('drawn_frames', 0) > 0
            and row.get('presentation_events', 0) > row.get('untimestamped_presentation_events', 0)
            and row.get('presentation_intervals', {}).get('samples', 0) > 0
            and row.get('cpu', {}).get('draw', {}).get('thread_cpu', {}).get('samples', 0) > 0]
    if not rows:
        raise RuntimeError(f'no shader engine row with timestamped presentation intervals; serial log: {log}')
    if not re.search(r'Renderer: (?:llvmpipe|softpipe)', text, re.IGNORECASE) or 'DRM driver information: vkms' not in text:
        raise RuntimeError(f'guest vkms and Mesa software renderer were not verified; serial log: {log}')
    def digest(path):
        with path.open('rb') as stream:
            return hashlib.file_digest(stream, 'sha256').hexdigest()

    result = {'scope': 'private VM, Mesa software renderer and guest vkms; not hardware qualification',
              'attribution': 'output-wide presentation cadence while the shader style was drawn, not per-image scanout',
              'plugin_sha256': digest(stage / 'artifacts/hyprimate.so'),
              'kernel_sha256': digest(kernel),
              'fixture_sha256': {p.name: digest(p) for p in sorted((stage / 'artifacts/diffusion').iterdir()) if p.is_file()},
              'profile': profile, 'qualifying_rows': rows, 'qemu_argv': command}
    (output / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'Virtual scripted effect has timestamped presentation intervals: {output / "result.json"}')


if __name__ == '__main__':
    main()
