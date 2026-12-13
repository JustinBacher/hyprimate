#!/usr/bin/env python3
"""Private 5060 Ti DRM-backed headless session for Smoke evidence."""
import json
import os
from pathlib import Path
import re
import shutil
import signal
import sys
import tempfile

import compute_evidence as evidence
import construction_evidence as construction

PCI = '0000:0b:00.0'
CARD = Path('/dev/dri/card2')
RENDER = Path('/dev/dri/renderD129')
NVIDIA = Path('/dev/nvidia1')
VENDOR = '/usr/share/glvnd/egl_vendor.d/10_nvidia.json'
OUTPUT = 'smoke-headless'


def inventory(private_lib):
    for node in (CARD, RENDER, NVIDIA, Path('/dev/nvidiactl'), Path('/dev/nvidia-modeset')):
        if not node.is_char_device() or not os.access(node, os.R_OK | os.W_OK):
            raise RuntimeError(f'required device inaccessible: {node}')
    for node in (CARD, RENDER):
        actual = (Path('/sys/class/drm') / node.name / 'device').resolve(strict=True).name
        if actual != PCI:
            raise RuntimeError(f'{node} maps to {actual}, not {PCI}')
    info = (Path('/proc/driver/nvidia/gpus') / PCI / 'information').read_text()
    if not re.search(r'^Device Minor:\s*1\s*$', info, re.M) or 'RTX 5060 Ti' not in info:
        raise RuntimeError('NVIDIA device minor/model does not identify the 5060 Ti')
    connectors = sorted(Path('/sys/class/drm').glob('card2-*/status'))
    states = {p.parent.name: p.read_text().strip() for p in connectors}
    if not states or any(value != 'disconnected' for value in states.values()):
        raise RuntimeError(f'card2 connectors must all be disconnected: {states}')
    required = ('libEGL_nvidia.so.0', 'libGLESv2_nvidia.so.2',
                'libnvidia-allocator.so.1', 'gbm/nvidia-drm_gbm.so')
    missing = [name for name in required if not (private_lib / name).is_file()]
    for name in ('libnvidia-eglcore.so.*', 'libnvidia-glsi.so.*',
                 'libnvidia-gpucomp.so.*', 'libnvidia-tls.so.*'):
        if not any(path.is_file() for path in private_lib.glob(name)):
            missing.append(name)
    if missing or not Path(VENDOR).is_file():
        raise RuntimeError(f'private NVIDIA runtime or EGL vendor file unavailable: {missing}')
    if not shutil.which('bwrap'):
        raise RuntimeError('bubblewrap required; refusing unsandboxed launch')
    return {'pci': PCI, 'card': str(CARD), 'render_node': str(RENDER),
            'nvidia_device': str(NVIDIA), 'connectors': states,
            'private_library_path': str(private_lib), 'egl_vendor': VENDOR}


def sandbox_exec(inventory_file, command):
    # This runs inside the same mount namespace immediately before exec Hyprland.
    dri = sorted(p.name for p in Path('/dev/dri').iterdir())
    inputs = sorted(p.name for p in Path('/dev/input').iterdir())
    nvidia = sorted(p.name for p in Path('/dev').glob('nvidia*'))
    allowed = {'nvidia1', 'nvidiactl', 'nvidia-modeset'}
    allowed.update(p.name for p in (Path('/dev/nvidia-uvm'),) if p.exists())
    host_runtime = Path(os.environ['SMOKE_HOST_RUNTIME'])
    runtime_entries = sorted(p.name for p in host_runtime.iterdir()) if host_runtime.exists() else []
    masked = {str(path): sorted(p.name for p in path.iterdir()) if path.is_dir() else []
              for path in (Path('/run/user'), Path('/run/dbus'), Path('/tmp/.X11-unix'))}
    expected_session_bus = 'unix:path=' + os.environ['XDG_RUNTIME_DIR'] + '/no-session-bus'
    expected_system_bus = 'unix:path=' + os.environ['XDG_RUNTIME_DIR'] + '/no-system-bus'
    network_namespace = os.readlink('/proc/self/ns/net')
    if (dri != ['card2', 'renderD129'] or inputs or set(nvidia) != allowed or runtime_entries
            or any(masked.values()) or os.environ.get('DISPLAY')
            or network_namespace == os.environ['SMOKE_HOST_NET_NS']
            or (Path(os.environ['XDG_RUNTIME_DIR']) / 'no-session-bus').exists()
            or (Path(os.environ['XDG_RUNTIME_DIR']) / 'no-system-bus').exists()
            or os.environ.get('HYPRLAND_NO_SD_VARS') != '1'
            or os.environ.get('DBUS_SESSION_BUS_ADDRESS') != expected_session_bus
            or os.environ.get('DBUS_SYSTEM_BUS_ADDRESS') != expected_system_bus):
        raise RuntimeError(f'unsafe sandbox inventory: {dri}, {inputs}, {nvidia}, {runtime_entries}, {masked}')
    construction.save(Path(inventory_file), {'dri': dri, 'input': inputs, 'nvidia': nvidia,
                                               'masked_host_runtime_entries': runtime_entries,
                                               'masked_socket_directories': masked,
                                               'network_namespace': network_namespace,
                                               'host_network_namespace': os.environ['SMOKE_HOST_NET_NS'],
                                               'hyprland_no_sd_vars': os.environ['HYPRLAND_NO_SD_VARS'],
                                               'session_bus': expected_session_bus,
                                               'system_bus': expected_system_bus})
    os.execv(command[0], command)


class PreflightComplete(Exception):
    pass


class GpuHeadlessSession(evidence.DrmSession):
    OUTPUT_PREFIX = OUTPUT

    def __init__(self, *args, private_lib, bundle_root=None, preflight=False, **kwargs):
        self.private_lib = private_lib
        self.bundle_root = bundle_root
        self.host_runtime = Path(os.environ['XDG_RUNTIME_DIR']).resolve(strict=True)
        self.preflight_only = preflight
        self.output_created = False
        super().__init__(*args, **kwargs)
        if self.runtime == self.host_runtime or self.host_runtime in self.runtime.parents:
            raise RuntimeError('private runtime must be outside the desktop runtime')
        for key in ('XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'XDG_DATA_HOME', 'XDG_STATE_HOME'):
            Path(self.env[key]).mkdir(parents=True, exist_ok=True)
        self.env.pop('XAUTHORITY', None)
        self.env.pop('ICEAUTHORITY', None)
        self.env['DBUS_SESSION_BUS_ADDRESS'] = f'unix:path={self.runtime}/no-session-bus'
        self.env['DBUS_SYSTEM_BUS_ADDRESS'] = f'unix:path={self.runtime}/no-system-bus'
        self.child_env.update(LD_LIBRARY_PATH=str(self.private_lib),
                              __EGL_VENDOR_LIBRARY_FILENAMES=VENDOR,
                              GBM_BACKENDS_PATH=str(self.private_lib / 'gbm'),
                              LIBSEAT_BACKEND='noop', AQ_DRM_DEVICES=str(CARD),
                              SMOKE_HOST_RUNTIME=str(self.host_runtime),
                              SMOKE_HOST_NET_NS=os.readlink('/proc/self/ns/net'))

    def wrap_argv(self, argv):
        if Path(str(argv[0])).name != 'Hyprland':
            return argv
        devices = [CARD, RENDER, NVIDIA, Path('/dev/nvidiactl'), Path('/dev/nvidia-modeset')]
        devices += [p for p in (Path('/dev/nvidia-uvm'),) if p.is_char_device()]
        wrapped = ['bwrap', '--die-with-parent', '--unshare-net', '--dev-bind', '/', '/',
                   '--dev', '/dev', '--dir', '/dev/dri', '--dir', '/dev/input',
                   '--tmpfs', '/run/user']
        if not self.host_runtime.is_relative_to('/run/user'):
            wrapped += ['--tmpfs', str(self.host_runtime)]
        for path in ('/run/dbus', '/tmp/.X11-unix'):
            if Path(path).is_dir():
                wrapped += ['--tmpfs', path]
        for node in devices:
            wrapped += ['--dev-bind', str(node), str(node)]
        if self.bundle_root is not None:
            wrapped += ['--tmpfs', '/usr/local/share',
                        '--dir', '/usr/local/share/hyprimate',
                        '--dir', '/usr/local/share/hyprimate/shaders',
                        '--ro-bind', str(self.bundle_root), '/usr/local/share/hyprimate/shaders']
        return wrapped + [sys.executable, str(Path(__file__).resolve()), '--sandbox-exec',
                          str(self.out / 'namespace-inventory.json'), '--',
                          '/usr/bin/Hyprland', *map(str, argv[1:])]

    def start_hyprland(self, config):
        return self.start(self.out / 'hyprland.log', ['Hyprland', '-c', config])

    def hc(self, *args):
        if args == ('-j', 'monitors') and not self.output_created:
            self.output_created = True
            inventory(self.private_lib)  # Recheck before creating any output.
            result = super().hc('output', 'create', 'headless', OUTPUT)
            if result != 'ok':
                raise RuntimeError(f'headless output creation failed: {result}')
            super().hc('eval', f'hl.monitor({{output="{OUTPUT}",mode="1280x960@60",position="0x0",scale=1}})')
            monitor = evidence.until(
                lambda: next((m for m in json.loads(super(GpuHeadlessSession, self).hc('-j', 'monitors'))
                              if m['name'] == OUTPUT and m['width'] == 1280 and m['height'] == 960), None),
                self.hypr)
            evidence.save(self.out / 'headless-monitor.json', monitor)
            self.verify_device(hardware=True)
            if self.preflight_only:
                raise PreflightComplete()
        return super().hc(*args)

    def cleanup(self):
        try:
            if hasattr(self, 'hypr_pid') and self.hypr.poll() is None:
                if self.plugin_loaded:
                    self.unload_plugin()
                if not self.owns_instance(self.hypr_pid):
                    raise RuntimeError('private compositor process ownership lost before shutdown')
                # Keep the bubblewrap supervisor alive until Hyprland closes its
                # buffered log; signalling its whole group can kill it early.
                os.kill(self.hypr_pid, signal.SIGTERM)
                self.hypr.wait(timeout=6)
        except BaseException:
            construction.Session.cleanup(self)
            raise
        super().cleanup()

    def verify_device(self, hardware=True):
        if not hardware:
            raise RuntimeError('GPU headless session requires hardware rendering')
        lines = self.instance_log.read_text(errors='replace').splitlines()
        if not any('CHyprOpenGLImpl::CHyprOpenGLImpl' in line and
                   'Renderer:' in line and 'RTX 5060 Ti' in line for line in lines):
            raise RuntimeError('Hyprland NVIDIA 5060 Ti GL renderer not verified')
        # Unlike the generic helper, inaccessible descriptors are never silently skipped.
        fds = Path(f'/proc/{self.hypr_pid}/fd')
        owned = []
        try:
            descriptors = list(fds.iterdir())
        except PermissionError as error:
            raise RuntimeError('cannot inspect compositor DRM ownership; in-process FD observer required') from error
        for fd in descriptors:
            try:
                target = fd.readlink()
                if target.parent != Path('/dev/dri'):
                    continue
                info = (Path(f'/proc/{self.hypr_pid}/fdinfo') / fd.name).read_text()
            except FileNotFoundError:
                continue  # Descriptor closed concurrently.
            except PermissionError as error:
                raise RuntimeError('cannot inspect compositor DRM ownership; in-process FD observer required') from error
            if target.name not in (CARD.name, RENDER.name):
                raise RuntimeError(f'compositor owns unexpected DRM node {target}')
            pci = (Path('/sys/class/drm') / target.name / 'device').resolve(strict=True).name
            match = re.search(r'^drm-pdev:\s*(\S+)', info, re.M)
            if pci != PCI or (match and match.group(1) != PCI):
                raise RuntimeError(f'compositor descriptor GPU mismatch: {target}')
            owned.append({'fd': fd.name, 'device': str(target), 'pci': pci, 'fdinfo': info})
        if not {str(CARD), str(RENDER)} <= {item['device'] for item in owned}:
            raise RuntimeError('compositor must own both selected card and render node')
        result = super().verify_device(hardware=hardware)
        if result['pci_device'] != PCI or result['primary_renderer_node'] != str(RENDER):
            raise RuntimeError('compositor EGL device does not map to the selected 5060 Ti')
        result['strict_owned_drm_fds'] = owned
        evidence.save(self.out / 'device.json', result)
        return result


def session_run(out, plugin, callback, *, private_lib, child_env, preflight=False, bundle_root=None):
    private_lib = Path(private_lib).resolve(strict=True)
    if bundle_root is not None:
        bundle_root = Path(bundle_root).resolve(strict=True)
        if not bundle_root.is_dir():
            raise ValueError('bundle root must be a directory')
    out.mkdir(parents=True)
    evidence.save(out / 'host-inventory.json', inventory(private_lib))
    with tempfile.TemporaryDirectory(prefix='smoke-gpu-', dir='/tmp') as temp:
        session = GpuHeadlessSession(Path(temp), out, plugin, str(RENDER), 'native',
                                     private_lib=private_lib, child_env=child_env, preflight=preflight,
                                     bundle_root=bundle_root)
        try:
            try:
                session.boot()
            except PreflightComplete:
                return {'preflight': 'renderer and ownership verified', 'device': json.loads((out / 'device.json').read_text())}
            result = callback(session)
            result['device'] = json.loads((out / 'device.json').read_text())
            result['evidence_backend'] = '5060-drm-headless'
            return result
        except BaseException:
            # Boot may fail before an instance is identified; preserve all logs
            # and crash reports from this private runtime before its cleanup.
            for path in (*session.runtime.glob('hypr/*/hyprland*.log'),
                         *session.runtime.glob('home/cache/hyprland/*CrashReport*')):
                destination = out / 'failure-diagnostics' / path.relative_to(session.runtime)
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, destination)
            raise
        finally:
            session.cleanup()


if __name__ == '__main__':
    if len(sys.argv) < 5 or sys.argv[1] != '--sandbox-exec' or sys.argv[3] != '--':
        raise SystemExit('internal sandbox entry point only')
    sandbox_exec(sys.argv[2], sys.argv[4:])
