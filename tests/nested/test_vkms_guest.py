"""Unit tests for shared vkms guest harness helpers."""

import pytest

import compute_evidence as evidence
import vkms_guest


def test_guest_drm_session_wrap_argv_is_identity():
    session = object.__new__(vkms_guest.GuestDrmSession)
    argv = ['Hyprland', '-c', '/tmp/config.lua']
    assert session.wrap_argv(argv) is argv


def test_install_guest_drm_session_sets_and_returns_class(monkeypatch):
    sentinel = object()
    monkeypatch.setattr(evidence, 'DrmSession', sentinel)

    class CustomGuest(vkms_guest.GuestDrmSession):
        pass

    assert vkms_guest.install_guest_drm_session() is vkms_guest.GuestDrmSession
    assert evidence.DrmSession is vkms_guest.GuestDrmSession
    assert vkms_guest.install_guest_drm_session(CustomGuest) is CustomGuest
    assert evidence.DrmSession is CustomGuest


def test_require_no_input_devices_accepts_empty_and_rejects_event_nodes(tmp_path):
    vkms_guest.require_no_input_devices(tmp_path)
    (tmp_path / 'mice').write_text('')
    vkms_guest.require_no_input_devices(tmp_path)
    (tmp_path / 'event0').write_text('')
    with pytest.raises(RuntimeError, match='input devices'):
        vkms_guest.require_no_input_devices(tmp_path)
