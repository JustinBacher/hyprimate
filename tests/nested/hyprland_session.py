"""Hyprland instance discovery and private IPC for nested-session harnesses."""
import json
from pathlib import Path
import subprocess
import time


def _safe_component(value):
    """True only for one non-empty path component (never '', '.', or '..')."""
    return (isinstance(value, str) and bool(value) and value not in ('.', '..')
            and Path(value).name == value)


def wait_for_private_process(predicate, process, detail, timeout=10.0, *, interval=0.05):
    """Return the first ready result; never probe after the child has exited."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status = process.poll()
        if status is not None:
            raise RuntimeError((detail, 'private process exited', status))
        value = predicate()
        if value:
            return value
        time.sleep(interval)
    raise RuntimeError((detail, 'timed out'))


def wayland_output_ready(env, *, runner=None, timeout=2):
    """Probe the private parent's registry once; a slow reply is not ready."""
    try:
        result = (runner or subprocess.run)(['wayland-info'], env=env, text=True,
                                            capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return False
    return result.returncode == 0 and 'wl_output' in result.stdout


def find_owned_instance(runtime, env, owns_instance, *, hyprctl='hyprctl',
                        parent_socket=None, require_success=False, runner=None, timeout=5):
    """Probe once; return the owned instance only when both private sockets exist.

    A timed-out or malformed probe reads as "not ready yet" (None) so polling
    callers retry it instead of crashing; a dead compositor is still reported
    by the caller's own wait loop.
    """
    try:
        query = (runner or subprocess.run)([hyprctl, 'instances', '-j'], env=env,
                                           capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return None
    if (require_success and query.returncode != 0) or not query.stdout.lstrip().startswith('['):
        return None
    try:
        entries = json.loads(query.stdout)
    except ValueError:
        return None

    for entry in entries:
        if not isinstance(entry, dict):
            continue
        pid, sig, sock = entry.get('pid'), entry.get('instance'), entry.get('wl_socket')
        if (not isinstance(pid, int) or not owns_instance(pid) or not _safe_component(sig)
                or not _safe_component(sock) or sock == parent_socket):
            continue
        wayland_socket = runtime / sock
        ipc_socket = runtime / 'hypr' / sig / '.socket.sock'
        if wayland_socket.is_socket() and ipc_socket.is_socket():
            root = runtime.resolve()
            if wayland_socket.resolve().is_relative_to(root) and ipc_socket.resolve().is_relative_to(root):
                return entry
    return None


def run_hyprctl(env, signature, *args, timeout=10, process=None, runner=None,
                check=False, require_success=False, ok_commands=()):
    """Run one private ``hyprctl -i <signature>`` command and return stripped stdout.

    The signature is validated before anything is invoked: an empty or unsafe
    signature must never reach hyprctl, where it could fall back to the host
    desktop instance. ``process`` (the private compositor) is polled first so
    a dead child fails as such instead of as an IPC error. Error handling
    stays per-caller: ``check=True`` keeps subprocess strictness
    (CalledProcessError), ``require_success=True`` keeps the raw-result
    RuntimeError, and commands in ``ok_commands`` must reply exactly 'ok'.
    Runner timeouts propagate as subprocess.TimeoutExpired, as before.
    """
    if not _safe_component(signature):
        raise ValueError(f'unsafe private Hyprland instance signature: {signature!r}')
    if not args:
        raise ValueError('private hyprctl command is required')
    if process is not None and process.poll() is not None:
        raise RuntimeError('private compositor exited')
    result = (runner or subprocess.run)(
        ['hyprctl', '-i', signature, *args], env=env, text=True,
        capture_output=True, timeout=timeout, check=check)
    reply = result.stdout.strip()
    if require_success and result.returncode:
        raise RuntimeError((args, reply, result.stderr))
    if args[0] in ok_commands and reply != 'ok':
        raise RuntimeError((args, reply, result.stderr))
    return reply
