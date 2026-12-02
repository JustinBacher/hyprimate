#!/usr/bin/env python3
"""Run private guest-vkms Hyprimate presentation evidence.

The guest receives only a purpose-built read-only runtime snapshot over 9p;
no host DRM, home, compositor sockets, input devices or network are exported.
The default is a scripted smoke. For the preregistered Cube solid pairs use:

    flock -n /tmp/hyprimate-compute-timing.lock python tests/nested/private_vkms_hypr_evidence.py \\
        --plugin /path/to/pinned/hyprimate.so --cube-pairs --timeout 1050

Cube pairs use eight interleaved native/native controls and native/package
pairs, fresh compositors, two warmup and four measured workspace turns.
The timestamps are output-wide, not exact-image commits. Mesa software/vkms
is not the NVIDIA or physical-display retirement gate; host interference
is uncontrolled even when the cooperative timing lock is held.

Worker owner proof (private patched host and plugin built against its complete
matching headers, plus the worker fixture built with build.sh --worker):

    python tests/nested/private_vkms_hypr_evidence.py --worker-proof \\
        --hyprland /path/to/patched/Hyprland --hyprctl /path/to/matching/hyprctl \\
        --private-libs /path/to/matching/libs --plugin /path/to/patched/hyprimate.so \\
        --worker-package /path/to/worker-package/effect.json --timeout 600

The guest runs independent disabled, delayed-worker, owner-loss and revoked
cases. Missing capabilities or receipts fail the run; its software vkms
result is not physical-display, hardware, or production authorization proof.
"""
import ast
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import tempfile
import sysconfig

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def run(argv, **kwargs):
    return sp.run([str(x) for x in argv], check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plugin', type=Path, required=True, help='prebuilt Hyprimate plugin (read-only)')
    parser.add_argument('--modules', type=Path, default=Path('/usr/lib/modules') / os.uname().release)
    parser.add_argument('--timeout', type=int, default=120)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--cube-pairs', action='store_true',
                      help='run the preregistered solid Cube paired workload instead of smoke')
    mode.add_argument('--cube-preflight', action='store_true',
                      help='check one native and one package route without a comparison')
    mode.add_argument('--swarm', action='store_true', help='run the private Swarm capture workload')
    mode.add_argument('--swarm-case', choices=('open-075', 'close-075', 'open-150', 'close-150',
                                                'move-100', 'resize-100'),
                      help='run one Swarm case for staging diagnostics')
    mode.add_argument('--bubble', action='store_true',
                      help='run the Bubble package lifecycle witness in the private guest')
    mode.add_argument('--worker-proof', action='store_true',
                      help='run private patched delayed-owner worker proof and revocation on guest vkms')
    parser.add_argument('--hyprland', type=Path, help='private patched Hyprland executable')
    parser.add_argument('--hyprctl', type=Path, help='matching private hyprctl executable')
    parser.add_argument('--private-libs', type=Path, help='complete matching private runtime library directory')
    parser.add_argument('--worker-package', type=Path, help='built worker witness effect.json')
    parser.add_argument('--close-diagnostics', action='store_true',
                        help='enable existing synchronous close evidence in the Bubble guest')
    parser.add_argument('--swarm-package', type=Path, help='ordinary Swarm package effect.json')
    parser.add_argument('--bubble-package', type=Path, help='built Bubble package effect.json')
    args = parser.parse_args()
    cube = args.cube_pairs or args.cube_preflight
    swarm = args.swarm or args.swarm_case is not None
    if swarm and not args.swarm_package:
        parser.error('--swarm-package is required for Swarm workloads')
    if args.timeout <= 0:
        parser.error('--timeout must be positive')
    modules = args.modules.resolve(strict=True)
    kernel = (modules / 'vmlinuz').resolve(strict=True)
    plugin = args.plugin.resolve(strict=True)
    output = Path(tempfile.mkdtemp(prefix='hyprimate-hypr-vkms-vm-', dir='/var/tmp'))
    print(f'Private evidence directory: {output}', flush=True)
    stage, init = output / 'runtime', output / 'initramfs-root'
    stage.mkdir(mode=0o700)
    init.mkdir(mode=0o700)

    def copy(source, destination=None):
        source = Path(source)
        destination = stage / str(destination or source).lstrip('/')
        destination.parent.mkdir(parents=True, exist_ok=True)
        if not destination.exists():
            shutil.copy2(source.resolve(strict=True), destination)

    def executable(source, destination=None):
        copy(source, destination)
        deps = run(['ldd', source], capture_output=True, text=True).stdout
        if 'not found' in deps:
            raise RuntimeError(f'missing dependency for {source}: {deps}')
        for path in re.findall(r'(?<!\S)(/[^\s]+)\s+\(0x[0-9a-fA-F]+\)', deps):
            copy(path, '/usr/lib/' + Path(path).name if not path.startswith('/usr/') else None)

    for binary in ('Hyprland', 'hyprctl', 'weston-simple-shm', 'bash', 'cat', 'sleep', 'jq', 'awk', 'nm'):
        executable(Path('/usr/bin') / binary)
    executable(plugin, '/artifacts/hyprimate.so')
    for library in ('/usr/lib/libEGL_mesa.so.0', '/usr/lib/gbm/dri_gbm.so',
                    '/usr/lib/dri/kms_swrast_dri.so', '/usr/lib/dri/swrast_dri.so',
                    '/usr/lib/dri/vkms_dri.so', *map(str, Path('/usr/lib').glob('libgallium-*.so'))):
        executable(library)
    copy('/usr/lib64/ld-linux-x86-64.so.2', '/usr/lib/ld-linux-x86-64.so.2')
    copy('/usr/share/glvnd/egl_vendor.d/50_mesa.json')
    shutil.copytree('/usr/share/xkeyboard-config-2', stage / 'usr/share/X11/xkb')
    shutil.copytree(ROOT / 'examples/shaders/diffusion', stage / 'artifacts/diffusion')
    if cube:
        shutil.copytree(ROOT / 'examples/shaders/cube', stage / 'artifacts/cube')
        (stage / 'cube-mode').write_text('preflight\n' if args.cube_preflight else 'pairs\n')
    if swarm:
        package = args.swarm_package.resolve(strict=True)
        shutil.copytree(package.parent, stage / 'artifacts/swarm')
        (stage / 'swarm-mode').write_text((args.swarm_case or 'all') + '\n')
        copy(HERE / 'private_vkms_swarm_guest.py', '/private_vkms_swarm_guest.py')
        # Follow only imports between local evidence scripts; never export the checkout.
        pending = ['swarm_open_evidence', 'swarm_close_evidence', 'swarm_move_evidence',
                   'swarm_resize_evidence', 'paper_scene']
        seen = set()
        while pending:
            name = pending.pop()
            source = HERE / (name + '.py')
            if name in seen or not source.is_file():
                continue
            seen.add(name)
            copy(source, '/project/tests/nested/' + source.name)
            for node in ast.walk(ast.parse(source.read_text())):
                if isinstance(node, ast.Import):
                    pending.extend(alias.name.split('.')[0] for alias in node.names)
                elif isinstance(node, ast.ImportFrom) and node.module:
                    pending.append(node.module.split('.')[0])
        copy(HERE / 'hyprland.lua', '/project/tests/nested/hyprland.lua')
        for binary in ('python', 'grim'):
            executable(Path('/usr/bin') / binary)
        stdlib = Path(sysconfig.get_path('stdlib'))
        target = stage / str(stdlib).lstrip('/')
        shutil.copytree(stdlib, target, ignore=shutil.ignore_patterns(
            'site-packages', '__pycache__', 'test', 'tests', 'idlelib', 'tkinter', 'turtledemo',
            'ensurepip', 'venv'))
        site = stdlib / 'site-packages'
        for name in ('gi', 'cairo', 'PIL', 'numpy', 'numpy.libs'):
            if (site / name).exists():
                shutil.copytree(site / name, target / 'site-packages' / name,
                                ignore=shutil.ignore_patterns('__pycache__', 'tests', 'test'))
        for library in list(stdlib.joinpath('lib-dynload').glob('*.so')) + [
                p for name in ('gi', 'cairo', 'PIL', 'numpy', 'numpy.libs')
                if (site / name).exists() for p in (site / name).rglob('*.so')]:
            deps = sp.run(['ldd', str(library)], capture_output=True, text=True).stdout
            for path in re.findall(r'(?<!\S)(/[^\s]+)\s+\(0x[0-9a-fA-F]+\)', deps):
                if path.startswith('/usr/lib/') and '/site-packages/' not in path:
                    copy(path)
        for library in ('libgtk-3.so.0', 'libgtk-layer-shell.so.0'):
            executable('/usr/lib/' + library)
        for name in ('Atk-1.0', 'GLib-2.0', 'GLibUnix-2.0', 'GObject-2.0', 'Gio-2.0', 'GioUnix-2.0', 'GModule-2.0',
                     'Gdk-3.0', 'GdkPixbuf-2.0', 'Gtk-3.0', 'GtkLayerShell-0.1',
                     'Pango-1.0', 'PangoCairo-1.0', 'PangoFT2-1.0', 'HarfBuzz-0.0',
                     'cairo-1.0', 'fontconfig-2.0', 'freetype2-2.0', 'xlib-2.0'):
            copy('/usr/lib/girepository-1.0/' + name + '.typelib')
        for path in ('/etc/fonts', '/usr/share/fontconfig', '/usr/share/fonts/cantarell',
                     '/usr/share/glib-2.0/schemas', '/usr/lib/gtk-3.0'):
            shutil.copytree(path, stage / path.lstrip('/'), symlinks=True)
        for library in (stage / 'usr/lib/gtk-3.0').rglob('*.so'):
            original = Path('/') / library.relative_to(stage)
            executable(original)
        evidence_output = output / 'evidence'
        evidence_output.mkdir(mode=0o700)
    script = ('private_vkms_swarm_guest.sh' if swarm else
              'private_vkms_cube_pairs.sh' if cube else 'private_vkms_hypr_smoke.sh')
    copy(HERE / script, '/smoke.sh')
    (stage / 'hyprland.lua').write_text('''hl.monitor({output="",mode="preferred",position="auto",scale=1})
    hl.config({debug={disable_logs=false},cursor={invisible=true},general={border_size=0},
      decoration={rounding=0,shadow={enabled=false},blur={enabled=false}},
      animations={enabled=true},misc={disable_hyprland_logo=true,force_default_wallpaper=0}})
    hl.animation({leaf="windowsIn",enabled=true,speed=4.1,bezier="default"})
''')
    run(['gcc', '-static', '-O2', '-Wall', '-Wextra', HERE / 'private_vkms_hypr_guest.c', '-o', init / 'init'],
        env=os.environ | {'TMPDIR': str(output)})
    for name, relative in {
        'netfs': 'kernel/fs/netfs/netfs.ko.zst', '9pnet': 'kernel/net/9p/9pnet.ko.zst',
        '9pnet_virtio': 'kernel/net/9p/9pnet_virtio.ko.zst', '9p': 'kernel/fs/9p/9p.ko.zst',
        'vkms': 'kernel/drivers/gpu/drm/vkms/vkms.ko.zst',
    }.items():
        with (init / (name + '.ko')).open('wb') as target:
            run(['zstd', '-q', '-d', '-c', modules / relative], stdout=target)
    image = output / 'initramfs.cpio'
    with image.open('wb') as target:
        files = run(['find', '.', '-print0'], cwd=init, stdout=sp.PIPE).stdout
        run(['cpio', '--null', '-o', '--format=newc', '--quiet'], cwd=init, input=files, stdout=target)
    command = ['qemu-system-x86_64', '-no-user-config', '-nodefaults', '-machine', 'q35,accel=kvm',
               '-cpu', 'host', '-m', '2048', '-smp', '4', '-nic', 'none', '-display', 'none',
               '-monitor', 'none', '-serial', 'stdio', '-no-reboot',
               '-virtfs', f'local,path={stage},mount_tag=runtime,security_model=none,readonly=on',
               '-kernel', str(kernel), '-initrd', str(image),
               '-append', 'console=ttyS0 rdinit=/init quiet panic=1']
    if swarm:
    if swarm or smoke_guest or args.bubble or args.bubble_wake or args.worker_proof:
        command[command.index('-kernel'):command.index('-kernel')] = [
            '-virtfs', f'local,path={evidence_output},mount_tag=evidence,security_model=none']
        def sha256(path):
            with path.open('rb') as stream:
                return hashlib.file_digest(stream, 'sha256').hexdigest()
        sources = [stage / 'artifacts/hyprimate.so', stage / 'private_vkms_swarm_guest.py',
                   stage / 'smoke.sh', *sorted((stage / 'artifacts/swarm').rglob('*')),
        kind = 'worker' if args.worker_proof else 'bubble' if args.bubble else 'swarm' if swarm else 'smoke'
                   *sorted((stage / 'project/tests/nested').glob('*.py'))]
        provenance = {'scope': 'private KVM guest, Mesa software GLES 3.0 and vkms; not hardware evidence',
                      'kernel_sha256': sha256(kernel), 'qemu_argv': command,
                      'staged_sha256': {str(p.relative_to(stage)): sha256(p) for p in sources if p.is_file()}}
        (evidence_output / 'provenance.json').write_text(json.dumps(provenance, indent=2) + '\n')
    if cube:
        def digest_file(path):
            with path.open('rb') as stream:
                return hashlib.file_digest(stream, 'sha256').hexdigest()
        registration = {
            'scope': 'private KVM guest, Mesa llvmpipe and vkms; not physical retirement evidence',
            'attribution': 'output-wide timestamped cadence during style draws, not exact-image commits',
            'plugin_source': str(plugin), 'plugin_sha256': digest_file(stage / 'artifacts/hyprimate.so'),
            'kernel_sha256': digest_file(kernel),
            'fixture_sha256': {p.name: digest_file(p) for p in sorted((stage / 'artifacts/cube').iterdir()) if p.is_file()},
            'guest_script_sha256': digest_file(stage / 'smoke.sh'),
            'guest_config_sha256': digest_file(stage / 'hyprland.lua'),
            'qemu_argv': command, 'mode': 'preflight' if args.cube_preflight else 'pairs',
            'pairs': 1 if args.cube_preflight else 8, 'warmup_legs': 2, 'measured_legs': 4,
            'schedule': ('one native and one package preflight' if args.cube_preflight else
                         'interleaved control A/B and native/package pairs, reversed each pair'),
            'scene': 'two weston-simple-shm clients, one per workspace; 1024x768 scale 1 fixed vkms 60.004 Hz',
            'workload': 'Cube solid, linear 1400ms, tilt -20 degrees, zoom 0.25; deterministic, no seed',
            'minimum_samples': 100, 'control_gate': 'CV <= 0.10 and median drift < 0.03',
            'comparison': 'exact paired sign-order >=95% interval; two-sided 3% margin',
            'memory': 'guest compositor smaps_rollup RSS/PSS sampled every 0.5 s; peaks are sampled',
            'interference': 'host scheduler and other jobs are uncontrolled; QEMU software rendering',
        }
        (output / 'preregistration.json').write_text(json.dumps(registration, indent=2) + '\n')
    log = output / 'serial.log'
    try:
        if cube:
            print('Starting private vkms Cube measurements; other host workloads may interfere.', flush=True)
        proc = sp.run(command, stdin=sp.DEVNULL, stdout=sp.PIPE, stderr=sp.STDOUT, timeout=args.timeout)
        text = proc.stdout.decode(errors='replace')
    except sp.TimeoutExpired as error:
        text = (error.stdout or b'').decode(errors='replace')
        log.write_text(text)
        if cube:
            from private_vkms_cube_report import report
            try:
                report(output, stage, kernel, command, -1, text)
            except RuntimeError:
                pass  # The partial result is deliberately inconclusive on timeout.
        raise RuntimeError(f'guest timed out; serial log: {log}') from error
    log.write_text(text)
    if args.worker_proof:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_WORKER_PROOF_COMPLETE' not in text:
            raise RuntimeError(f'worker proof failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private worker proof receipts: {evidence_output}')
        return
    if args.bubble_wake:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_BUBBLE_WAKE_COMPLETE' not in text:
            raise RuntimeError(f'Bubble wake witness failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Bubble wake receipts: {evidence_output}')
        return
    if swarm:
        from PIL import Image, ImageDraw
        for folder in sorted(p for p in evidence_output.iterdir() if p.is_dir()):
            images = sorted(folder.glob('*.png'))
            if not images:
                continue
            width, height = 320, 240
            sheet = Image.new('RGB', (width * 3, (height + 24) * ((len(images) + 2) // 3)), 'white')
            draw = ImageDraw.Draw(sheet)
            for index, path in enumerate(images):
                with Image.open(path) as image:
                    image.thumbnail((width, height))
                    x, y = index % 3 * width, index // 3 * (height + 24)
                    sheet.paste(image.convert('RGB'), (x, y))
                draw.text((x + 2, y + height + 2), path.stem, fill='black')
            sheet.save(folder / 'contact-sheet.png')
    if cube:
        from private_vkms_cube_report import report
        report(output, stage, kernel, command, proc.returncode, text)
        return
    if swarm:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SWARM_COMPLETE' not in text:
            raise RuntimeError(f'Swarm workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Swarm captures: {evidence_output}')
        return
    if args.bubble:
        if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_BUBBLE_EVIDENCE_COMPLETE' not in text:
            raise RuntimeError(f'Bubble workload failed; evidence: {evidence_output}; serial log: {log}')
        print(f'Private Bubble captures: {evidence_output}')
        return
    match = re.search(r'^HYPR_PROFILE (\{[^\r\n]*\})', text, re.MULTILINE)
    if proc.returncode or 'HYPR_GUEST_EXIT 0' not in text or 'HYPR_SMOKE_COMPLETE' not in text or not match:
        raise RuntimeError(f'virtual compositor smoke failed (QEMU status {proc.returncode}); serial log: {log}')
    profile = json.loads(match.group(1))
    (output / 'profile.json').write_text(json.dumps(profile, indent=2) + '\n')
    rows = [row for row in profile.get('styles', []) if row.get('domain') == 'window'
            and row.get('style') == 'shader' and row.get('operation') == 'shared'
            and row.get('drawn_frames', 0) > 0
            and row.get('presentation_events', 0) > row.get('untimestamped_presentation_events', 0)
            and row.get('presentation_intervals', {}).get('samples', 0) > 0
            and row.get('cpu', {}).get('draw', {}).get('thread_cpu', {}).get('samples', 0) > 0]
    if not rows:
        raise RuntimeError(f'no shader engine row with timestamped presentation intervals; serial log: {log}')
    if not re.search(r'Renderer: (?:llvmpipe|softpipe)', text, re.IGNORECASE) or 'DRM driver information: vkms' not in text:
        raise RuntimeError(f'guest vkms and Mesa software renderer were not verified; serial log: {log}')
    def digest(path):
        with path.open('rb') as stream:
            return hashlib.file_digest(stream, 'sha256').hexdigest()

    result = {'scope': 'private VM, Mesa software renderer and guest vkms; not hardware qualification',
              'attribution': 'output-wide presentation cadence while the shader style was drawn, not per-image scanout',
              'plugin_sha256': digest(stage / 'artifacts/hyprimate.so'),
              'kernel_sha256': digest(kernel),
              'fixture_sha256': {p.name: digest(p) for p in sorted((stage / 'artifacts/diffusion').iterdir()) if p.is_file()},
              'profile': profile, 'qualifying_rows': rows, 'qemu_argv': command}
    (output / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(f'Virtual scripted effect has timestamped presentation intervals: {output / "result.json"}')


if __name__ == '__main__':
    main()
