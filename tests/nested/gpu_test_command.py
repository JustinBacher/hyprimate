#!/usr/bin/env python3
"""Run an offscreen test in the Smoke GPU namespace and observe its device FD."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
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
    parser.add_argument('--private-lib', type=Path, required=True)
    parser.add_argument('--pci', default=gpu.DEFAULT_PCI)
    parser.add_argument('--timeout', type=float, required=True)
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ['--'] else args.command
    if not command or not Path(command[0]).is_absolute() or args.timeout <= 0:
        parser.error('supply an absolute executable and a positive timeout')
    executable = Path(command[0]).resolve(strict=True)
    private_lib = args.private_lib.resolve(strict=True)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    selected = gpu.inventory(private_lib, args.pci)
    gpu.evidence.save(out / 'host-inventory.json', selected)
    files = {str(executable): digest(executable)}
    for arg in command[1:]:
        path = Path(arg)
        if path.is_absolute() and path.is_file():
            for source in sorted(path.parent.rglob('*')):
                if source.is_file():
                    files[str(source)] = digest(source)
    gpu.evidence.save(out / 'source-driver.json', {
        'command': command, 'sha256': files,
        'driver': Path('/proc/driver/nvidia/version').read_text(),
        'pci_driver': (Path('/sys/class/drm') / Path(selected['render_node']).name / 'device/driver').resolve(strict=True).name,
        'timing_physically_signed_off': False,
    })
    with tempfile.TemporaryDirectory(prefix='gpu-test-', dir='/tmp') as temp:
        session = gpu.GpuHeadlessSession(Path(temp), out, None, selected['render_node'], 'native',
                                         private_lib=private_lib, pci=args.pci,
                                         child_env={'EGL_PLATFORM': 'surfaceless'})
        env = session.env | session.child_env

        observed = None
        with (out / 'run.stdout').open('w') as stdout, (out / 'run.stderr').open('w') as stderr:
            process = subprocess.Popen(session.sandbox_argv(command), env=env, stdout=stdout,
                                       stderr=stderr, start_new_session=True)
            deadline = time.monotonic() + args.timeout
            while process.poll() is None:
                if observed is None:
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
        if not any('GL_RENDERER:' in line and selected['model'] in line for line in text.splitlines()):
            raise RuntimeError(f"command did not report the required GL renderer {selected['model']}")
        if observed is None:
            raise RuntimeError('could not observe selected NVIDIA device in the test process')


if __name__ == '__main__':
    run()
