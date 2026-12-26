#!/usr/bin/env python3
"""CPU-only regressions for private Planet receipt validation."""
import copy
import hashlib
import json
import shutil
import subprocess
import struct
import sys
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import numpy as np
from PIL import Image, ImageDraw
from smoke_live_phase_compare import marker
import private_vkms_hypr_evidence as runner
import private_vkms_planet_guest as guest
import planet_memory_diagnostic as memory


def tagged_frame(phase, hud):
    image = Image.new('RGB', (640, 480), (60, 60, 60))
    draw = ImageDraw.Draw(image)
    word = struct.unpack('<I', struct.pack('<f', phase))[0]
    for y in range(12):
        for x in range(12):
            if x in (0, 11) or y in (0, 11):
                white = (x + y) % 2 == 0
            else:
                bit = (y - 1) * 10 + x - 1
                value = word if bit < 64 else 0xd39a65c7
                white = bool((value >> (bit % 32)) & 1)
                if 32 <= bit < 64:
                    white = not white
            color = 'white' if white else 'black'
            draw.rectangle((8 + x * 4, 8 + y * 4, 11 + x * 4, 11 + y * 4), fill=color)
    image.putpixel((367, 307), (255, 0, 0) if hud == 0 else (0, 0, 255))
    return image


class PlanetMatchesTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.routes = {name: {'samples': [], 'frame_pts': {}, 'width': 640, 'height': 480, 'scale_factor': 1.0}
                       for name in ('native', 'package', 'native-no-blur')}
        self.rows = []
        for i, (phase, hud) in enumerate(((.125, 0), (.375, 0), (.75, 1), (.875, 1))):
            row = {'native_phase': phase, 'package_phase': phase, 'no_blur_phase': phase,
                   'hud_frame': hud, 'native_popup': [1, 2, 3, 4], 'package_popup': [1, 2, 3, 4],
                   'blur_control_top_mad': 5.0, 'blur_control_outside_mad': 1.0,
                   'planet_mask_overlap': .9, 'native_control_overlap': .9,
                   'native_package_control_recording_pts_seconds': [float(i)] * 3}
            for route, prefix in (('native', 'native'), ('package', 'package'), ('native-no-blur', 'no_blur')):
                rel = Path(route) / f'{i}.png'
                (self.root / route).mkdir(exist_ok=True)
                image = tagged_frame(phase, hud)
                image.save(self.root / rel)
                tagged = marker(np.asarray(image), (0, 0, 70, 70))
                self.assertIsNotNone(tagged)
                self.assertEqual(tagged[0], phase)
                box = list(tagged[1])
                path = '/evidence/' + str(rel)
                row[prefix + '_image'] = path
                row[prefix + '_marker'] = box
                self.routes[route]['samples'].append([phase, hud, path, box])
                self.routes[route]['frame_pts'][path] = float(i)
            self.rows.append(row)

    def validate(self, routes=None, rows=None):
        runner.validate_planet_matches(self.root, routes or self.routes, rows if rows is not None else self.rows)

    def test_independent_route_frames_pass(self):
        self.validate()

    def test_unrelated_route_samples_fail(self):
        routes = copy.deepcopy(self.routes)
        routes['native']['samples'] = [[99, 0, 'unrelated', [1, 2, 3, 4]]]
        with self.assertRaises(RuntimeError):
            self.validate(routes=routes)

    def test_same_arbitrary_file_for_all_roles_fails(self):
        bogus = self.root / 'not-a-png.txt'
        bogus.write_text('not a PNG')
        rows = copy.deepcopy(self.rows)
        for field in ('native_image', 'package_image', 'no_blur_image'):
            rows[0][field] = '/evidence/not-a-png.txt'
        with self.assertRaises(RuntimeError):
            self.validate(rows=rows)

    def test_route_directory_symlink_outside_evidence_fails(self):
        outside = self.root.parent / (self.root.name + '-outside')
        self.addCleanup(lambda: outside.rename(self.root / 'package') if outside.exists() else None)
        (self.root / 'package').rename(outside)
        (self.root / 'package').symlink_to(outside, target_is_directory=True)
        self.addCleanup((self.root / 'package').unlink)
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_decodable_black_package_png_cannot_forge_phase_and_hud(self):
        Image.new('RGB', (640, 480), 'black').save(self.root / 'package/0.png')
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_hud_pixel_flip_cannot_forge_hud_identity(self):
        path = self.root / 'package/0.png'
        with Image.open(path) as original:
            image = original.convert('RGB')
        image.putpixel((367, 307), (0, 0, 255))
        image.save(path)
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_different_decoded_phase_cannot_forge_receipt(self):
        tagged_frame(.25, 0).save(self.root / 'package/0.png')
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_non_png_bytes_at_png_path_fail(self):
        (self.root / 'native/0.png').write_text('not a PNG')
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_string_and_wrong_pts_fail(self):
        for pts in (['x', 'x', 'x'], [0.0, 2.0, 0.0]):
            rows = copy.deepcopy(self.rows)
            rows[0]['native_package_control_recording_pts_seconds'] = pts
            with self.assertRaises(RuntimeError):
                self.validate(rows=rows)

    def test_duplicate_frame_cannot_create_hud_or_phase_coverage(self):
        rows = copy.deepcopy(self.rows[:3])
        rows.append(copy.deepcopy(rows[2]))
        with self.assertRaises(RuntimeError):
            self.validate(rows=rows)

    def test_wrong_control_marker_fails(self):
        rows = copy.deepcopy(self.rows)
        rows[0]['no_blur_marker'] = [9, 9, 9, 9]
        with self.assertRaises(RuntimeError):
            self.validate(rows=rows)


class PlanetAutomaticModeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.source = root / 'normal'
        self.source.mkdir()
        shutil.copytree(runner.ROOT / 'effects/planet-hop', self.source / 'planet_hop',
                        ignore=shutil.ignore_patterns('README.md', 'generate-indices.py'))
        (self.source / 'other').mkdir()
        (self.source / 'other/effect.json').write_text('{}')
        self.plugin = root / 'candidate.so'
        self.plugin.write_bytes(b'fixture' + str(runner.PLANET_BUNDLE_ROOT).encode() + b'\0')
        self.stage = root / 'stage'
        self.stage.mkdir()
        self.bundle = self.stage / str(runner.PLANET_BUNDLE_ROOT).lstrip('/')
        self.metadata = runner.prepare_planet_auto_bundle(self.source, self.bundle, 'monitor', self.plugin)
        (self.stage / 'planet-bundle.json').write_text(json.dumps(self.metadata))
        manifest = str(runner.PLANET_BUNDLE_ROOT / self.metadata['manifest_relative'])
        present = str(runner.PLANET_BUNDLE_ROOT / 'planet_hop/present.frag')
        receipt = {'bundle_root': str(runner.PLANET_BUNDLE_ROOT),
                   'expected_selector': self.metadata['expected_selector'],
                   'manifest_path': manifest, 'manifest_sha256': self.metadata['manifest_sha256'],
                   'present_path': present, 'present_sha256': self.metadata['marked_present_sha256']}
        common = {'enabled': {'bool': True}, 'options:planet_hop:curve': {'str': 'linear'},
                  'options:planet_hop:duration': {'float': 8000},
                  'options:planet_hop:overlay_mode': {'str': 'hud'},
                  'options:planet_hop:planet_layout': {'str': 'monitor'}}
        native = {'package_mode': 'automatic', 'effective_config': {**common, 'effect': {'str': ''}}, 'bundle_receipt': None}
        package = {'package_mode': 'automatic', 'effective_config': {**common, 'effect': {'str': ''},
                   'effect_parameters': {'str': '{}'}, 'effect_duration': {'float': 600}},
                   'bundle_receipt': receipt}
        self.item = {'package_mode': 'automatic', 'bundle_provenance': copy.deepcopy(self.metadata),
                     'marked_manifest_sha256': self.metadata['manifest_sha256'],
                     'marked_present_sha256': self.metadata['marked_present_sha256'],
                     'routes': {'native': copy.deepcopy(native), 'native-no-blur': copy.deepcopy(native),
                                'package': package}}

    def validate(self, item=None, mode='automatic', duration_ms=8000):
        runner.validate_planet_package_mode(item or self.item, mode, 'monitor', self.stage,
                                            self.plugin, self.source, duration_ms=duration_ms)

    def test_frozen_complete_automatic_bundle_passes(self):
        self.validate()

    def test_focused_frozen_hud_manifest_passes(self):
        focused = self.stage / 'focused'
        metadata = runner.prepare_planet_auto_bundle(self.source, focused, 'focused', self.plugin)
        runner.validate_planet_auto_bundle(focused, metadata, 'focused', self.plugin)
        self.assertEqual(metadata['expected_selector'], 'bundled:planet-hop/effect-live-layers')

    def test_blank_effect_without_automatic_provenance_fails(self):
        item = copy.deepcopy(self.item)
        item['bundle_provenance'] = None
        with self.assertRaises(RuntimeError):
            self.validate(item)

    def test_custom_effect_parameters_or_duration_fail(self):
        for key, value in (('effect', {'str': '/tmp/custom.json'}),
                           ('effect_parameters', {'str': '{"stars_enabled":false}'}),
                           ('effect_duration', {'float': 8000})):
            item = copy.deepcopy(self.item)
            item['routes']['package']['effective_config'][key] = value
            with self.assertRaises(RuntimeError):
                self.validate(item)

    def test_sixteen_second_matched_arms_preserve_automatic_defaults(self):
        item = copy.deepcopy(self.item)
        for route in item['routes'].values():
            route['effective_config']['options:planet_hop:duration'] = {'float': 16000}
        self.validate(item, duration_ms=16000)
        self.assertEqual(item['routes']['package']['effective_config']['effect_duration']['float'], 600)

    def test_sixteen_second_mismatched_arm_and_wrong_custom_duration_fail(self):
        item = copy.deepcopy(self.item)
        for route in item['routes'].values():
            route['effective_config']['options:planet_hop:duration'] = {'float': 16000}
        item['routes']['native-no-blur']['effective_config']['options:planet_hop:duration'] = {'float': 8000}
        with self.assertRaises(RuntimeError):
            self.validate(item, duration_ms=16000)
        item['routes']['native-no-blur']['effective_config']['options:planet_hop:duration'] = {'float': 16000}
        item['routes']['package']['effective_config']['effect_duration'] = {'float': 16000}
        with self.assertRaises(RuntimeError):
            self.validate(item, duration_ms=16000)

    def test_invalid_or_boolean_expected_duration_fails(self):
        for duration in (0, 12000, 60001, True):
            with self.assertRaises(RuntimeError):
                self.validate(duration_ms=duration)

    def test_each_route_requires_requested_duration_curve_and_hud(self):
        for route, key, value in (('native', 'options:planet_hop:duration', {'float': 4000}),
                                  ('native-no-blur', 'options:planet_hop:curve', {'str': 'default'}),
                                  ('package', 'options:planet_hop:overlay_mode', {'str': 'world'}),
                                  ('package', 'enabled', {'bool': False})):
            item = copy.deepcopy(self.item)
            item['routes'][route]['effective_config'][key] = value
            with self.assertRaises(RuntimeError):
                self.validate(item)

    def test_wrong_selector_or_mode_fails(self):
        for change in ('selector', 'mode', 'native-receipt'):
            item = copy.deepcopy(self.item)
            if change == 'selector':
                item['routes']['package']['bundle_receipt']['expected_selector'] = 'bundled:planet-hop/effect-live-layers'
            elif change == 'mode':
                item['routes']['package']['package_mode'] = 'explicit'
            else:
                item['routes']['native']['bundle_receipt'] = item['routes']['package']['bundle_receipt']
            with self.assertRaises(RuntimeError):
                self.validate(item)

    def test_manifest_or_other_bundle_tampering_fails(self):
        (self.bundle / self.metadata['manifest_relative']).write_text('{}')
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_rewritten_marker_and_metadata_cannot_forge_instrumentation(self):
        path = self.bundle / 'planet_hop/present.frag'
        path.write_text('not the expected marker')
        fake = hashlib.sha256(path.read_bytes()).hexdigest()
        metadata = copy.deepcopy(self.metadata)
        metadata['staged_files']['planet_hop/present.frag'] = fake
        metadata['marked_present_sha256'] = fake
        (self.stage / 'planet-bundle.json').write_text(json.dumps(metadata))
        item = copy.deepcopy(self.item)
        item['bundle_provenance'] = metadata
        item['marked_present_sha256'] = fake
        item['routes']['package']['bundle_receipt']['present_sha256'] = fake
        with self.assertRaises(RuntimeError):
            self.validate(item)

    def test_wrong_hud_manifest_rejected_before_staging(self):
        path = self.source / 'planet_hop/effect-wide-live-layers.json'
        manifest = json.loads(path.read_text())
        manifest['workspace_capture']['scene'] = 'rotation'
        manifest['workspace_capture']['live_layers'] = False
        path.write_text(json.dumps(manifest))
        with self.assertRaises(RuntimeError):
            runner.prepare_planet_auto_bundle(self.source, self.stage / 'bad-manifest', 'monitor', self.plugin)

    def test_missing_referenced_depth_rejected_before_staging(self):
        (self.source / 'planet_hop/depth.png').unlink()
        with self.assertRaises(RuntimeError):
            runner.prepare_planet_auto_bundle(self.source, self.stage / 'missing-depth', 'monitor', self.plugin)

    def test_normal_source_change_after_staging_fails(self):
        (self.source / 'other/effect.json').write_text('{"changed":true}')
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_guest_accepts_the_staged_installed_bundle(self):
        metadata_path = self.stage / 'guest-bundle.json'
        metadata_path.write_text(json.dumps({**self.metadata, 'compiled_bundle_root': str(self.bundle)}))
        with mock.patch.object(guest, 'BUNDLE_ROOT', self.bundle), \
                mock.patch.object(guest, 'BUNDLE_METADATA', metadata_path), \
                mock.patch.object(guest, 'PACKAGE_PLUGIN', self.plugin):
            manifest, receipt = guest.automatic_bundle('monitor')
        self.assertEqual(manifest, self.bundle / 'planet_hop/effect-wide-live-layers.json')
        self.assertEqual(receipt['expected_selector'], 'bundled:planet-hop/effect-wide-live-layers')

    def test_guest_automatic_tampered_provenance_stops_before_device_discovery(self):
        options = self.stage / 'options.json'
        options.write_text(json.dumps({'layout': 'monitor', 'window_mode': 'floating',
                                       'package_mode': 'automatic'}))
        bad = copy.deepcopy(self.metadata)
        bad['compiled_bundle_root'] = str(self.bundle)
        bad['expected_selector'] = 'bundled:planet-hop/effect-live-layers'
        metadata = self.stage / 'guest-bundle.json'
        metadata.write_text(json.dumps(bad))
        with mock.patch.object(guest, 'OPTIONS', options), mock.patch.object(guest, 'BUNDLE_ROOT', self.bundle), \
                mock.patch.object(guest, 'BUNDLE_METADATA', metadata), mock.patch.object(guest, 'PACKAGE_PLUGIN', self.plugin), \
                mock.patch.object(guest, 'NATIVE_PLUGIN', self.plugin), mock.patch.object(
                    guest, 'guest_preflight', side_effect=AssertionError('device discovery reached')):
            with self.assertRaisesRegex(RuntimeError, 'automatic bundle metadata mismatch'):
                guest.main()

    def test_explicit_historical_mode_remains_valid(self):
        item = copy.deepcopy(self.item)
        item['package_mode'] = 'explicit'
        item['bundle_provenance'] = None
        for route in item['routes'].values():
            route['package_mode'] = 'explicit'
            route['bundle_receipt'] = None
        item['routes']['package']['effective_config']['effect'] = {'str': '/evidence/marked-package/effect-wide-live-layers.json'}
        item['routes']['package']['effective_config']['effect_duration'] = {'float': 8000}
        self.validate(item, mode='explicit')


class PlanetAutomaticCliTests(unittest.TestCase):
    def command(self, package, native, *options):
        return subprocess.run([sys.executable, str(Path(runner.__file__)), '--plugin', str(package),
                               '--planet-live-witness', '--planet-native-plugin', str(native),
                               '--planet-layout', 'monitor', '--planet-window-mode', 'floating', *options],
                              capture_output=True, text=True, timeout=10)

    def test_invalid_duration_is_rejected_before_vm(self):
        with tempfile.TemporaryDirectory() as tmp:
            native = Path(tmp) / 'native.so'
            native.write_bytes(b'fixture')
            result = self.command(native, native, '--planet-duration-ms', '12000')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('invalid choice', result.stderr)
            self.assertNotIn('Private evidence directory:', result.stdout)

    def test_automatic_without_bundle_is_rejected_before_vm(self):
        with tempfile.TemporaryDirectory() as tmp:
            native = Path(tmp) / 'native.so'
            native.write_bytes(b'fixture')
            result = self.command(native, native, '--planet-package-mode', 'automatic')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('automatic Planet requires --planet-bundled-root', result.stderr)
            self.assertNotIn('Private evidence directory:', result.stdout)

    def test_explicit_bundle_is_rejected_before_vm(self):
        with tempfile.TemporaryDirectory() as tmp:
            native = Path(tmp) / 'native.so'
            native.write_bytes(b'fixture')
            result = self.command(native, native, '--planet-bundled-root', tmp)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('--planet-bundled-root requires automatic Planet mode', result.stderr)
            self.assertNotIn('Private evidence directory:', result.stdout)

    def test_automatic_bundle_root_symlink_outside_var_tmp_is_rejected(self):
        with tempfile.TemporaryDirectory(dir='/var/tmp') as tmp:
            native = Path(tmp) / 'native.so'
            native.write_bytes(b'fixture')
            link = Path(tmp) / 'bundle'
            link.symlink_to('/usr', target_is_directory=True)
            result = self.command(native, native, '--planet-package-mode', 'automatic', '--planet-bundled-root', str(link))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('automatic Planet requires --planet-bundled-root', result.stderr)
            self.assertNotIn('Private evidence directory:', result.stdout)


class PlanetGuestPreflightTests(unittest.TestCase):
    def test_invalid_layout_stops_before_device_discovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            options = Path(tmp) / 'options.json'
            options.write_text(json.dumps({'layout': 'focused', 'window_mode': 'floating'}))
            with mock.patch.object(guest, 'OPTIONS', options), mock.patch.object(
                    guest, 'guest_preflight', side_effect=AssertionError('device discovery reached')):
                with self.assertRaisesRegex(RuntimeError, 'invalid Planet'):
                    guest.main()

    def test_invalid_duration_stops_before_device_discovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            options = root / 'options.json'
            options.write_text(json.dumps({'layout': 'monitor', 'window_mode': 'floating', 'duration_ms': 12000}))
            plugin = root / 'plugin.so'
            plugin.write_bytes(b'fixture')
            with mock.patch.object(guest, 'OPTIONS', options), mock.patch.object(guest, 'PACKAGE_PLUGIN', plugin), \
                    mock.patch.object(guest, 'NATIVE_PLUGIN', plugin), mock.patch.object(
                        guest, 'guest_preflight', side_effect=AssertionError('device discovery reached')):
                with self.assertRaisesRegex(RuntimeError, 'invalid Planet duration'):
                    guest.main()

    def test_missing_native_plugin_stops_before_device_discovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            options = root / 'options.json'
            options.write_text(json.dumps({'layout': 'focused', 'window_mode': 'surface'}))
            package = root / 'package.so'
            package.write_bytes(b'fixture')
            with mock.patch.object(guest, 'OPTIONS', options), mock.patch.object(guest, 'PACKAGE_PLUGIN', package), \
                    mock.patch.object(guest, 'NATIVE_PLUGIN', root / 'missing.so'), mock.patch.object(
                        guest, 'guest_preflight', side_effect=AssertionError('device discovery reached')):
                with self.assertRaisesRegex(RuntimeError, 'both staged Planet plugins'):
                    guest.main()


class PlanetInstalledLayoutTests(unittest.TestCase):
    """Installed Planet bundles live under shaders/planet_hop; the selector alias stays bundled:planet-hop/."""
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.bundle = Path(temp.name) / 'shaders'
        (self.bundle / 'planet_hop').mkdir(parents=True)
        (self.bundle / 'planet_hop/present.frag').write_text('void main() {}\n')
        (self.bundle / 'planet_hop/effect-wide-live-layers.json').write_text(json.dumps(
            {'workspace_capture': {'profile': 'scene_stack', 'scene': 'planet_hop', 'live_layers': True},
             'passes': [{'name': 'present', 'phase': 'render', 'fragment': 'present.frag'}], 'helpers': []}))

    def test_installed_planet_hop_bundle_validates(self):
        self.assertEqual(memory.validate_bundle(self.bundle),
                         (self.bundle / 'planet_hop/effect-wide-live-layers.json').resolve())

    def test_legacy_planet_hop_directory_is_not_the_installed_bundle(self):
        (self.bundle / 'planet_hop').rename(self.bundle / 'planet-hop')
        with self.assertRaises(OSError):
            memory.validate_bundle(self.bundle)


if __name__ == '__main__':
    unittest.main()
