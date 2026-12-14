"""Hyprland instance discovery for private nested-session harnesses."""
import json
from pathlib import Path
import subprocess


def find_owned_instance(runtime, env, owns_instance, *, hyprctl='hyprctl',
                        parent_socket=None, require_success=False):
    """Probe once; return the owned instance only when both private sockets exist."""
    query = subprocess.run([hyprctl, 'instances', '-j'], env=env, capture_output=True,
                           text=True, timeout=5)
    if (require_success and query.returncode != 0) or not query.stdout.lstrip().startswith('['):
        return None

    for entry in json.loads(query.stdout):
        sig, sock = entry['instance'], entry['wl_socket']
        if (not owns_instance(entry['pid']) or sig in ('', '.', '..') or sock in ('', '.', '..')
                or Path(sig).name != sig or Path(sock).name != sock or sock == parent_socket):
            continue
        wayland_socket = runtime / sock
        ipc_socket = runtime / 'hypr' / sig / '.socket.sock'
        if wayland_socket.is_socket() and ipc_socket.is_socket():
            root = runtime.resolve()
            if wayland_socket.resolve().is_relative_to(root) and ipc_socket.resolve().is_relative_to(root):
                return entry
    return None
