"""Shared DRM guest session helpers for private vkms nested-compositor runners."""

from pathlib import Path
import compute_evidence as evidence


class GuestDrmSession(evidence.DrmSession):
    """Run Hyprland directly inside a private vkms VM without bubblewrap.

    The VM has its own devtmpfs and no host input devices or compositor sockets,
    so direct execution preserves Hyprland's peer credentials.
    """

    def wrap_argv(self, argv):
        return argv


def install_guest_drm_session(session_cls=GuestDrmSession):
    """Install the guest DRM session class on compute_evidence."""
    evidence.DrmSession = session_cls
    return session_cls


def require_no_input_devices(dev_input=Path('/dev/input')):
    """Fail if the private vkms guest unexpectedly exposes host input devices."""
    if any(Path(dev_input).glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
