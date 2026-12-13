#!/usr/bin/env python3
"""Measure effect presentation in a private Hyprland shown full-screen on one live output.

The private compositor runs in the GPU sandbox (only the selected GPU), with the
live session's Wayland socket bound in as its parent. Its single Wayland output
is a full-screen window on a dedicated workspace of the chosen live monitor, so
test windows and effects never touch the user's own workspaces. The measurements
reuse live_display_presentation against the private instance. The live session
only hosts that one window; its monitors are returned to their previous
workspaces afterwards.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time

import live_display_presentation as live
import smoke_gpu_session as gpu

HERE = Path(__file__).resolve().parent
LIVE_ENV = dict(os.environ)


def live_hc(*args):
    result = subprocess.run(['hyprctl', *args], capture_output=True, text=True, timeout=15, env=LIVE_ENV)
    if result.returncode:
        raise RuntimeError((args, result.stdout, result.stderr))
    return result.stdout.strip()


def live_dispatch(expression):
    reply = live_hc('dispatch', expression)
    if reply.lower() != 'ok':
        raise RuntimeError((expression, reply))


def descendants(pid):
    found, pending = set(), [pid]
    while pending:
        current = pending.pop()
        found.add(current)
        try:
            pending += [int(child) for child in
                        Path(f'/proc/{current}/task/{current}/children').read_text().split()]
        except FileNotFoundError:
            continue
    return found


def until(predicate, what, timeout=20):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if value := predicate():
            return value
        time.sleep(.1)
    raise RuntimeError(f'timed out waiting for {what}')


def start_private(runtime, out, gpu_info, live_socket):
    runtime.mkdir(parents=True, exist_ok=True)
    home = runtime / 'home'
    for name in ('config', 'cache', 'data', 'state'):
        (home / name).mkdir(parents=True, exist_ok=True)
    parent = runtime / 'live-parent'
    parent.touch()
    config = runtime / 'hyprland.lua'
    config.write_text((HERE / 'hyprland.lua').read_text() +
                      '\nhl.monitor({output="WAYLAND-1",mode="preferred",position="0x0",scale=1})\n')
    env = {
        'PATH': os.environ['PATH'], 'HOME': str(home), 'XDG_RUNTIME_DIR': str(runtime),
        'XDG_CONFIG_HOME': str(home / 'config'), 'XDG_CACHE_HOME': str(home / 'cache'),
        'XDG_DATA_HOME': str(home / 'data'), 'XDG_STATE_HOME': str(home / 'state'),
        'WAYLAND_DISPLAY': 'live-parent', 'AQ_BACKENDS': 'wayland', 'HYPRLAND_NO_SD_VARS': '1',
        'DBUS_SESSION_BUS_ADDRESS': f'unix:path={runtime}/no-session-bus',
        'DBUS_SYSTEM_BUS_ADDRESS': f'unix:path={runtime}/no-system-bus',
        'LD_LIBRARY_PATH': '/usr/lib', '__EGL_VENDOR_LIBRARY_FILENAMES': gpu.VENDOR,
        'GBM_BACKENDS_PATH': '/usr/lib/gbm', 'LIBSEAT_BACKEND': 'noop',
        'SMOKE_RENDER_NODE': Path(gpu_info['render_node']).name,
        'SMOKE_NVIDIA_NODE': Path(gpu_info['nvidia_device']).name,
        'SMOKE_CARD': Path(gpu_info['card']).name, 'SMOKE_GPU_PCI': gpu_info['pci'],
        'SMOKE_HOST_RUNTIME': str(Path(LIVE_ENV['XDG_RUNTIME_DIR']).resolve()),
        'SMOKE_HOST_NET_NS': os.readlink('/proc/self/ns/net'),
    }
    devices = [Path(gpu_info['render_node']), Path(gpu_info['nvidia_device']),
               Path('/dev/nvidiactl'), Path('/dev/nvidia-modeset')]
    devices += [p for p in (Path('/dev/nvidia-uvm'),) if p.is_char_device()]
    argv = gpu.sandbox_argv(['/usr/bin/Hyprland', '-c', str(config)], out=out,
                            host_runtime=Path(LIVE_ENV['XDG_RUNTIME_DIR']).resolve(), devices=devices,
                            gpu=gpu_info, binds=[(live_socket, parent)],
                            inventory_name='namespace-private-hyprland.json')
    log = (out / 'private-hyprland.log').open('w')
    process = subprocess.Popen(argv, env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)

    def instance():
        text = subprocess.run(['hyprctl', 'instances', '-j'], env=env, capture_output=True,
                              text=True, timeout=5).stdout.strip()
        if process.poll() is not None:
            raise RuntimeError(f'private Hyprland exited: {process.returncode}; see {out}')
        for entry in json.loads(text) if text.startswith('[') else []:
            if entry['pid'] in descendants(process.pid):
                return entry['instance']
        return None

    signature = until(instance, 'private Hyprland instance')
    return process, env, signature


def place_window(process, live_monitor, live_workspace):
    """Move the private compositor's window to a dedicated live workspace, full screen."""
    owned = descendants(process.pid)
    window = until(lambda: next((c for c in json.loads(live_hc('-j', 'clients'))
                                 if c['pid'] in owned), None), 'private compositor window')
    selector = json.dumps('address:' + window['address'])
    live_dispatch(f'hl.dsp.focus({{monitor="{live_monitor}"}})')
    live_dispatch(f'hl.dsp.focus({{workspace="{live_workspace}"}})')
    live_dispatch(f'hl.dsp.window.move({{workspace="{live_workspace}",follow=false,window={selector}}})')
    live_dispatch(f'hl.dsp.window.fullscreen({{mode="fullscreen",action="set",window={selector}}})')
    time.sleep(1.5)
    return next(c for c in json.loads(live_hc('-j', 'clients')) if c['address'] == window['address'])


def run_probes(args, out, session):
    os.environ.update(session['private_env'])
    primary, = json.loads(live.hc('-j', 'monitors'))
    args.monitor = primary['name']
    args.workspaces = (1, 2)
    secondary = 'PRESENTATION-HEADLESS' if args.cross_monitor else None
    args.cross_monitor = secondary
    if secondary and live.hc('output', 'create', 'headless', secondary).strip() != 'ok':
        raise RuntimeError('the private compositor could not create a headless output')
    try:
        if secondary:
            x = primary['x'] + round(primary['width'] / primary['scale'])
            live.hc('eval', f'hl.monitor({{output="{secondary}",mode="1600x900@60",'
                     f'position="{x}x0",scale=1}})')
            until(lambda: any(m['name'] == secondary and m['x'] == x and m['width'] == 1600
                              for m in json.loads(live.hc('-j', 'monitors'))), 'private secondary output')
            args.workspaces = (primary['activeWorkspace']['id'],)
        (out / 'provenance.json').write_text(json.dumps({
            **session, 'private_monitors': json.loads(live.hc('-j', 'monitors')),
            'plugin': str(args.plugin.resolve()),
            'native_plugin': str(args.native_plugin.resolve()) if args.native_plugin else None,
        }, indent=1))
        order = ['package'] if not args.native_plugin else ['native-a', 'package', 'native-b']
        for phase in order:
            live.run(args.native_plugin if phase.startswith('native') else args.plugin, phase, args, out)
    finally:
        if secondary and live.hc('output', 'remove', secondary).strip() != 'ok':
            raise RuntimeError('the private compositor could not remove its headless output')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plugin', type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--serve', action='store_true', help='keep one private compositor open until Ctrl-C')
    mode.add_argument('--reuse', type=Path, metavar='SESSION', help='attach to a running session.json')
    parser.add_argument('--native-plugin', type=Path)
    parser.add_argument('--live-monitor', default='DP-9')
    parser.add_argument('--live-workspace', type=int, default=59)
    parser.add_argument('--private-lib', type=Path, default=Path('/usr/lib'))
    parser.add_argument('--pci', default=gpu.DEFAULT_PCI)
    parser.add_argument('--turns', type=int, default=8)
    parser.add_argument('--repeats', type=int, default=3)
    parser.add_argument('--window-only', action='store_true')
    parser.add_argument('--styles', nargs='+', choices=live.WINDOW_STYLES)
    parser.add_argument('--cross-monitor', action='store_true',
                        help='add a private headless destination for window Move')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    if args.cross_monitor and not args.window_only:
        parser.error('--cross-monitor requires --window-only')
    if not args.serve and args.plugin is None:
        parser.error('--plugin is required unless serving a session')
    out = args.out.resolve()
    if args.reuse:
        with args.reuse.open() as receipt:
            fcntl.flock(receipt, fcntl.LOCK_EX | fcntl.LOCK_NB)
            session = json.load(receipt)
            host = next((c for c in json.loads(live_hc('-j', 'clients'))
                         if c['address'] == session['host_address'] and c['pid'] == session['host_pid']), None)
            monitor = next((m for m in json.loads(live_hc('-j', 'monitors'))
                            if m['name'] == args.live_monitor), None)
            if (session['live_monitor'] != args.live_monitor or monitor is None or host is None or
                    host['monitor'] != monitor['id'] or host['fullscreen'] != 2 or
                    monitor['activeWorkspace']['id'] != session['live_workspace']):
                raise SystemExit('show the running private compositor on the selected monitor before reusing it')
            out.mkdir(parents=True, exist_ok=False)
            run_probes(args, out, session)
        return
    out.mkdir(parents=True, exist_ok=False)
    gpu_info = gpu.inventory(args.private_lib.resolve(strict=True), args.pci)
    live_socket = Path(LIVE_ENV['XDG_RUNTIME_DIR']) / LIVE_ENV['WAYLAND_DISPLAY']
    view = json.loads(live_hc('-j', 'monitors'))
    host_monitor = next((m for m in view if m['name'] == args.live_monitor), None)
    if host_monitor is None:
        raise SystemExit(f'unknown live monitor: {args.live_monitor}')
    original_focus = next(m['name'] for m in view if m['focused'])
    if any(w['id'] == args.live_workspace for w in json.loads(live_hc('-j', 'workspaces'))):
        raise SystemExit('the dedicated live workspace already exists')
    with tempfile.TemporaryDirectory(prefix='nd-', dir='/tmp') as temp:
        process, env, signature = start_private(Path(temp), out, gpu_info, live_socket)
        try:
            host = place_window(process, args.live_monitor, args.live_workspace)
            if host['monitor'] != host_monitor['id'] or host['fullscreen'] != 2:
                raise RuntimeError('the private compositor did not fullscreen on the selected output')
            session = {
                'live_monitor': args.live_monitor, 'live_workspace': args.live_workspace,
                'host_window': {key: host[key] for key in ('at', 'size', 'fullscreen', 'monitor')},
                'host_address': host['address'], 'host_pid': host['pid'], 'gpu': gpu_info,
                'private_env': {'XDG_RUNTIME_DIR': env['XDG_RUNTIME_DIR'],
                                'HYPRLAND_INSTANCE_SIGNATURE': signature},
            }
            if args.serve:
                def stop(_signal, _frame):
                    raise KeyboardInterrupt

                signal.signal(signal.SIGTERM, stop)
                session['launcher_pid'] = os.getpid()
                if original_focus != args.live_monitor:
                    live_dispatch(f'hl.dsp.focus({{monitor="{original_focus}"}})')
                receipt = out / 'session.json'
                receipt.write_text(json.dumps(session, indent=1))
                print(receipt, flush=True)
                try:
                    process.wait()
                except KeyboardInterrupt:
                    pass
            else:
                run_probes(args, out, session)
        finally:
            os.environ.update(XDG_RUNTIME_DIR=LIVE_ENV['XDG_RUNTIME_DIR'],
                              HYPRLAND_INSTANCE_SIGNATURE=LIVE_ENV['HYPRLAND_INSTANCE_SIGNATURE'])
            current = json.loads(live_hc('-j', 'monitors'))
            focused = next(m['name'] for m in current if m['focused'])
            showing_test = any(m['name'] == args.live_monitor and
                               m['activeWorkspace']['id'] == args.live_workspace for m in current)
            process.terminate()
            try:
                process.wait(10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            if showing_test:
                workspace = host_monitor['activeWorkspace']['id']
                live_dispatch(f'hl.dsp.focus({{monitor="{args.live_monitor}"}})')
                live_dispatch(f'hl.dsp.focus({{workspace="{workspace}"}})')
            if showing_test or focused == args.live_monitor:
                restore_focus = original_focus if focused == args.live_monitor else focused
                live_dispatch(f'hl.dsp.focus({{monitor="{restore_focus}"}})')


if __name__ == '__main__':
    main()
