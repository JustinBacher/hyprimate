#!/usr/bin/env python3
"""Private NVIDIA GPU-backed headless session for evidence."""
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile

import compute_evidence as evidence
import construction_evidence as construction

DEFAULT_PCI = '0000:04:00.0'
VENDOR = '/usr/share/glvnd/egl_vendor.d/10_nvidia.json'
OUTPUT = 'smoke-headless'


def inventory(private_lib, pci=DEFAULT_PCI):
    if not re.fullmatch(r'[0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-7]', pci):
        raise ValueError(f'invalid PCI address: {pci}')
    pci = pci.lower()
    drm = Path('/sys/bus/pci/devices') / pci / 'drm'
    names = [p.name for p in drm.iterdir()]
    cards = [name for name in names if re.fullmatch(r'card\d+', name)]
    renders = [name for name in names if re.fullmatch(r'renderD\d+', name)]
    if len(cards) != 1 or len(renders) != 1:
        raise RuntimeError(f'PCI device {pci} does not have exactly one card and render node: {names}')
    card, render = (Path('/dev/dri') / cards[0], Path('/dev/dri') / renders[0])
    info = (Path('/proc/driver/nvidia/gpus') / pci / 'information').read_text()
    minor = re.search(r'^Device Minor:\s*(\d+)\s*$', info, re.M)
    model = re.search(r'^Model:\s*(.+?)\s*$', info, re.M)
    if not minor or not model:
        raise RuntimeError(f'NVIDIA model or minor unavailable for {pci}')
    nvidia = Path('/dev') / ('nvidia' + minor.group(1))
    for node in (card, render, nvidia, Path('/dev/nvidiactl'), Path('/dev/nvidia-modeset')):
        if not node.is_char_device() or not os.access(node, os.R_OK | os.W_OK):
            raise RuntimeError(f'required device inaccessible: {node}')
    for node in (card, render):
        actual = (Path('/sys/class/drm') / node.name / 'device').resolve(strict=True).name
        if actual != pci:
            raise RuntimeError(f'{node} maps to {actual}, not {pci}')
    connectors = sorted(Path('/sys/class/drm').glob(card.name + '-*/status'))
    states = {p.parent.name: p.read_text().strip() for p in connectors}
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
    return {'pci': pci, 'card': str(card), 'render_node': str(render),
            'nvidia_device': str(nvidia), 'model': model.group(1), 'connectors': states,
            'private_library_path': str(private_lib), 'egl_vendor': VENDOR}


def process_identity(pid):
    # comm may contain spaces and parentheses; the fields after its final
    # parenthesis begin at Linux proc stat column 3 (state).
    fields = (Path('/proc') / str(pid) / 'stat').read_text().rsplit(')', 1)[1].split()
    return int(fields[1]), int(fields[19])  # Parent PID and process start ticks.


def is_owned_fixture(pid, launcher_pid, receipt):
    if pid != receipt['pid']:
        return False
    try:
        parent, start = process_identity(pid)
        if start != receipt['pid_start_ticks']:
            return False
        while pid > 1:
            if pid == launcher_pid:
                return True
            pid = parent
            parent, _ = process_identity(pid)
    except FileNotFoundError:
        pass
    return False


def sandbox_exec(inventory_file, command, *, software=False):
    # This runs inside the same mount namespace immediately before exec.
    dri = sorted(p.name for p in Path('/dev/dri').iterdir())
    inputs = sorted(p.name for p in Path('/dev/input').iterdir())
    nvidia = sorted(p.name for p in Path('/dev').glob('nvidia*'))
    allowed = set() if software else {os.environ['SMOKE_NVIDIA_NODE'], 'nvidiactl', 'nvidia-modeset'}
    if not software:
        allowed.update(p.name for p in (Path('/dev/nvidia-uvm'),) if p.exists())
    inherited_gpu_fds = []
    if software:
        for fd in Path('/proc/self/fd').iterdir():
            try:
                target = str(fd.readlink())
            except FileNotFoundError:
                continue
            if target.startswith(('/dev/dri/', '/dev/nvidia')):
                inherited_gpu_fds.append(target)
    host_runtime = Path(os.environ['SMOKE_HOST_RUNTIME'])
    runtime_entries = sorted(p.name for p in host_runtime.iterdir()) if host_runtime.exists() else []
    masked = {str(path): sorted(p.name for p in path.iterdir()) if path.is_dir() else []
              for path in (Path('/run/user'), Path('/run/dbus'), Path('/tmp/.X11-unix'))}
    expected_session_bus = 'unix:path=' + os.environ['XDG_RUNTIME_DIR'] + '/no-session-bus'
    expected_system_bus = 'unix:path=' + os.environ['XDG_RUNTIME_DIR'] + '/no-system-bus'
    network_namespace = os.readlink('/proc/self/ns/net')
    if (dri != ([] if software else [os.environ['SMOKE_RENDER_NODE']]) or inputs or
            set(nvidia) != allowed or inherited_gpu_fds or runtime_entries
            or any(masked.values()) or os.environ.get('DISPLAY')
            or network_namespace == os.environ['SMOKE_HOST_NET_NS']
            or (Path(os.environ['XDG_RUNTIME_DIR']) / 'no-session-bus').exists()
            or (Path(os.environ['XDG_RUNTIME_DIR']) / 'no-system-bus').exists()
            or os.environ.get('HYPRLAND_NO_SD_VARS') != '1'
            or os.environ.get('DBUS_SESSION_BUS_ADDRESS') != expected_session_bus
            or os.environ.get('DBUS_SYSTEM_BUS_ADDRESS') != expected_system_bus):
        raise RuntimeError(f'unsafe sandbox inventory: {dri}, {inputs}, {nvidia}, {runtime_entries}, {masked}')
    result = {'dri': dri, 'input': inputs, 'nvidia': nvidia,
              'masked_host_runtime_entries': runtime_entries,
              'masked_socket_directories': masked,
              'network_namespace': network_namespace,
              'host_network_namespace': os.environ['SMOKE_HOST_NET_NS'],
              'hyprland_no_sd_vars': os.environ['HYPRLAND_NO_SD_VARS'],
              'session_bus': expected_session_bus, 'system_bus': expected_system_bus,
              'pid': os.getpid(), 'pid_start_ticks': process_identity('self')[1]}
    if not software:
        # Only the selected GPU may be visible through sysfs DRM or NVIDIA's listing.
        drm_entries = sorted(p.name for p in Path('/sys/class/drm').iterdir())
        gpus = Path('/proc/driver/nvidia/gpus')
        nvidia_gpus = sorted(p.name for p in gpus.iterdir()) if gpus.is_dir() else []
        render = os.environ['SMOKE_RENDER_NODE']
        if (render not in drm_entries or any(
                not (name == render or name == os.environ['SMOKE_CARD'] or
                     name.startswith(os.environ['SMOKE_CARD'] + '-')) for name in drm_entries)
                or nvidia_gpus not in ([], [os.environ['SMOKE_GPU_PCI']])):
            raise RuntimeError(f'other GPUs visible in the sandbox: {drm_entries}, {nvidia_gpus}')
        result['visible_drm_entries'] = drm_entries
        result['visible_nvidia_gpus'] = nvidia_gpus
    if software:
        sysfs_entries = sorted(p.name for p in Path('/sys').iterdir())
        if sysfs_entries:
            raise RuntimeError(f'host sysfs not masked: {sysfs_entries}')
        result['masked_sysfs_entries'] = sysfs_entries
        result['inherited_gpu_fds'] = inherited_gpu_fds
        result['backend'] = 'software'
    construction.save(Path(inventory_file), result)
    os.execv(command[0], command)

def selected_gpu_view(gpu):
    """bwrap arguments that leave only the selected GPU in /sys/class/drm and NVIDIA's /proc listing."""
    drm = Path('/sys/class/drm')
    card = Path(gpu['card']).name
    keep = [Path(gpu['render_node']).name, card]
    keep += sorted(entry.name for entry in drm.iterdir() if entry.name.startswith(card + '-'))
    view = ['--tmpfs', str(drm)]
    for name in keep:
        view += ['--symlink', os.readlink(drm / name), str(drm / name)]
    gpus = Path('/proc/driver/nvidia/gpus')
    if gpus.is_dir():
        view += ['--tmpfs', str(gpus), '--ro-bind', str(gpus / gpu['pci']), str(gpus / gpu['pci'])]
    return view


def sandbox_argv(argv, *, out, host_runtime, devices, bundle_root=None, software=False,
                 inventory_name='namespace-inventory.json', gpu=None, binds=()):
    """Wrap an absolute executable in the private device and desktop namespace."""
    if not argv or not Path(argv[0]).is_absolute():
        raise ValueError('sandbox executable must be an absolute path')
    wrapped = ['bwrap', '--die-with-parent', '--unshare-net', '--dev-bind', '/', '/',
               '--dev', '/dev', '--dir', '/dev/dri', '--dir', '/dev/input',
               '--tmpfs', '/run/user']
    if software:
        # Do not let a software-only test enumerate host PCI/DRM sysfs devices.
        wrapped += ['--tmpfs', '/sys']
    elif gpu is not None:
        # GPU mode: the selected device nodes are the only ones in /dev, and
        # the DRM class and NVIDIA GPU listing show only that device too.
        wrapped += selected_gpu_view(gpu)
    if not host_runtime.is_relative_to('/run/user'):
        wrapped += ['--tmpfs', str(host_runtime)]
    for path in ('/run/dbus', '/tmp/.X11-unix'):
        if Path(path).is_dir():
            wrapped += ['--tmpfs', path]
    for node in devices:
        wrapped += ['--dev-bind', str(node), str(node)]
    # Explicit extra paths (e.g. one parent Wayland socket) after the masks.
    for source, target in binds:
        wrapped += ['--bind', str(source), str(target)]
    if bundle_root is not None:
        wrapped += ['--tmpfs', '/usr/local/share',
                    '--dir', '/usr/local/share/hyprimate',
                    '--dir', '/usr/local/share/hyprimate/shaders',
                    '--ro-bind', str(bundle_root), '/usr/local/share/hyprimate/shaders']
    mode = '--sandbox-exec-software' if software else '--sandbox-exec'
    return wrapped + [sys.executable, str(Path(__file__).resolve()), mode,
                      str(out / inventory_name), '--', *map(str, argv)]



class PreflightComplete(Exception):
    pass


class GpuHeadlessSession(evidence.DrmSession):
    OUTPUT_PREFIX = OUTPUT

    def __init__(self, *args, private_lib, bundle_root=None, preflight=False, pci=DEFAULT_PCI,
                 hyprland_env=None, **kwargs):
        self.hyprland_env = dict(hyprland_env or {})
        self.private_lib = private_lib
        self.gpu = inventory(private_lib, pci)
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
        self.env.pop('AQ_DRM_DEVICES', None)
        self.env['DBUS_SESSION_BUS_ADDRESS'] = f'unix:path={self.runtime}/no-session-bus'
        self.env['DBUS_SYSTEM_BUS_ADDRESS'] = f'unix:path={self.runtime}/no-system-bus'
        self.child_env.update(LD_LIBRARY_PATH=str(self.private_lib),
                              __EGL_VENDOR_LIBRARY_FILENAMES=VENDOR,
                              GBM_BACKENDS_PATH=str(self.private_lib / 'gbm'),
                              LIBSEAT_BACKEND='noop',
                              SMOKE_RENDER_NODE=Path(self.gpu['render_node']).name,
                              SMOKE_NVIDIA_NODE=Path(self.gpu['nvidia_device']).name,
                              SMOKE_CARD=Path(self.gpu['card']).name, SMOKE_GPU_PCI=self.gpu['pci'],
                              SMOKE_HOST_RUNTIME=str(self.host_runtime),
                              SMOKE_HOST_NET_NS=os.readlink('/proc/self/ns/net'))

    def wrap_argv(self, argv):
        if Path(str(argv[0])).name == 'Hyprland':
            command = ['/usr/bin/Hyprland', *argv[1:]]
            if self.hyprland_env:
                # Apply compositor-only settings after sandbox verification.
                # In particular, don't preload audit code into bwrap or Python.
                command = ['/usr/bin/env', '--', *(f'{key}={value}' for key, value in self.hyprland_env.items()),
                           *command]
            return self.sandbox_argv(command)
        return self.client_argv(argv)

    def client_argv(self, argv):
        executable = shutil.which(str(argv[0]))
        if executable is None:
            raise FileNotFoundError(f'private client executable not found: {argv[0]}')
        name = Path(str(argv[0])).name
        if len(argv) > 1 and Path(str(argv[1])).name in ('paper_scene.py', 'burn_evidence.py'):
            name = Path(str(argv[1])).stem
        return self.sandbox_argv([str(Path(executable).absolute()), *argv[1:]],
                                 inventory_name=f'namespace-client-{name}.json')

    def owns_scene_client(self, pid):
        if self.scene.poll() is not None:
            return False
        receipt = json.loads((self.out / 'namespace-client-paper_scene.json').read_text())
        return is_owned_fixture(pid, self.scene.pid, receipt)

    def run_capture(self, argv, *, extra=None, **kwargs):
        return subprocess.run(self.client_argv(argv), env=self.env | self.child_env | (extra or {}), **kwargs)

    def sandbox_argv(self, argv, *, inventory_name='namespace-inventory.json'):
        """Wrap an absolute executable in a fresh sandbox with the same private policy."""
        # Never expose a primary DRM card: the private compositor cannot acquire KMS master.
        devices = [Path(self.gpu['render_node']), Path(self.gpu['nvidia_device']),
                   Path('/dev/nvidiactl'), Path('/dev/nvidia-modeset')]
        devices += [p for p in (Path('/dev/nvidia-uvm'),) if p.is_char_device()]
        return sandbox_argv(argv, out=self.out, host_runtime=self.host_runtime,
                            devices=devices, bundle_root=self.bundle_root, inventory_name=inventory_name,
                            gpu=self.gpu)

    def start_parent(self):
        # A private headless Wayland parent supplies the allocator without a DRM primary node.
        argv = ['/usr/bin/dbus-run-session', '--', '/usr/bin/kwin_wayland', '--virtual',
                '--socket', 'gpu-parent', '--width', '1280', '--height', '960',
                '--no-lockscreen', '--no-global-shortcuts', '--no-kactivities']
        with (self.out / 'parent.log').open('w') as log:
            parent = subprocess.Popen(self.sandbox_argv(argv, inventory_name='namespace-parent.json'),
                                      env=self.env | self.child_env,
                                      stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        self.processes.append(parent)
        evidence.until(lambda: (self.runtime / 'gpu-parent').is_socket(), parent)
        self.env['WAYLAND_DISPLAY'] = 'gpu-parent'
        with (self.out / 'parent-wayland-info.txt').open('w') as log:
            self.run_capture(['wayland-info'], stdout=log, stderr=subprocess.STDOUT,
                             check=True, timeout=5)
        self.child_env['AQ_BACKENDS'] = 'wayland'

    def start_hyprland(self, config):
        self.config = Path(config)
        with self.config.open('a') as stream:
            stream.write(f'\nhl.monitor({{output="{OUTPUT}",mode="1280x960@60",position="0x0",scale=1}})\n')
        return self.start(self.out / 'hyprland.log', ['Hyprland', '-c', config])

    def hc(self, *args):
        if args == ('-j', 'monitors') and not self.output_created:
            self.output_created = True
            inventory(self.private_lib, self.gpu['pci'])
            result = super().hc('output', 'create', 'headless', OUTPUT)
            if result != 'ok':
                raise RuntimeError(f'headless output creation failed: {result}')
            super().hc('eval', f'hl.monitor({{output="{OUTPUT}",mode="1280x960@60",position="0x0",scale=1}})')
            last_monitors = []

            def monitors():
                nonlocal last_monitors
                last_monitors = json.loads(super(GpuHeadlessSession, self).hc('-j', 'monitors', 'all'))
                return last_monitors

            def ready_monitors():
                rows = monitors()
                return rows if any(m['name'] == OUTPUT and m['width'] == 1280 and m['height'] == 960
                                   and not m['disabled'] for m in rows) else None

            def isolated_monitors():
                rows = monitors()
                active = [m for m in rows if not m['disabled']]
                return rows if len(active) == 1 and active[0]['name'] == OUTPUT else None

            def focused_monitors():
                rows = isolated_monitors()
                if rows is None:
                    return None
                headless = next(m for m in rows if m['name'] == OUTPUT)
                if headless['focused'] and headless['activeWorkspace']['id'] > 0:
                    return rows
                return None

            try:
                before = evidence.until(ready_monitors, self.hypr)
                evidence.save(self.out / 'monitors-before-isolation.json', before)
                for row in before:
                    if row['name'] == OUTPUT or row['disabled']:
                        continue
                    if not row['name'].startswith('WAYLAND-'):
                        raise RuntimeError(f"unexpected active private output: {row['name']}")
                    name = json.dumps(row['name'])
                    with self.config.open('a') as stream:
                        stream.write(f'hl.monitor({{output={name},disabled=true}})\n')
                    super().hc('eval', f'hl.monitor({{output={name},disabled=true}})')
                disconnected = evidence.until(isolated_monitors, self.hypr)
                evidence.save(self.out / 'monitors-after-disconnect.json', disconnected)
                super().hc('dispatch', f'hl.dsp.focus({{monitor={json.dumps(OUTPUT)}}})')
                after = evidence.until(focused_monitors, self.hypr)
                evidence.save(self.out / 'monitors-after-isolation.json', after)
                monitor = next(m for m in after if m['name'] == OUTPUT)
                evidence.save(self.out / 'headless-monitor.json', monitor)
            except BaseException:
                focused = next((m for m in last_monitors if m.get('focused')), None)
                evidence.save(self.out / 'monitor-isolation-failure.json', {
                    'monitors': last_monitors,
                    'active_workspace': focused.get('activeWorkspace') if focused else None})
                raise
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
        renderer = next((line for line in lines if 'CHyprOpenGLImpl::CHyprOpenGLImpl' in line
                         and 'Renderer:' in line and self.gpu['model'] in line), None)
        if renderer is None:
            raise RuntimeError(f"Hyprland renderer does not identify {self.gpu['model']}")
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
                if str(target) not in (self.gpu['render_node'], self.gpu['nvidia_device']):
                    continue
                info = (Path(f'/proc/{self.hypr_pid}/fdinfo') / fd.name).read_text()
            except FileNotFoundError:
                continue  # Descriptor closed concurrently.
            except PermissionError as error:
                raise RuntimeError('cannot inspect compositor DRM ownership; in-process FD observer required') from error
            if target.parent == Path('/dev/dri'):
                pci = (Path('/sys/class/drm') / target.name / 'device').resolve(strict=True).name
                match = re.search(r'^drm-pdev:\s*(\S+)', info, re.M)
                if pci != self.gpu['pci'] or (match and match.group(1) != pci):
                    raise RuntimeError(f'compositor descriptor GPU mismatch: {target}')
            owned.append({'fd': fd.name, 'device': str(target), 'pci': self.gpu['pci'], 'fdinfo': info})
        if self.gpu['nvidia_device'] not in {item['device'] for item in owned}:
            raise RuntimeError('compositor does not own the selected NVIDIA GPU device')
        render_owned = self.gpu['render_node'] in {item['device'] for item in owned}
        result = {'requested_node': self.gpu['render_node'],
                  'primary_renderer_node': self.gpu['render_node'] if render_owned else None,
                  'pci_device': self.gpu['pci'], 'hardware': True, 'lines': [renderer]}
        result['strict_owned_drm_fds'] = owned
        evidence.save(self.out / 'device.json', result)
        return result


def session_run(out, plugin, callback, *, private_lib, child_env, preflight=False, bundle_root=None,
                pci=DEFAULT_PCI, hyprland_env=None):
    private_lib = Path(private_lib).resolve(strict=True)
    if bundle_root is not None:
        bundle_root = Path(bundle_root).resolve(strict=True)
        if not bundle_root.is_dir():
            raise ValueError('bundle root must be a directory')
    out.mkdir(parents=True)
    selected = inventory(private_lib, pci)
    evidence.save(out / 'host-inventory.json', selected)
    with tempfile.TemporaryDirectory(prefix='sg-', dir='/tmp') as temp:
        session = GpuHeadlessSession(Path(temp), out, plugin, selected['render_node'], 'native',
                                     private_lib=private_lib, child_env=child_env, preflight=preflight,
                                     bundle_root=bundle_root, pci=pci, hyprland_env=hyprland_env)
        try:
            try:
                session.boot()
            except PreflightComplete:
                return {'preflight': 'renderer and ownership verified', 'device': json.loads((out / 'device.json').read_text())}
            result = callback(session)
            result['device'] = json.loads((out / 'device.json').read_text())
            result['evidence_backend'] = 'nvidia-private-headless'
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
    if len(sys.argv) < 5 or sys.argv[1] not in ('--sandbox-exec', '--sandbox-exec-software') or sys.argv[3] != '--':
        raise SystemExit('internal sandbox entry point only')
    sandbox_exec(sys.argv[2], sys.argv[4:], software=sys.argv[1] == '--sandbox-exec-software')
