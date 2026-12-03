import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import MagicMock, Mock, patch

import compute_evidence as evidence


class GpuRoutingTests(unittest.TestCase):
    def test_node_guard_runs_before_launch(self):
        for pci, allowed in [('0000:0b:00.0', False), (evidence.ALLOWED_PCI, True), (None, False)]:
            with self.subTest(pci=pci), tempfile.TemporaryDirectory() as tmp:
                node_name = 'renderD128' if pci == '0000:0b:00.0' else 'renderD129'
                requested = '/dev/dri/' + node_name
                node = Mock()
                node.name = node_name
                node.is_char_device.return_value = True
                sys_device = Mock()
                sys_device.name = pci
                sys_root = MagicMock()
                sys_root.__truediv__ = Mock(return_value=sys_root)
                sys_root.resolve.side_effect = FileNotFoundError() if pci is None else None
                if pci is not None:
                    sys_root.resolve.return_value = sys_device
                def path(value):
                    result = Mock()
                    result.resolve.return_value = node
                    return sys_root if str(value) == '/sys/class/drm' else result
                session = Mock()
                session.verify_device.return_value = {}
                with patch.object(evidence, 'Path', side_effect=path), \
                     patch.object(evidence, 'Session', return_value=session), \
                     patch.object(evidence, 'check_no_compute_receipts'), \
                     patch.dict(evidence.os.environ, {'HYPRIMATE_EVIDENCE_BACKEND': 'nested-wayland'}):
                    def routed_path(value):
                        if str(value) == '/sys/class/drm':
                            return sys_root
                        if str(value) == requested:
                            return path(value)
                        return Path(value)
                    evidence.Path.side_effect = routed_path
                    if allowed:
                        evidence.session_run(Path(tmp) / 'out', None, requested, 'auto', lambda _: {})
                        session.boot.assert_called_once()
                    else:
                        with self.assertRaises(RuntimeError):
                            evidence.session_run(Path(tmp) / 'out', None, requested, 'auto', lambda _: {})
                        session.boot.assert_not_called()

    def test_bad_renderer_blocks_session_callback(self):
        with tempfile.TemporaryDirectory() as tmp:
            session = self.make_session(tmp, 'NVIDIA GeForce RTX 5070 Ti')
            session.boot = Mock()
            session.cleanup = Mock()
            callback = Mock()
            with patch.object(evidence, 'Session', return_value=session), \
                 patch.object(evidence, 'validate_render_node'), \
                 patch.object(evidence.sp, 'run') as run, \
                 patch.dict(evidence.os.environ, {'HYPRIMATE_EVIDENCE_BACKEND': 'nested-wayland'}):
                with self.assertRaisesRegex(RuntimeError, 'renderer not verified'):
                    evidence.session_run(Path(tmp) / 'out', None, session.node, 'auto', callback)
                callback.assert_not_called()
                run.assert_not_called()

    def test_software_sessions_skip_node_guard(self):
        for backend, es30 in [('nested-wayland', True), ('drm-vkms', False)]:
            with self.subTest(backend=backend), tempfile.TemporaryDirectory() as tmp:
                session = Mock()
                session.verify_device.return_value = {}
                with patch.object(evidence, 'Session', return_value=session), \
                     patch.object(evidence, 'DrmSession', return_value=session), \
                     patch.object(evidence, 'validate_render_node') as guard, \
                     patch.object(evidence, 'check_no_compute_receipts'), \
                     patch.dict(evidence.os.environ, {'HYPRIMATE_EVIDENCE_BACKEND': backend}):
                    evidence.session_run(Path(tmp) / 'out', None, '/missing', 'auto',
                                         lambda _: {}, es30=es30)
                    guard.assert_not_called()
                    session.verify_device.assert_called_once_with(hardware=False)

    def make_session(self, folder, renderer):
        session = object.__new__(evidence.Session)
        session.node = '/dev/dri/renderD129'
        session.hypr_pid = 1234
        session.out = Path(folder)
        session.instance_log = session.out / 'hypr.log'
        session.instance_log.write_text(f'Got node {session.node}\nRenderer: {renderer}\n')
        return session

    def test_renderer_checked_before_attribution_and_callback(self):
        with tempfile.TemporaryDirectory() as tmp:
            session = self.make_session(tmp, 'NVIDIA GeForce RTX 5070 Ti')
            with patch.object(evidence, 'Path') as path, patch.object(evidence.sp, 'run') as run:
                with self.assertRaisesRegex(RuntimeError, 'renderer not verified'):
                    session.verify_device()
                path.assert_not_called()
                run.assert_not_called()

    def test_owned_fd_attribution(self):
        cases = [
            ('allowed', evidence.ALLOWED_PCI, 'drm-driver:\tnvidia\n', True),
            ('matching metadata', evidence.ALLOWED_PCI,
             f'drm-pdev:\t{evidence.ALLOWED_PCI}\n', True),
            ('wrong PCI', '0000:0b:00.0', '', False),
            ('missing PCI', None, '', False),
            ('mismatched metadata', evidence.ALLOWED_PCI, 'drm-pdev:\t0000:0b:00.0\n', False),
        ]
        for label, pci, info, allowed in cases:
            with self.subTest(label=label), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                session = self.make_session(tmp, evidence.RENDERER)
                proc = root / 'proc' / '1234'
                (proc / 'fd').mkdir(parents=True)
                (proc / 'fdinfo').mkdir()
                (proc / 'fd' / '7').symlink_to('/dev/dri/renderD129')
                (proc / 'fdinfo' / '7').write_text(info)
                sys_root = root / 'sys'
                (sys_root / 'renderD129').mkdir(parents=True)
                if pci:
                    (root / pci).mkdir()
                    (sys_root / 'renderD129' / 'device').symlink_to(root / pci)
                def routed_path(value):
                    if str(value) == '/proc/1234':
                        return proc
                    if str(value) == '/sys/class/drm':
                        return sys_root
                    return Path(value)
                with patch.object(evidence, 'Path', side_effect=routed_path) as path, \
                     patch.object(Path, 'is_char_device', return_value=True), \
                     patch.object(evidence.sp, 'run') as run:
                    if allowed:
                        result = session.verify_device()
                        self.assertEqual(result['owned_drm_fds'][0]['fd'], '7')
                        self.assertEqual(result['owned_drm_fds'][0]['device'], '/dev/dri/renderD129')
                    else:
                        with self.assertRaises(RuntimeError):
                            session.verify_device()
                    run.assert_not_called()
                    proc_paths = [str(call.args[0]) for call in path.call_args_list
                                  if str(call.args[0]).startswith('/proc/')]
                    self.assertEqual(proc_paths, ['/proc/1234'])

    def test_software_does_not_query_nvidia(self):
        with tempfile.TemporaryDirectory() as tmp:
            session = self.make_session(tmp, 'llvmpipe')
            with session.instance_log.open('a') as log:
                log.write('Using: OpenGL ES 3.0\n')
            with patch.object(evidence, 'Path') as path, patch.object(evidence.sp, 'run') as run:
                session.verify_device(hardware=False)
                path.assert_not_called()
                run.assert_not_called()
            with patch.object(evidence.sp, 'run', return_value=SimpleNamespace(stdout='', stderr='', returncode=0)) as run:
                evidence.quiet_environment(Path(tmp), hardware=False)
                self.assertEqual([call.args[0][0] for call in run.call_args_list], ['ps'])

    def test_quiet_queries_are_scoped(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(
                evidence.sp, 'run', return_value=SimpleNamespace(stdout='', stderr='', returncode=0)) as run:
            evidence.quiet_environment(Path(tmp))
            commands = [call.args[0] for call in run.call_args_list]
            self.assertEqual(commands[0], ['ps', '-C',
                'cc1plus,ninja,clang++,compute-bench,glmark2,gpu-burn',
                '-o', 'pid=,ppid=,comm='])
            self.assertEqual(len(commands), 2)
            command = commands[1]
            self.assertEqual(command[0], 'nvidia-smi')
            self.assertEqual(command[command.index('-i') + 1], evidence.ALLOWED_PCI)
            self.assertFalse(any('index' in arg for arg in command))

    def test_quiet_rejects_named_compilers_and_benchmarks(self):
        for name, message in [('cc1plus', 'compiler'), ('gpu-burn', 'GPU benchmark')]:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as tmp, \
                 patch.object(evidence.sp, 'run', return_value=SimpleNamespace(
                     stdout=f' 42 1 {name}\n', stderr='', returncode=0)):
                with self.assertRaisesRegex(RuntimeError, message):
                    evidence.quiet_environment(Path(tmp), hardware=False)

    def test_sampler_is_scoped(self):
        with tempfile.TemporaryDirectory() as tmp:
            session = Mock(es30=False, out=Path(tmp), hypr_pid=1234)
            session.hc.return_value = '{"int": 0}'
            sampler = Mock()
            sampler.poll.return_value = 0
            snapshot = {'monotonic_ns': 1, 'cpu_time_ns': 1, 'rss_bytes': 1, 'pss_bytes': 1}
            with patch.object(evidence.time, 'sleep', side_effect=[None, None, RuntimeError('stop')]), \
                 patch.object(evidence, 'snapshot_process', return_value=snapshot), \
                 patch.object(evidence.sp, 'Popen', return_value=sampler) as popen:
                with self.assertRaisesRegex(RuntimeError, 'stop'):
                    evidence.profile_trial(session, 'idle', 1)
                command = popen.call_args.args[0]
                self.assertEqual(command[command.index('-i') + 1], evidence.ALLOWED_PCI)
                self.assertFalse(any('index' in arg for arg in command))


if __name__ == '__main__':
    unittest.main()
