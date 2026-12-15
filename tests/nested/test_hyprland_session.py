import json
import socket
import subprocess
from types import SimpleNamespace

import pytest

from hyprland_session import find_owned_instance, run_hyprctl, wait_for_private_process, wayland_output_ready


def _socket(path):
    path.parent.mkdir(parents=True, exist_ok=True)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.bind(str(path))
    return sock


def _result(stdout, returncode=0, stderr=''):
    return SimpleNamespace(returncode=returncode, stdout=stdout, stderr=stderr)


def _runner(entries, calls):
    def run(argv, **kwargs):
        calls.append((argv, kwargs))
        return _result(json.dumps(entries))
    return run


def test_output_probe_remains_pending_until_private_registry_is_ready():
    env = {'XDG_RUNTIME_DIR': '/private/runtime', 'WAYLAND_DISPLAY': 'private-parent'}
    replies = iter((subprocess.TimeoutExpired(['wayland-info'], 2), _result('wl_compositor'),
                    _result('wl_output', returncode=1), _result('wl_output')))

    def run(argv, **kwargs):
        assert argv == ['wayland-info']
        assert kwargs['env'] is env
        reply = next(replies)
        if isinstance(reply, subprocess.TimeoutExpired):
            raise reply
        return reply

    assert not wayland_output_ready(env, runner=run)
    assert not wayland_output_ready(env, runner=run)
    assert not wayland_output_ready(env, runner=run)
    assert wayland_output_ready(env, runner=run)


def test_find_owned_instance_skips_parent_unowned_and_incomplete(tmp_path):
    keep = [
        _socket(tmp_path / 'parent-sock'),
        _socket(tmp_path / 'hypr' / 'parent-sig' / '.socket.sock'),
        _socket(tmp_path / 'other-sock'),
        _socket(tmp_path / 'hypr' / 'other-sig' / '.socket.sock'),
        _socket(tmp_path / 'partial-sock'),
        _socket(tmp_path / 'owned-sock'),
        _socket(tmp_path / 'hypr' / 'owned-sig' / '.socket.sock'),
    ]
    owned = {'pid': 42, 'instance': 'owned-sig', 'wl_socket': 'owned-sock'}
    entries = [
        {'pid': 42, 'instance': 'parent-sig', 'wl_socket': 'parent-sock'},
        {'pid': 7, 'instance': 'other-sig', 'wl_socket': 'other-sock'},
        {'pid': 42, 'instance': 'partial-sig', 'wl_socket': 'partial-sock'},
        owned,
    ]
    calls = []
    found = find_owned_instance(tmp_path, {'XDG_RUNTIME_DIR': str(tmp_path)},
                                lambda pid: pid == 42, parent_socket='parent-sock',
                                runner=_runner(entries, calls))
    assert found == owned
    assert calls[0][0] == ['hyprctl', 'instances', '-j']
    for sock in keep:
        sock.close()


def test_find_owned_instance_rejects_unsafe_components(tmp_path):
    keep = [_socket(tmp_path / 'evil-sock'), _socket(tmp_path / 'x' / '.socket.sock')]
    entries = [{'pid': 42, 'instance': '../x', 'wl_socket': 'evil-sock'}]
    assert find_owned_instance(tmp_path, {}, lambda pid: pid == 42,
                               runner=_runner(entries, [])) is None
    entries = [{'pid': 42, 'instance': 'sig', 'wl_socket': 'sub/evil-sock'}]
    assert find_owned_instance(tmp_path, {}, lambda pid: pid == 42,
                               runner=_runner(entries, [])) is None
    for sock in keep:
        sock.close()


def test_find_owned_instance_malformed_and_timeout_are_not_ready(tmp_path):
    def malformed(argv, **kwargs):
        return _result('[{not json')
    assert find_owned_instance(tmp_path, {}, lambda pid: True, runner=malformed) is None

    def timed_out(argv, **kwargs):
        raise subprocess.TimeoutExpired(argv, kwargs.get('timeout'))
    assert find_owned_instance(tmp_path, {}, lambda pid: True, runner=timed_out) is None


def test_run_hyprctl_rejects_unsafe_signature_without_invoking():
    def forbidden(argv, **kwargs):
        raise AssertionError('runner must not be called')
    for signature in ('', '.', '..', '../host', 'a/b'):
        with pytest.raises(ValueError, match='unsafe private Hyprland instance signature'):
            run_hyprctl({}, signature, 'monitors', runner=forbidden)


def test_run_hyprctl_dead_process_fails_without_invoking():
    def forbidden(argv, **kwargs):
        raise AssertionError('runner must not be called')
    process = SimpleNamespace(poll=lambda: 1)
    with pytest.raises(RuntimeError, match='private compositor exited'):
        run_hyprctl({}, 'sig', 'monitors', process=process, runner=forbidden)


def test_run_hyprctl_ok_and_failure_replies_are_exact():
    calls = []

    def run(argv, **kwargs):
        calls.append(argv)
        return _result(' ok \n')
    assert run_hyprctl({'E': '1'}, 'sig', 'eval', 'x', runner=run,
                       ok_commands=('eval',)) == 'ok'
    assert calls == [['hyprctl', '-i', 'sig', 'eval', 'x']]

    def not_ok(argv, **kwargs):
        return _result('nope\n', stderr='bad')
    with pytest.raises(RuntimeError) as caught:
        run_hyprctl({}, 'sig', 'eval', 'x', runner=not_ok, ok_commands=('eval',))
    assert caught.value.args == ((('eval', 'x'), 'nope', 'bad'),)

    def failed(argv, **kwargs):
        return _result('out\n', returncode=3, stderr='err')
    with pytest.raises(RuntimeError) as caught:
        run_hyprctl({}, 'sig', 'monitors', runner=failed, require_success=True)
    assert caught.value.args == ((('monitors',), 'out', 'err'),)


def test_private_process_wait_retries_then_returns_ready_value(monkeypatch):
    monkeypatch.setattr('hyprland_session.time.monotonic', lambda: 0)
    monkeypatch.setattr('hyprland_session.time.sleep', lambda _: None)
    values = iter([None, 'ready'])
    process = SimpleNamespace(poll=lambda: None)
    assert wait_for_private_process(lambda: next(values), process, 'boot') == 'ready'


def test_private_process_wait_does_not_probe_an_exited_process():
    process = SimpleNamespace(poll=lambda: 37)
    with pytest.raises(RuntimeError, match='private process exited.*37'):
        wait_for_private_process(lambda: pytest.fail('probed after exit'), process, 'boot')


def test_private_process_wait_stops_at_deadline(monkeypatch):
    times = iter([0, 0, 2])
    monkeypatch.setattr('hyprland_session.time.monotonic', lambda: next(times))
    monkeypatch.setattr('hyprland_session.time.sleep', lambda _: None)
    values = iter([False])
    process = SimpleNamespace(poll=lambda: None)
    with pytest.raises(RuntimeError, match='boot.*timed out'):
        wait_for_private_process(lambda: next(values), process, 'boot', timeout=1)
