#!/usr/bin/env python3
"""Release smoke for an installed, diagnostics-disabled hyprimate copy.

Runs one private KWin/Hyprland session (via compute_evidence.session_run)
against the plugin and bundled shader directory handed in on the command
line. No effect path is ever configured: the configure baseline only picks
the window style (liquid, or burn when no liquid package is bundled), so
the package that draws is wherever the installed plugin's built-in bundled
directory resolves. That resolution is proven at runtime, not inferred
from the binary: an LD_PRELOAD fopen audit (bundled_manifest_audit)
counts the compositor's opens of the exact passed manifest, and both the
initial configure/first cycle and the post-reload second phase must
advance that count. Every file of the selected package is also hashed
before the session starts.

Per window cycle: open and close are profiled, the shader style must draw
real frames while the built-in native style draws none, sampled frames
must visibly differ from the background, and the settled frame after Close
must erase exactly to the pre-window background. Between the two cycles
the plugin is explicitly unloaded and reloaded; the plugin list must drop
and regain hyprimate, the same configure baseline is re-applied, and a
second new window must draw and erase the same way.

Artifacts in OUT: result.json, per-phase *-profile.json files, PNG
snapshots, manifest-audit/ (copied audit shim log), and the session's
private-hyprland.log. No log receipts are asserted. Finishes in roughly
10-20 s.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import sys
import tempfile
import time

from PIL import ImageChops

import compute_evidence as evidence
from bundled_manifest_audit import AuditPreparationError, manifest_open_audit
from cube_package_evidence import configure, difference


# Known bundled packages, in preference order: (style name, package dir).
CANDIDATES = (('liquid', 'wasm-liquid'), ('burn', 'wasm-burn'))
EVENTS = ('open', 'close', 'move', 'resize')
OPEN_SETTLE_S = 1.6
CLOSE_SETTLE_S = 1.9
MIN_SHADER_FRAMES = 8


def sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def frames(report, style):
    return sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
               if row.get('domain') == 'window' and row.get('style') == style)


def bundled_shaders_dir(bundled_dir):
    """--bundled-dir is the installed shaders directory itself."""
    if any((bundled_dir / package / 'effect.json').is_file()
           for _, package in CANDIDATES):
        return bundled_dir
    raise RuntimeError(('no known bundled package (wasm-liquid/wasm-burn) '
                        'in bundled dir', str(bundled_dir)))


def select_package(bundled_dir):
    shaders_dir = bundled_shaders_dir(bundled_dir)
    for style, package in CANDIDATES:
        folder = shaders_dir / package
        manifest_path = folder / 'effect.json'
        if not manifest_path.is_file():
            continue
        manifest = json.loads(manifest_path.read_text())
        lifecycle = manifest.get('window_lifecycle') or {}
        if (manifest.get('version') != 2 or lifecycle.get('version') != 1
                or not {'open', 'close'}.issubset(set(manifest.get('events') or []))):
            raise RuntimeError(('bundled manifest is not a known v2 window '
                                'package', style, str(manifest_path)))
        wasm_rel = (manifest.get('wasm') or {}).get('path')
        wasm_path = folder / wasm_rel if wasm_rel else None
        if wasm_path is None or not wasm_path.is_file():
            raise RuntimeError(('bundled manifest wasm artifact missing',
                                style, str(wasm_path)))
        artifacts = {entry.name: sha256(entry)
                     for entry in sorted(folder.iterdir()) if entry.is_file()}
        return {
            'style': style,
            'package': package,
            'shaders_dir': str(shaders_dir),
            'manifest_path': str(manifest_path),
            'manifest_sha256': artifacts[manifest_path.name],
            'wasm_path': str(wasm_path),
            'wasm_sha256': artifacts[wasm_path.name],
            'artifacts_sha256': artifacts,
            'events': manifest['events'],
            'window_lifecycle': lifecycle,
        }
    raise RuntimeError(('no known bundled package in', str(shaders_dir)))


def configure_baseline(session, style):
    """Style-only baseline: no effect path, backend or duration is set."""
    configure(session, 'workspace={enabled=false},window={enabled=true,style=' +
              json.dumps(style) + ',movement={enabled=true},open={enabled=true},'
              'close={enabled=true}}')
    baseline = {'style': style, 'effects': {}, 'enabled': {}}
    selected = json.loads(session.hc('-j', 'getoption',
                                      'plugin:hyprimate:window:style'))
    if selected.get('str') != style:
        raise RuntimeError(('window style did not stick', style, selected))
    for event in EVENTS:
        value = json.loads(session.hc(
            '-j', 'getoption', f'plugin:hyprimate:window:{event}:effect'))
        if value.get('str', '') != '':
            raise RuntimeError(('automatic route requires an unset effect path',
                                event, value))
        baseline['effects'][event] = value.get('str', '')
    enabled_options = {
        'window': 'plugin:hyprimate:window:enabled',
        'open': 'plugin:hyprimate:window:open:enabled',
        'close': 'plugin:hyprimate:window:close:enabled',
    }
    for key, option in enabled_options.items():
        value = json.loads(session.hc('-j', 'getoption', option))
        if value.get('bool') is not True:
            raise RuntimeError(('baseline enable did not stick', option, value))
        baseline['enabled'][key] = True
    time.sleep(.35)
    return baseline


def settled_background(session, label):
    # Plugin load and reload can both redraw the native scene after configuration.
    time.sleep(1.2)
    session.hc('dismissnotify', '-1')
    name = f'{label}-background'
    deadline = time.monotonic() + 5
    previous = session.snap(name)
    stable_since = time.monotonic()
    while time.monotonic() < deadline:
        time.sleep(.15)
        # snap returns RGB and overwrites the same evidence file on each sample.
        shot = session.snap(name)
        now = time.monotonic()
        if shot.size != previous.size or ImageChops.difference(shot, previous).getbbox():
            stable_since = now
        elif now - stable_since >= .4:
            return shot
        previous = shot
    raise RuntimeError((label, 'background did not settle before opening the window'))


def plugin_names(session):
    entries = json.loads(session.hc('-j', 'plugin', 'list'))
    return [str(entry.get('name', '')).lower() for entry in entries]


def require_only_hyprimate(names, phase):
    if names != ['hyprimate']:
        raise RuntimeError(('plugin list must contain only hyprimate', phase, names))


def require_manifest_opens(count_opens, manifest, before, label):
    after = count_opens(manifest)
    delta = after - before
    if delta <= 0:
        raise RuntimeError((label, 'selected bundled manifest was never '
                            'opened by the compositor; automatic resolution '
                            'did not reach the passed package',
                            manifest, before, after))
    return {'manifest': manifest, 'before': before, 'after': after,
            'delta': delta}


def require_tiled(session, ident):
    # The fixture helper opens floated windows; the package Open is only
    # admitted on a tiled window, so pin this exact fixture tiled first.
    code = ('hl.window_rule({name=' + json.dumps('release-smoke-' + ident) +
            ',match={title=' + json.dumps('^PaperEvidence-' + ident + '$') +
            '},float=false})')
    session.hc('eval', code)


def profiled(session, label, action, settle, background):
    start = time.monotonic()
    session.hc('hyprimate:profile', 'start')
    action()
    samples = []
    for index, offset in enumerate((.18, .42)):
        time.sleep(max(0, start + offset - time.monotonic()))
        image = session.snap(f'{label}-{index:02d}')
        samples.append({
            'at_s': time.monotonic() - start,
            'background_difference': difference(image, background),
            'difference_bbox': ImageChops.difference(
                image.convert('RGB'), background.convert('RGB')).getbbox(),
        })
    time.sleep(max(0, start + settle - time.monotonic()))
    report = json.loads(session.hc('hyprimate:profile', 'stop'))
    profile_name = f'{label}-profile.json'
    evidence.save(session.out / profile_name, report)
    return {'counts': {name: frames(report, name)
                       for name in ('shader', 'liquid', 'burn')},
            'samples': samples, 'profile': profile_name}


def require_package_draw(label, phase, result, native_style):
    counts = result['counts']
    visible = any(sample['difference_bbox'] is not None
                  and sample['background_difference'] > 0
                  for sample in result['samples'])
    if (counts['shader'] < MIN_SHADER_FRAMES or counts[native_style] != 0
            or not visible):
        raise RuntimeError((label, phase, 'expected positive shader frames, '
                            'no native style frames and a visible sampled '
                            'difference from the background',
                            counts, visible, result['samples']))


def require_erased(session, label, ident, background):
    deadline = time.monotonic() + 8
    while session.lookup(ident) and time.monotonic() < deadline:
        time.sleep(.1)
    if session.lookup(ident):
        raise RuntimeError((label, 'window did not disappear', ident))
    deadline = time.monotonic() + 10
    while True:
        shot = session.snap(f'{label}-erased')
        bbox = ImageChops.difference(shot.convert('RGB'),
                                     background.convert('RGB')).getbbox()
        if bbox is None:
            return {'image': f'{label}-erased.png', 'bbox': None}
        if time.monotonic() >= deadline:
            raise RuntimeError((label, 'close did not exactly erase to the '
                                'background', bbox))
        time.sleep(.4)


def window_cycle(session, package, label, ident, background):
    style = package['style']
    require_tiled(session, ident)
    opened = profiled(session, f'{label}-open',
                      lambda: session.open(ident), OPEN_SETTLE_S, background)
    require_package_draw(label, 'open', opened, style)
    client = session.lookup(ident)
    if not client:
        raise RuntimeError((label, 'window did not open', ident))
    if client.get('floating') is not False:
        raise RuntimeError((label, 'fixture window is not tiled; package '
                            'Open was not admitted', client))
    closed = profiled(session, f'{label}-close',
                      lambda: session.send('close', ident),
                      CLOSE_SETTLE_S, background)
    require_package_draw(label, 'close', closed, style)
    erase = require_erased(session, label, ident, background)
    return {'ident': ident, 'tiled': True, 'open': opened, 'close': closed,
            'erase': erase,
            'geometry': {'at': client['at'], 'size': client['size']}}


def run_smoke(session, package, count_opens):
    manifest = package['manifest_path']
    lists = {'initial': plugin_names(session)}
    require_only_hyprimate(lists['initial'], 'initial')
    baseline = configure_baseline(session, package['style'])
    background = settled_background(session, 'first')
    first = window_cycle(session, package, 'first', 'release-smoke-first',
                         background)
    opens_first = require_manifest_opens(
        count_opens, manifest, 0, 'first cycle')

    opens_before_second = count_opens(manifest)
    session.unload_plugin()
    lists['after_unload'] = plugin_names(session)
    if 'hyprimate' in lists['after_unload']:
        raise RuntimeError(('plugin still listed after unload',
                            lists['after_unload']))
    load_status = session.hc('plugin', 'load', str(session.plugin))
    if load_status != 'ok':
        raise RuntimeError(('plugin reload did not succeed', load_status))
    session.plugin_loaded = True
    lists['after_reload'] = plugin_names(session)
    require_only_hyprimate(lists['after_reload'], 'after reload')

    # Same baseline as the first cycle, re-applied on the reloaded plugin:
    # a fresh window must draw through the installed automatic package
    # again, not merely find the compositor's monitors alive.
    baseline_after = configure_baseline(session, package['style'])
    if baseline_after != baseline:
        raise RuntimeError(('baseline changed across reload',
                            baseline, baseline_after))
    background_after = settled_background(session, 'second')
    second = window_cycle(session, package, 'second', 'release-smoke-second',
                          background_after)
    opens_second = require_manifest_opens(
        count_opens, manifest, opens_before_second, 'second cycle')
    return {'baseline': baseline, 'baseline_after_reload': baseline_after,
            'plugin_lists': lists,
            'manifest_opens': {'first': opens_first, 'second': opens_second},
            'cycles': {'first': first, 'second': second}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', required=True, type=Path,
                        help='installed hyprimate.so (diagnostics-disabled copy)')
    parser.add_argument('--render-node', required=True, type=Path,
                        help='DRM render node for the private nested session')
    parser.add_argument('--bundled-dir', required=True, type=Path,
                        help='installed bundled shaders directory')
    parser.add_argument('--runtime-root', type=Path,
                        help='absolute existing directory for private compositor '
                             'sockets (default: HYPRIMATE_EVIDENCE_RUNTIME_ROOT or /tmp)')
    args = parser.parse_args()

    plugin = args.plugin.resolve(strict=True)
    bundled_dir = args.bundled_dir.resolve(strict=True)
    if not plugin.is_file() or not bundled_dir.is_dir():
        parser.error('expected an installed plugin file and a bundled shaders directory')
    node = evidence.resolve_render_node(args.render_node)
    output = args.output.resolve()
    try:
        package = select_package(bundled_dir)
        output.parent.mkdir(parents=True, exist_ok=True)
        audit_work = Path(tempfile.mkdtemp(prefix=f'.{output.name}.audit-',
                                           dir=str(output.parent)))
        try:
            audit_env, count_opens = manifest_open_audit(
                audit_work, [package['manifest_path']])
        except AuditPreparationError:
            shutil.rmtree(audit_work, ignore_errors=True)
            raise
    except (OSError, ValueError, KeyError, TypeError,
            AuditPreparationError) as error:
        parser.error(str(error))

    copied = []
    try:
        result = evidence.session_run(
            output, plugin, node, 'native',
            lambda session: run_smoke(session, package, count_opens),
            compute=False, runtime_root=args.runtime_root, child_env=audit_env)
    finally:
        if output.is_dir():
            dest = output / 'manifest-audit'
            for src in sorted(audit_work.rglob('*')):
                if src.is_file():
                    target = dest / src.relative_to(audit_work)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(src, target)
                    copied.append(str(target.relative_to(output)))
        shutil.rmtree(audit_work, ignore_errors=True)
    result['invocation'] = sys.argv
    result['plugin'] = str(plugin)
    result['plugin_sha256'] = sha256(plugin)
    result['bundled'] = package
    result['render_node'] = str(node)
    result['manifest_audit_files'] = copied
    result['png_sha256'] = {entry.name: sha256(entry)
                             for entry in sorted(output.glob('*.png'))}
    evidence.save(output / 'result.json', result)
    print(f'release installed smoke written to {output}')


if __name__ == '__main__':
    main()
