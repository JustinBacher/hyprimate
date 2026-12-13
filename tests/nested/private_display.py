#!/usr/bin/env python3
"""Start a private, headless NVIDIA Hyprland display without a DRM primary node."""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import time

import smoke_gpu_session as gpu


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--private-lib', type=Path, required=True)
    parser.add_argument('--pci', default=gpu.DEFAULT_PCI)
    duration = parser.add_mutually_exclusive_group()
    duration.add_argument('--duration', type=float, default=60, help='lifetime in seconds (default: 60)')
    duration.add_argument('--hold', action='store_true', help='keep open until Ctrl-C')
    args = parser.parse_args()
    if args.duration <= 0:
        parser.error('--duration must be positive')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    private_lib = args.private_lib.resolve(strict=True)
    selected = gpu.inventory(private_lib, args.pci)
    gpu.evidence.save(out / 'host-inventory.json', selected)
    with tempfile.TemporaryDirectory(prefix='pd-', dir='/tmp') as temp:
        runtime = Path(temp)
        session = gpu.GpuHeadlessSession(runtime, out, None, selected['render_node'], 'native',
                                         private_lib=private_lib, pci=args.pci, child_env={})
        config = runtime / 'hyprland.lua'
        config.write_text((Path(__file__).parent / 'hyprland.lua').read_text())
        try:
            session.start_parent()
            session.hypr = session.start_hyprland(config)
            deadline = time.monotonic() + 15
            instance = None
            while time.monotonic() < deadline and session.hypr.poll() is None:
                query = subprocess.run(['/usr/bin/hyprctl', 'instances', '-j'], env=session.env,
                                       capture_output=True, text=True, timeout=5)
                if query.returncode == 0 and query.stdout.lstrip().startswith('['):
                    for item in json.loads(query.stdout):
                        sig, sock = item['instance'], item['wl_socket']
                        if (session.owns_instance(item['pid']) and Path(sig).name == sig
                                and Path(sock).name == sock and (runtime / sock).is_socket()
                                and (runtime / 'hypr' / sig / '.socket.sock').is_socket()):
                            instance = item
                            break
                if instance:
                    break
                time.sleep(0.05)
            if not instance:
                raise RuntimeError(f'private compositor did not start; see {out / "hyprland.log"}')
            session.signature, session.hypr_pid = instance['instance'], instance['pid']
            session.env.update(HYPRLAND_INSTANCE_SIGNATURE=session.signature,
                               WAYLAND_DISPLAY=instance['wl_socket'])
            session.instance_log = runtime / 'hypr' / session.signature / 'hyprland.log'
            if not session.instance_log.exists():
                session.instance_log = session.instance_log.with_name('hyprlandd.log')
            gpu.evidence.save(out / 'private-instance.json', instance)
            session.hc('-j', 'monitors')  # Creates and verifies the isolated headless output.
            print(f"PCI={selected['pci']} model={selected['model']}", flush=True)
            print(f"Wayland socket: {runtime / instance['wl_socket']}", flush=True)
            print(f"Hyprland IPC socket: {runtime / 'hypr' / session.signature / '.socket.sock'}", flush=True)
            for key in ('XDG_RUNTIME_DIR', 'WAYLAND_DISPLAY', 'HYPRLAND_INSTANCE_SIGNATURE'):
                print(f'export {key}={shlex.quote(session.env[key])}', flush=True)
            print('Private headless output only; Ctrl-C to stop.' if args.hold else
                  f'Private headless output only; stopping after {args.duration:g} seconds.', flush=True)
            deadline = None if args.hold else time.monotonic() + args.duration
            while session.hypr.poll() is None and (deadline is None or time.monotonic() < deadline):
                time.sleep(0.25)
            if session.hypr.poll() is not None:
                raise RuntimeError(f'private compositor exited: {session.hypr.returncode}')
        except KeyboardInterrupt:
            pass
        finally:
            session.cleanup()


if __name__ == '__main__':
    main()
