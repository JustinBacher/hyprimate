import json
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import pytest

import compute_evidence as evidence
import construction_evidence as construction


def session_with_rolling(tmp_path, after):
    session = object.__new__(evidence.Session)
    session.out = tmp_path
    session.instance_log = tmp_path / 'instance.log'
    session.instance_log.write_text('compositor started\n')
    session.plugin = Path('/private/hyprimate.so')
    session.signature = 'private-instance'
    session.plugin_loaded = True
    session.unload_requested = False
    session.unload_before_log = ''
    session.unload_rolling_receipt = False
    session.expect_compute = False
    session.hypr = SimpleNamespace(poll=lambda: None)
    rolling = iter(('compositor started', after))
    session.hc = lambda *args: next(rolling) if args == ('rollinglog',) else 'ok'
    return session


def test_unload_ack_without_authoritative_receipt_fails(tmp_path):
    session = session_with_rolling(tmp_path, 'hyprimate: shutdown complete')
    with mock.patch.object(construction.Session, 'cleanup'):
        with pytest.raises(RuntimeError, match='neither instance log nor rolling log'):
            session.cleanup()


def test_unload_receipt_from_own_rolling_log_is_recorded(tmp_path):
    session = session_with_rolling(tmp_path, '[PluginSystem] Plugin hyprimate unloaded.')
    with mock.patch.object(construction.Session, 'cleanup'):
        session.cleanup()
    receipt = json.loads((tmp_path / 'unload-receipt.json').read_text())
    assert receipt == {'source': 'rollinglog', 'instance': 'private-instance'}
    assert 'Plugin hyprimate unloaded.' in (tmp_path / 'unload-rollinglog.txt').read_text()