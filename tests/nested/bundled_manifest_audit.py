#!/usr/bin/env python3
"""Composable exact-path manifest-open audit for a nested Hyprland child.

Builds a disposable LD_PRELOAD shim (sibling C source under
``fixtures/bundled-manifest-audit/``) into the caller's scratch workdir
and returns the environment that puts it in front of the compositor
child, plus a counter closure over its log. Nothing is read or written
outside ``workdir`` except executing ``cc`` and reading the sibling C
source; the shim itself logs only to ``workdir``.

The shim self-gates on ``/proc/self/exe`` basename ``Hyprland``, so
fixture guests inheriting the environment record nothing. It
interposes only ``fopen``/``fopen64``: ``shader::load_package`` reads
manifests via ``std::ifstream``, which libstdc++ reaches through
``fopen`` (``fopen64`` is a weak alias at the same address), and earlier
audit logs identified exactly those entry points. Paths are absolute
canonical paths supplied by the caller (e.g. from a resolver) and are
matched by exact string comparison; no relative/dirfd resolution is
attempted, and the caller's ``errno`` is preserved around logging.
Completed opens and failed attempts on an exact path count alike.

Usage::

    child_env, count_opens = manifest_open_audit(workdir, [manifest])
    before = count_opens()
    ...  # session_run(..., child_env=child_env)
    opened = count_opens() - before

``count_opens()`` re-reads the log on every call and returns the
cumulative attempt count across all configured paths (0 before the
compositor writes anything); ``count_opens(path)`` returns the
cumulative count for one configured exact path. Positive controls are
the caller's job: a baseline mapping and a forced reload must each
advance the count before a zero delta elsewhere means anything.
"""

import shutil
import subprocess as sp
from pathlib import Path

__all__ = ['manifest_open_audit', 'AuditPreparationError']

# The C shim stores at most this many exact paths (audit_paths[8]).
MAX_PATHS = 8
_SOURCE = Path(__file__).resolve().parent / 'fixtures' / 'bundled-manifest-audit' / 'manifest_open_audit.c'


class AuditPreparationError(RuntimeError):
    """Shim preparation failed (no compiler, bad paths, build failure).

    Distinct from a runtime fault: raised before any compositor runs.
    """


def _exact_paths(paths):
    exact = []
    for path in paths:
        text = str(path)
        if not Path(text).is_absolute():
            raise AuditPreparationError(f'audit path must be absolute: {text!r}')
        if ':' in text or '\n' in text:
            raise AuditPreparationError(f'audit path contains a shim separator: {text!r}')
        if text not in exact:
            exact.append(text)
    if not exact:
        raise AuditPreparationError('at least one exact audit path is required')
    if len(exact) > MAX_PATHS:
        raise AuditPreparationError(
            f'at most {MAX_PATHS} exact audit paths supported, got {len(exact)}')
    return exact


def manifest_open_audit(workdir, paths):
    """Build the audit shim in ``workdir``; return ``(child_env, count_opens)``.

    ``child_env`` is a plain ``dict[str, str]`` suitable for merging
    into a nested session's ``child_env``. ``count_opens`` is the
    cumulative counter closure described in the module docstring.
    """
    exact = _exact_paths(paths)
    workdir = Path(workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    cc = shutil.which('cc')
    if not cc:
        raise AuditPreparationError('cc not found; open-audit shim cannot be built')
    if not _SOURCE.is_file():
        raise AuditPreparationError(f'audit shim source missing: {_SOURCE}')
    shim = workdir / 'manifest_open_audit.so'
    log = workdir / 'manifest-open-audit.log'
    command = [cc, '-O2', '-fPIC', '-shared', '-o', str(shim), str(_SOURCE),
               '-ldl', '-lpthread']
    proc = sp.run(command, capture_output=True, text=True)
    if proc.returncode != 0:
        raise AuditPreparationError(
            f'open-audit shim build failed: {command} :: {proc.stderr.strip()}')
    env_paths = frozenset(exact)

    def count_opens(path=None):
        if path is not None and str(path) not in env_paths:
            raise ValueError(f'path not configured for audit: {path!r}')
        if not log.is_file():
            return 0
        total = 0
        for line in log.read_text(errors='replace').splitlines():
            parts = line.split('\t')
            if len(parts) != 3 or parts[0] not in env_paths:
                continue
            if path is None or parts[0] == str(path):
                total += 1
        return total

    child_env = {
        'LD_PRELOAD': str(shim),
        'HYPRIMATE_MANIFEST_AUDIT_LOG': str(log),
        'HYPRIMATE_MANIFEST_AUDIT_PATHS': ':'.join(exact),
        'HYPRIMATE_MANIFEST_AUDIT_EXE': 'Hyprland',
    }
    return child_env, count_opens
