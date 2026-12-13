import io
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import smoke_gpu_session
from workspace_swipe_evidence import PRESENTED

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/dev'))
try:
    from lib import compositor_bench as bench
finally:
    sys.path.pop(0)


class CompositorBenchTests(unittest.TestCase):
    def test_invalid_explicit_artifacts_never_reach_the_private_factory(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(smoke_gpu_session, 'session_run') as launch:
            root = Path(tmp)
            fake = root / 'not-a-plugin.so'
            fake.write_text('not an ELF object')
            for arm in ('native_plugin', 'candidate_plugin'):
                for path, error in ((root / 'missing.so', FileNotFoundError), (root, ValueError), (fake, ValueError)):
                    with self.subTest(arm=arm, path=path), self.assertRaises(error):
                        bench.run_compositor(None, 4, Mock(), **{arm: path})
            with self.assertRaisesRegex(ValueError, 'mutually exclusive'):
                bench.run_compositor(None, 4, Mock(), native_plugin=fake, candidate_plugin=fake)
            with self.assertRaisesRegex(ValueError, 'benchmark binary is required'):
                bench.run_compositor(None, 4, Mock())
            launch.assert_not_called()

    def events(self, style='shader', source=8, destination=9, monitor=bench.SECONDARY):
        return bench.CompositorBench._workspace_events([
            f'[hyprimate] workspace request monitor={bench.SECONDARY} before=8 after=9 accepted=true presented=false',
            f'[hyprimate] workspace presented monitor={monitor} source={source} destination={destination} style={style}',
            f'[hyprimate] workspace landed monitor={bench.SECONDARY}',
        ], bench.SECONDARY)

    def test_request_and_draw_must_belong_to_the_expected_owner_and_output(self):
        verify = bench.CompositorBench._workspace_identity
        for wanted, wrong in (('shader', 'planet_hop'), ('planet_hop', 'shader')):
            with self.subTest(wanted=wanted):
                self.assertEqual(verify(self.events(style=wanted), bench.SECONDARY, wanted), ('8', '9'))
                with self.assertRaisesRegex(RuntimeError, 'no unambiguous'):
                    verify(self.events(style=wrong), bench.SECONDARY, wanted)
        with self.assertRaisesRegex(RuntimeError, 'no unambiguous'):
            verify(self.events(monitor='smoke-headless'), bench.SECONDARY, 'shader')

    def test_draw_for_a_different_composition_is_rejected(self):
        with self.assertRaisesRegex(RuntimeError, 'wrong composition'):
            bench.CompositorBench._workspace_identity(self.events(destination=10), bench.SECONDARY, 'shader')

    def test_profile_must_not_mix_owners_or_use_disjoint_or_empty_gpu_queries(self):
        row = {'domain': 'workspace', 'operation': 'transition', 'style': 'shader', 'drawn_frames': 4,
               'gpu': {'samples': 3, 'mean_ms': 1.1}}
        profile = {'styles': [row, row | {'style': 'planet_hop'}], 'gpu_status': 'available',
                   'gpu_disjoint_events': 0, 'gpu_dropped_samples': 368}
        with self.assertRaisesRegex(RuntimeError, 'profile owner'):
            bench.CompositorBench._profile_row(profile, 'workspace', 'shader', 'transition')
        self.assertEqual(bench.CompositorBench._profile_row(profile | {'styles': [row]}, 'workspace',
                                                           'shader', 'transition')['style'], 'shader')
        valid = bench.CompositorBench._gpu_mean
        self.assertEqual(valid(profile, row, bench.SECONDARY), 1.1)
        for events, gpu in ((1, row['gpu']), (0, {'samples': 0}),
                            (0, {'samples': 3, 'mean_ms': float('nan')})):
            with self.subTest(events=events, gpu=gpu), self.assertRaisesRegex(RuntimeError, 'GPU observations'):
                valid(profile | {'gpu_disjoint_events': events}, row | {'gpu': gpu}, bench.SECONDARY)
        with self.assertRaisesRegex(RuntimeError, 'status=unsupported'):
            valid(profile | {'gpu_status': 'unsupported'}, row, bench.SECONDARY)

    def test_reference_window_requires_one_actual_event_owner_in_either_vintage(self):
        choose = bench.CompositorBench._profile_row
        for old in ('burn', 'construction'):
            shader = dict(domain='window', operation='close', style='shader', drawn_frames=4)
            native = dict(shader, style=old)
            for row in (shader, native):
                self.assertEqual(choose({'styles': [row]}, 'window', 'shader', 'close',
                                        native_style=old)['style'], row['style'])
            for rows in ([shader, native], [dict(shader, drawn_frames=0)], [dict(native, style='bubble')]):
                with self.subTest(old=old, rows=rows), self.assertRaisesRegex(RuntimeError, 'profile owner'):
                    choose({'styles': rows}, 'window', 'shader', 'close', native_style=old)
            with self.assertRaisesRegex(RuntimeError, 'profile owner'):
                choose({'styles': [native]}, 'window', 'shader', 'close')

    def test_overlap_requires_same_stale_generation_but_permits_live_refresh(self):
        before = {'generation': '10', 'source': '8', 'destination': '9', 'destination_receipt': '15',
                  'destination_previous': '13', 'destination_mix': '.2'}
        after = before | {'destination_mix': '.6', 'destination_receipt': '16'}
        verify = bench.CompositorBench._blended_capture
        self.assertEqual(verify(before, after)['endpoint'], 'destination')
        for change in ({'destination_mix': '1'}, {'destination_mix': '0'}, {'destination_mix': '.1'},
                       {'destination_previous': '0'}, {'destination_previous': '14'}, {'destination_receipt': '14'},
                       {'destination_receipt': '13'},
                       {'destination': '10'}, {'generation': '11'}):
            with self.subTest(change=change):
                self.assertIsNone(verify(before, after | change))

    def test_capture_frame_time_not_log_or_process_return_time_brackets_preview(self):
        before = {'generation': '10', 'source': '8', 'destination': '9', 'destination_receipt': '15',
                  'destination_previous': '13', 'destination_mix': '.2', 'monotonic_ns': '100000000'}
        after = before | {'destination_mix': '.6', 'destination_receipt': '16', 'monotonic_ns': '140000000'}
        stamp = bench.CompositorBench._screencopy_timestamp(
            '[234.125] ext_image_copy_capture_frame_v1#9.presentation_time(0, 0, 120000000)\n'
            '[234.126] ext_image_copy_capture_frame_v1#9.ready()', PRESENTED)
        legacy = bench.CompositorBench._screencopy_timestamp(
            '[234.125] zwlr_screencopy_frame_v1#9.ready(0, 0, 120000000)', PRESENTED)
        self.assertEqual(stamp, legacy)
        self.assertIsNone(bench.CompositorBench._screencopy_timestamp(
            '[234.126] ext_image_copy_capture_frame_v1#9.ready()', PRESENTED))
        capture = dict(frame_ns=stamp, started_ns=110000000, returned_ns=200000000, lit_pixels=1000)
        verify = bench.CompositorBench._preview_overlap
        self.assertEqual(verify([before, after], [capture])['capture']['frame_ns'], 120000000)
        for bad in (dict(frame_ns=None), dict(frame_ns=150000000), dict(started_ns=125000000),
                    dict(lit_pixels=999)):
            with self.subTest(capture=bad):
                self.assertIsNone(verify([before, after], [capture | bad]))
        for bad in (dict(monotonic_ns='190000000'), dict(monotonic_ns=''), dict(destination_mix='1')):
            with self.subTest(frame=bad):
                self.assertIsNone(verify([before, after | bad], [capture]))
        self.assertIsNone(verify([before, before | {'monotonic_ns': '115000000',
                                                  'destination_mix': '1'}, after], [capture]))

    def test_preview_launch_precedes_interior_mix_when_private_capture_is_slow(self):
        origin = 24_957_700_000_000
        duration = 1.2
        calibration = {'started_ns': origin - 230_000_000, 'frame_ns': origin - 115_000_000}
        run = bench.CompositorBench._preview_launch_ns
        first_interior = origin + 952_000_000
        frame = {'monotonic_ns': str(origin + 600_000_000), 'progress': '.5'}
        launch = run(frame, duration, calibration)
        self.assertLess(launch, first_interior)
        self.assertGreater(launch + 115_000_000, first_interior)
        self.assertLess(launch + 115_000_000, first_interior + 50_000_000)
        self.assertIsNone(run(frame | {'monotonic_ns': ''}, duration, calibration))

    def test_follow_keeps_partial_line_and_rejects_replayed_display(self):
        monitor = bench.SECONDARY
        prefix = f'[hyprimate] workspace scene_stack presented monitor={monitor} monotonic_ns='
        stream = io.BytesIO((prefix + '9\n' + prefix + '12').encode())
        read = bench.CompositorBench._read_follow_events
        self.assertEqual(read(stream, monitor, 10), [])
        pending = stream.tell()
        stream.seek(0, 2)
        stream.write((f'\n[hyprimate] workspace landed monitor={monitor}\n').encode())
        stream.seek(pending)
        rows = read(stream, monitor, 10)
        self.assertEqual([(kind, row.get('monotonic_ns')) for kind, row in rows],
                         [('scene_stack', '12'), ('landed', None)])
        self.assertEqual(read(stream, monitor, 10), [])

    def test_secondary_geometry_cannot_be_substituted_by_inherited_wayland(self):
        instance = object.__new__(bench.CompositorBench)
        instance.primary = {'name': 'smoke-headless'}
        primary = dict(name='smoke-headless', x=0, y=0, width=1280, height=960, scale=1)
        secondary = dict(primary, name=bench.SECONDARY, x=1280, height=720)
        self.assertTrue(instance._two_output_topology([primary, secondary]))
        for change in ({'name': 'WAYLAND-2'}, {'x': 0}, {'scale': 2}):
            self.assertFalse(instance._two_output_topology([primary, secondary | change]))

    def test_burn_ground_requires_a_commit_from_the_painted_continuation(self):
        paint = 'hyprimate continuation candidate painted output=2 incarnation=1 submission=5 generation=8 declaration=1'
        unrelated = 'hyprimate continuation committed output=2 incarnation=2 submission=5 generation=8 declaration=1'
        with self.assertRaisesRegex(RuntimeError, 'no committed package ground'):
            bench.CompositorBench._burn_ground_receipt([paint, unrelated])
        actual = unrelated.replace('incarnation=2', 'incarnation=1')
        with self.assertRaisesRegex(RuntimeError, 'no committed package ground'):
            bench.CompositorBench._burn_ground_receipt([paint, actual.replace('submission=5', 'submission=6')])
        self.assertEqual(bench.CompositorBench._burn_ground_receipt([paint, actual])['committed']['submission'], '5')
        denied = '[hyprimate] stock continuation denied: previous frame unresolved'
        self.assertEqual(bench.CompositorBench._burn_ground_receipt([denied, denied]),
                         {'stock_fail_closed': ['previous frame unresolved'], 'denials': 2})
        with self.assertRaisesRegex(RuntimeError, 'no committed package ground'):
            bench.CompositorBench._burn_ground_receipt([paint, denied])


class GpuFixtureIdentityTests(unittest.TestCase):
    def test_lookup_accepts_the_private_gtk_descendant_not_unrelated_or_recycled_pid(self):
        with tempfile.TemporaryDirectory() as tmp:
            session = object.__new__(smoke_gpu_session.GpuHeadlessSession)
            session.out = Path(tmp)
            session.scene = SimpleNamespace(pid=100, poll=lambda: None)
            (session.out / 'namespace-client-paper_scene.json').write_text(json.dumps({'pid': 102, 'pid_start_ticks': 8}))
            client = dict(title='PaperEvidence-a', mapped=True, pid=102)
            wrong = dict(client, pid=105)
            session.hc = Mock(return_value=json.dumps([wrong, client]))
            proc = {102: (101, 8), 101: (100, 7), 100: (1, 6), 105: (1, 8)}
            with patch.object(smoke_gpu_session, 'process_identity', side_effect=proc.__getitem__):
                self.assertEqual(session.lookup('a'), client)
                proc[102] = (101, 10)
                self.assertIsNone(session.lookup('a'))
                proc[102] = (105, 8)
                proc[1] = (0, 1)
                self.assertIsNone(session.lookup('a'))


if __name__ == '__main__':
    unittest.main()
