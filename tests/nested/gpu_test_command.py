#!/usr/bin/env python3
"""Run an offscreen test in an isolated NVIDIA or software-only namespace."""
import argparse
import hashlib
import math
import os
from pathlib import Path
import subprocess
import signal
import time
import tempfile

import smoke_gpu_session as gpu


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def run():
    parser = argparse.ArgumentParser()
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--private-lib', type=Path)
    backend = parser.add_mutually_exclusive_group()
    backend.add_argument('--pci')
    backend.add_argument('--software', action='store_true')
    parser.add_argument('--timeout', type=float, required=True)
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ['--'] else args.command
    if not command or not Path(command[0]).is_absolute() or not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error('supply an absolute executable and a positive finite timeout')
    if not args.software and args.private_lib is None:
        parser.error('--private-lib is required for GPU mode')
    executable = Path(command[0]).resolve(strict=True)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    selected = None
    private_lib = None
    if not args.software:
        private_lib = args.private_lib.resolve(strict=True)
        selected = gpu.inventory(private_lib, args.pci or gpu.DEFAULT_PCI)
        gpu.evidence.save(out / 'host-inventory.json', selected)
    files = {str(executable): digest(executable)}
    for arg in command[1:]:
        path = Path(arg)
        if path.is_absolute() and path.is_file():
            if path.suffix == '.json':
                for source in sorted(path.parent.rglob('*')):
                    if source.is_file():
                        files[str(source)] = digest(source)
            else:
                files[str(path)] = digest(path)
        elif path.is_absolute() and path.is_dir():
            for source in sorted(path.rglob('*')):
                if source.is_file():
                    files[str(source)] = digest(source)
    provenance = {'command': command, 'sha256': files, 'timing_physically_signed_off': False}
    if args.software:
        mesa_vendor = Path('/usr/share/glvnd/egl_vendor.d/50_mesa.json').resolve(strict=True)
        provenance.update(backend='mesa-software', egl_vendor=str(mesa_vendor))
    else:
        provenance.update(driver=Path('/proc/driver/nvidia/version').read_text(),
                          pci_driver=(Path('/sys/class/drm') / Path(selected['render_node']).name /
                                      'device/driver').resolve(strict=True).name)
    gpu.evidence.save(out / 'source-driver.json', provenance)
    with tempfile.TemporaryDirectory(prefix='gpu-test-', dir='/tmp') as temp:
        runtime = Path(temp)
        if args.software:
            session = gpu.construction.Session(runtime, out, None, None)
            env = session.env
            for key in ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'GBM_BACKENDS_PATH', 'AQ_DRM_DEVICES',
                        'KWIN_RENDER_NODES', 'XAUTHORITY', 'ICEAUTHORITY', 'DRI_PRIME',
                        'MESA_LOADER_DRIVER_OVERRIDE', '__NV_PRIME_RENDER_OFFLOAD', '__GLX_VENDOR_LIBRARY_NAME'):
                env.pop(key, None)
            host_runtime = Path(os.environ['XDG_RUNTIME_DIR']).resolve(strict=True)
            env.update(EGL_PLATFORM='surfaceless', LIBGL_ALWAYS_SOFTWARE='true',
                       __EGL_VENDOR_LIBRARY_FILENAMES=str(mesa_vendor),
                       SMOKE_HOST_RUNTIME=str(host_runtime), SMOKE_HOST_NET_NS=os.readlink('/proc/self/ns/net'),
                       DBUS_SESSION_BUS_ADDRESS=f'unix:path={runtime}/no-session-bus',
                       DBUS_SYSTEM_BUS_ADDRESS=f'unix:path={runtime}/no-system-bus')
            argv = gpu.sandbox_argv(command, out=out, host_runtime=host_runtime, devices=[], software=True)
        else:
            session = gpu.GpuHeadlessSession(runtime, out, None, selected['render_node'], 'native',
                                             private_lib=private_lib, pci=args.pci or gpu.DEFAULT_PCI,
                                             child_env={'EGL_PLATFORM': 'surfaceless'})
            env = session.env | session.child_env
            argv = session.sandbox_argv(command)

        observed = None
        with (out / 'run.stdout').open('w') as stdout, (out / 'run.stderr').open('w') as stderr:
            process = subprocess.Popen(argv, env=env, stdout=stdout,
                                       stderr=stderr, start_new_session=True, close_fds=True)
            deadline = time.monotonic() + args.timeout
            while process.poll() is None:
                if not args.software and observed is None:
                    pending = [process.pid]
                    while pending:
                        pid = pending.pop()
                        proc = Path('/proc') / str(pid)
                        try:
                            pending.extend(int(child) for child in (proc / 'task' / str(pid) / 'children').read_text().split())
                            if (proc / 'exe').resolve(strict=True) != executable:
                                continue
                            for fd in (proc / 'fd').iterdir():
                                try:
                                    if str(fd.readlink()) == selected['nvidia_device']:
                                        observed = {'test_pid': pid, 'fd': fd.name,
                                                    'fdinfo': (proc / 'fdinfo' / fd.name).read_text(),
                                                    'pci': selected['pci'], 'device': selected['nvidia_device'],
                                                    'executable': str(executable)}
                                        break
                                except FileNotFoundError:
                                    continue
                        except FileNotFoundError:
                            continue
                if time.monotonic() >= deadline:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()
                    break
                time.sleep(0.002)
            code = process.returncode
        gpu.evidence.save(out / 'run-exit.json', {'exit_code': code, 'timeout_seconds': args.timeout})
        if observed is not None:
            gpu.evidence.save(out / 'test-device.json', observed)
        if code != 0:
            raise RuntimeError(f'command failed or timed out: exit={code}; see {out}')
        text = (out / 'run.stdout').read_text(errors='replace') + (out / 'run.stderr').read_text(errors='replace')
        if args.software:
            if not any('GL_RENDERER:' in line and 'llvmpipe' in line.lower() for line in text.splitlines()):
                raise RuntimeError('command did not report a llvmpipe GL renderer')
        else:
            if not any('GL_RENDERER:' in line and selected['model'] in line for line in text.splitlines()):
                raise RuntimeError(f"command did not report the required GL renderer {selected['model']}")
            if observed is None:
                raise RuntimeError('could not observe selected NVIDIA device in the test process')


if __name__ == '__main__':
    run()
