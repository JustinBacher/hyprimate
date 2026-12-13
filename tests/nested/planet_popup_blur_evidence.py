#!/usr/bin/env python3
"""Private Planet raster-phase comparison with animated HUD blur and a real popup.

The embedded tag identifies the Planet shader's raster phase, not a compositor
presentation or capture receipt. HUD animation identity is independently read
from the opaque marker on the live Bottom layer. Pair only matching identities.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
from PIL import Image

import compute_evidence as evidence
import construction_evidence as construction
import rotation_popup_blur_evidence as popup
import smoke_gpu_session
from cube_package_evidence import configure
from planet_focused_evidence import scene_topology, effective_config, common_config, validate_config, resolve_plugin, option_value
from smoke_live_phase_compare import marker

ROOT = Path(__file__).resolve().parents[2]


def layers():
    import gi
    gi.require_version('Gtk', '3.0')
    gi.require_version('GtkLayerShell', '0.1')
    from gi.repository import Gtk, GtkLayerShell as Layer, GLib
    screen = Gtk.Window().get_screen()
    width, height = screen.get_width(), screen.get_height()
    state = {'frame': 0, 'start': time.monotonic(), 'pending': None}

    def surface(name, layer, anchors, size=None, margins=(), button=False):
        window = Gtk.Window()
        window.set_decorated(False)
        window.set_visual(window.get_screen().get_rgba_visual())
        window.set_app_paintable(True)
        Layer.init_for_window(window)
        Layer.set_namespace(window, 'rotation-popup-' + name)
        Layer.set_layer(window, layer)
        for edge in anchors:
            Layer.set_anchor(window, edge, True)
        for edge, margin in margins:
            Layer.set_margin(window, edge, margin)
        if size:
            window.set_default_size(*size)
            window.set_size_request(*size)
        area = Gtk.DrawingArea()
        def draw(widget, ctx):
            if name == 'wallpaper':
                ctx.set_source_rgba(.08, .20, .72, 1)
            elif name == 'top':
                ctx.set_source_rgba(.04, 1.0, .04, .45)
            elif state['frame']:
                ctx.set_source_rgba(.12, .20, 1.0, .65)
            else:
                ctx.set_source_rgba(1.0, .04, .04, .65)
            ctx.paint()
            if name == 'bottom':
                ctx.set_source_rgba(*( (0.0, 0.0, 1.0, 1.0) if state['frame'] else (1.0, 0.0, 0.0, 1.0)))
                ctx.rectangle(175, 70, 24, 24)
                ctx.fill()
                if state['pending'] is not None and state['frame'] == 0:
                    print(json.dumps({'reset_drawn': state['pending']}), flush=True)
                    state['pending'] = None
            return True
        area.connect('draw', draw)
        overlay = Gtk.Overlay()
        overlay.add(area)
        control = None
        if button:
            control = Gtk.Button(label='P')
            control.set_halign(Gtk.Align.START)
            control.set_valign(Gtk.Align.START)
            overlay.add_overlay(control)
        window.add(overlay)
        window.show_all()
        return window, area, control

    surface('wallpaper', Layer.Layer.BACKGROUND,
            (Layer.Edge.TOP, Layer.Edge.RIGHT, Layer.Edge.BOTTOM, Layer.Edge.LEFT))
    bottom, area, button = surface('bottom', Layer.Layer.BOTTOM, (Layer.Edge.TOP, Layer.Edge.LEFT),
        (220, 112), ((Layer.Edge.TOP, int(height * .47)), (Layer.Edge.LEFT, width - 460)), True)
    surface('top', Layer.Layer.TOP, (Layer.Edge.TOP, Layer.Edge.LEFT), (224, 112),
            ((Layer.Edge.TOP, int(height * .39)), (Layer.Edge.LEFT, int(width * .42))))
    popover = Gtk.Popover.new(button)
    label = Gtk.Label(label='POPUP')
    label.set_margin_top(24)
    label.set_margin_bottom(24)
    label.set_margin_start(32)
    label.set_margin_end(32)
    popover.add(label)
    provider = Gtk.CssProvider()
    provider.load_from_data(b'popover { background-color: rgb(255,0,255); }')
    Gtk.StyleContext.add_provider_for_screen(screen, provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
    GLib.timeout_add(1500, lambda: (popover.popup() if not popover.get_visible() else None, True)[1])
    def tick():
        frame = int((time.monotonic() - state['start']) / .2) % 2
        if frame != state['frame']:
            state['frame'] = frame
            area.queue_draw()
        return True
    GLib.timeout_add(20, tick)
    def reset(token):
        state.update(frame=0, start=time.monotonic(), pending=token)
        area.queue_draw()
        return False
    def reader():
        for line in sys.stdin:
            GLib.idle_add(reset, json.loads(line)['reset'])
    import threading
    threading.Thread(target=reader, daemon=True).start()
    print(json.dumps({'ready': True}), flush=True)
    Gtk.main()


def marked_package(directory, layout):
    source = ROOT / 'effects/planet-hop'
    shutil.copytree(source, directory)
    present = directory / 'present.frag'
    text = present.read_text()
    marker_code = '''
 vec2 tag=floor(gl_FragCoord.xy)-vec2(8.0);
 if(all(greaterThanEqual(tag,vec2(0.0)))&&all(lessThan(tag,vec2(48.0)))){
  highp ivec2 cell=ivec2(floor(tag/4.0));
  bool border=cell.x==0||cell.y==0||cell.x==11||cell.y==11;
  bool white=border?((cell.x+cell.y)%2==0):false;
  if(!border){highp int bit=(cell.y-1)*10+cell.x-1;
   highp uint value=bit>=64?0xd39a65c7u:floatBitsToUint(hypr_progress);
   white=((value>>uint(bit%32))&1u)!=0u;
   if(bit>=32&&bit<64)white=!white;}
  color=white?vec4(1.0):vec4(0.0,0.0,0.0,1.0);return;
 }
'''
    if text.count('void main(){') != 1:
        raise RuntimeError('unexpected Planet present shader')
    present.write_text(text.replace('void main(){', 'void main(){' + marker_code))
    return directory / ('effect-live-layers.json' if layout == 'focused' else 'effect-wide-live-layers.json')


def record_route(session, manifest, recorder, layout, window_mode, route, *, output_name, duration_ms=2000,
                 package_mode='explicit', bundle_root=None):
    if package_mode not in ('explicit', 'automatic'):
        raise ValueError(('invalid package mode', package_mode))
    if route not in ('native', 'native-no-blur', 'package'):
        raise ValueError(('invalid Planet route', route))
    if output_name != session.output:
        raise ValueError(('output does not match session', output_name, session.output))
    if duration_ms < 1000:
        raise ValueError('duration must be at least 1000 ms')
    popup.DURATION = duration_ms
    expected_selector = None
    bundle_receipt = None
    if route == 'package' and package_mode == 'automatic':
        if bundle_root is None:
            raise ValueError('automatic Planet route requires the private bundled root')
        root = Path(bundle_root).resolve(strict=True)
        package_root = (root / 'planet-hop').resolve(strict=True)
        if package_root != root / 'planet-hop' or not package_root.is_dir():
            raise ValueError('Planet package must be inside the private bundled root without symlink escape')
        variant = 'effect-live-layers' if layout == 'focused' else 'effect-wide-live-layers'
        expected_selector = 'bundled:planet-hop/' + variant
        selected = package_root / (variant + '.json')
        present = package_root / 'present.frag'
        if (not selected.is_file() or selected.resolve(strict=True) != selected or
                not present.is_file() or present.resolve(strict=True) != present or
                Path(manifest).resolve(strict=True) != selected):
            raise ValueError('automatic Planet manifest/present must be the private bundled variant')
        bundle_receipt = {'bundle_root': str(root), 'expected_selector': expected_selector,
                          'manifest_path': str(selected), 'manifest_sha256': construction.digest(selected),
                          'present_path': str(present), 'present_sha256': construction.digest(present)}
    def switch(number):
        session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
        evidence.until(lambda: json.loads(session.hc('-j', 'activeworkspace'))['id'] == number, session.hypr)
    monitor = evidence.until(lambda: session.monitor(), session.hypr)
    scale = float(monitor.get('scale', 1))
    width, height = round(monitor['width'] / scale), round(monitor['height'] / scale)
    pixel_width = session.snap('probe-size').width
    sf = pixel_width / width
    # Opaque frame identity lies inside the bottom surface, away from the popup.
    px = round((width - 460 + 187) * sf)
    py = round((int(height * .47) + 82) * sf)
    top_x, top_y = int(width * .42), int(height * .39)
    top_box = tuple(round(v * sf) for v in (top_x, top_y, top_x+224, top_y+112))
    session.hc('eval', 'hl.config({decoration={blur={enabled=true,size=8,passes=3}}})')
    session.hc('eval', 'hl.layer_rule({match={namespace="rotation-popup-top"},blur=true})')
    log = session.out / 'planet-popup-layers.log'
    session.layers = session.start(log, [sys.executable, __file__, '--layers'], stdin=subprocess.PIPE)
    evidence.until(lambda: log.exists() and 'ready' in log.read_text(), session.layers)
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false}); '
               'hl.animation({leaf="workspacesOut",enabled=false}); '
               'hl.animation({leaf="windowsIn",enabled=false}); '
               'hl.animation({leaf="windowsMove",enabled=false})')
    configure(session, 'window={enabled=false},workspace={enabled=false}')
    switch(2)
    session.move(session.open('planet-popup-destination'), int(width*.65), int(height*.68))
    time.sleep(.8)
    destination = session.snap('destination')
    switch(1)
    session.send('open', 'planet-popup-source', width=640, height=400, construction='light')
    client = evidence.until(lambda: session.lookup('planet-popup-source'), session.scene)
    session.move(client, width//2, int(height*.44))
    time.sleep(1.6)
    source = session.snap('source')
    topology = scene_topology(session, ('planet-popup-source', 'planet-popup-destination'))
    session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=14,bezier="default"}); '
               'hl.animation({leaf="workspacesOut",enabled=true,speed=14,bezier="default"})')
    routes = {}
    frame_pts = {}
    attempt_draws = []
    # Independent compositors have unrelated presentation cadences. Acquire
    # several complete turns without relaxing any phase or HUD match threshold.
    for attempt in range(4):
        blur_enabled = route != 'native-no-blur'
        session.hc('eval', 'hl.config({decoration={blur={enabled=' +
                   ('true' if blur_enabled else 'false') + ',size=8,passes=3}}})')
        options = f'curve="linear",duration={popup.DURATION},planet_layout="{layout}",overlay_mode="hud",window_mode="{window_mode}"'
        settings = 'workspace={enabled=true,style="planet_hop",options={planet_hop={' + options + '}}'
        if route == 'package' and package_mode == 'explicit':
            settings += ',effect=' + json.dumps(str(manifest)) + ',effect_duration=' + str(popup.DURATION)
            if layout == 'focused':
                params = {'overlay_world': False, 'window_fade': window_mode == 'fade'}
                settings += ',effect_parameters=' + json.dumps(json.dumps(params))
        else:
            settings += ',effect=""'
        configure(session, settings + '}')
        config = effective_config(session)
        validate_config(config, route=route, selector=manifest, layout=layout, overlay='hud',
                        windows=window_mode, duration=popup.DURATION, package_mode=package_mode)
        session.hc('hyprimate:profile', 'start')
        def start_turn():
            token = f'{route}-{attempt}'
            session.layers.stdin.write((json.dumps({'reset': token}) + '\n').encode())
            session.layers.stdin.flush()
            evidence.until(lambda: json.dumps({'reset_drawn': token}) in log.read_text(), session.layers)
            switch(2)
        folder = session.out / route / f'turn-{attempt}'
        paths = popup.record_turn(session, recorder, folder, start_turn)
        probe = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0',
            '-show_entries', 'frame=best_effort_timestamp_time', '-of', 'json',
            str(folder / 'turn.mkv')], check=True, capture_output=True, text=True)
        pts = json.loads(probe.stdout)['frames']
        if len(pts) != len(paths) or any('best_effort_timestamp_time' not in row for row in pts):
            raise RuntimeError(('recording frame/PTS mapping unavailable', route, len(pts), len(paths)))
        frame_pts.update({str(path): float(row['best_effort_timestamp_time'])
                          for path, row in zip(paths, pts)})
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        expected = 'shader' if route == 'package' else 'planet_hop'
        draws = {r['style']: r['drawn_frames'] for r in report['styles'] if r['domain'] == 'workspace' and r['drawn_frames']}
        if set(draws) != {expected} or draws[expected] < 4:
            raise RuntimeError(('wrong Planet owner', route, draws))
        attempt_draws.append(draws)
        samples = []
        for path in paths:
            with Image.open(path) as image:
                image = image.convert('RGB')
            pixels = np.asarray(image)
            tagged = (marker(pixels, (0, max(0, image.height-70), 70, image.height)) or
                      marker(pixels, (0, 0, 70, min(70, image.height))))
            if not tagged or not .05 < tagged[0] < .95:
                continue
            rgb = image.getpixel((px, py))
            hud = 0 if rgb[0] > 220 and rgb[2] < 35 else 1 if rgb[2] > 220 and rgb[0] < 35 else None
            if hud is None:
                continue
            samples.append((tagged[0], hud, str(path), tagged[1]))
        if not samples or {s[1] for s in samples} != {0, 1}:
            raise RuntimeError(('missing intact phase tags or animated HUD states', route, len(samples)))
        routes.setdefault(route, []).extend(samples)
        switch(1)
        time.sleep(popup.DURATION / 1000 + .3)
    return {'route': route, 'layout': layout, 'window_mode': window_mode,
            'package_mode': package_mode,
            'bundle_receipt': bundle_receipt,
            'width': width, 'height': height, 'scale_factor': sf, 'top_box': top_box,
            'topology': topology, 'effective_config': config, 'draws': draws, 'attempt_draws': attempt_draws,
            'samples': routes[route], 'frame_pts': frame_pts}


def compare_recordings(recordings):
    required = ('native', 'native-no-blur', 'package')
    if set(recordings) != set(required):
        raise ValueError(('expected three routes', sorted(recordings)))
    base = recordings['native']
    if base['package_mode'] not in ('explicit', 'automatic'):
        raise RuntimeError(('invalid recorded package mode', base['package_mode']))
    for route in required:
        item = recordings[route]
        if item['route'] != route or any(item[k] != base[k] for k in
                ('layout', 'window_mode', 'package_mode', 'width', 'height', 'scale_factor', 'top_box', 'topology')):
            raise RuntimeError(('route scene mismatch', route))
        if common_config(item['effective_config']) != common_config(base['effective_config']):
            raise RuntimeError(('route effective configuration mismatch', route))
        expected = 'shader' if route == 'package' else 'planet_hop'
        if set(item['draws']) != {expected} or item['draws'][expected] < 4:
            raise RuntimeError(('wrong Planet owner', route, item['draws']))
    layout, window_mode = base['layout'], base['window_mode']
    package = recordings['package']
    if base['package_mode'] == 'automatic':
        receipt = package['bundle_receipt']
        variant = 'effect-live-layers' if layout == 'focused' else 'effect-wide-live-layers'
        expected_selector = 'bundled:planet-hop/' + variant
        if (not isinstance(receipt, dict) or receipt.get('expected_selector') != expected_selector or
                not all(isinstance(receipt.get(key), str) and re.fullmatch(r'[0-9a-f]{64}', receipt[key])
                        for key in ('manifest_sha256', 'present_sha256'))):
            raise RuntimeError(('automatic Planet bundle provenance incomplete', receipt))
        root_string = receipt.get('bundle_root')
        if not isinstance(root_string, str):
            raise RuntimeError(('automatic Planet bundle root missing', receipt))
        root = Path(root_string)
        if (not root.is_absolute() or str(root) != root_string or '..' in root.parts or
                receipt.get('manifest_path') != str(root / 'planet-hop' / (variant + '.json')) or
                receipt.get('present_path') != str(root / 'planet-hop' / 'present.frag')):
            raise RuntimeError(('automatic Planet bundle paths inconsistent', receipt))
        validate_config(package['effective_config'], route='package', selector=receipt['manifest_path'],
                        layout=layout, overlay='hud', windows=window_mode,
                        duration=option_value(package['effective_config']['options:planet_hop:duration']),
                        package_mode='automatic')
    elif package['bundle_receipt'] is not None:
        raise RuntimeError('explicit Planet route unexpectedly claims automatic bundle provenance')
    width, height, sf, top_box = base['width'], base['height'], base['scale_factor'], base['top_box']
    routes = {route: recordings[route]['samples'] for route in required}
    frame_pts = {path: pts for item in recordings.values() for path, pts in item['frame_pts'].items()}
    pairs = []
    for n in routes['native']:
        choices = [p for p in routes['package'] if p[1] == n[1] and abs(p[0]-n[0]) <= .003]
        if choices:
            p = min(choices, key=lambda item: abs(item[0]-n[0]))
            pairs.append((n, p))
    if not pairs or {n[1] for n, _ in pairs} != {0, 1}:
        raise RuntimeError('no phase-matched pairs for both HUD states')
    results = []
    sparse_frames = []
    for n, p in pairs:
        controls = [c for c in routes['native-no-blur'] if c[1] == n[1] and abs(c[0]-n[0]) <= .005]
        if not controls:
            continue
        control = min(controls, key=lambda item: abs(item[0]-n[0]))
        with Image.open(control[2]) as image:
            ci = image.convert('RGB')
        with Image.open(n[2]) as image:
            ni = image.convert('RGB')
        with Image.open(p[2]) as image:
            pi = image.convert('RGB')
        nbox, pbox = popup.magenta_bbox(ni), popup.magenta_bbox(pi)
        control_top = popup.mad(ni, ci, top_box)
        control_outside = popup.mad(ni, ci, tuple(round(v*sf) for v in (100, 100, 300, 300)))
        if not nbox or control_top <= max(1.0, 2 * control_outside):
            continue
        # Compare the consumer-visible blue Planet silhouette outside the HUD.
        # The matched native no-blur route provides a same-scene phase-jitter
        # control; this central-region check is not full-frame parity.
        def planet_mask(image):
            pixels = np.asarray(image, dtype=np.int16)
            red, green, blue = pixels[:, :, 0], pixels[:, :, 1], pixels[:, :, 2]
            mask = (blue > 70) & (blue > red * 1.5) & (blue > green * 1.2)
            # Compare the central scene body, not a separately clipped preview
            # at either edge. This is a landmark check, not full-frame parity.
            left, right = pixels.shape[1] // 4, 3 * pixels.shape[1] // 4
            mask[:, :left] = False
            mask[:, right:] = False
            bottom_box = tuple(round(v*sf) for v in (width-460, int(height*.47),
                                                      width-240, int(height*.47)+112))
            for x0, y0, x1, y1 in (top_box, bottom_box, n[3], nbox):
                mask[max(0, y0):y1, max(0, x0):x1] = False
            return mask
        native_mask, package_mask, control_mask = planet_mask(ni), planet_mask(pi), planet_mask(ci)
        counts = [int(np.count_nonzero(mask)) for mask in (native_mask, package_mask, control_mask)]
        def dice(a, b):
            total = np.count_nonzero(a) + np.count_nonzero(b)
            return 2.0 * np.count_nonzero(a & b) / total if total else 0.0
        control_overlap = dice(native_mask, control_mask)
        # Eligibility depends only on the two independently observed native
        # images. Package visibility or agreement can never make a pair eligible
        # or suppress an eligible failure.
        if counts[0] < 256 or counts[2] < 256 or control_overlap < .70:
            sparse_frames.append({'native_phase': n[0], 'package_phase': p[0],
                                  'control_phase': control[0], 'hud_frame': n[1],
                                  'native_image': str(n[2]), 'package_image': str(p[2]),
                                  'control_image': str(control[2]),
                                  'native_package_control_recording_pts_seconds':
                                      [frame_pts[str(row[2])] for row in (n, p, control)],
                                  'native_package_control_pixels': counts,
                                  'native_control_overlap': control_overlap,
                                  'native_package_overlap_raw': dice(native_mask, package_mask),
                                  'reason': 'native control sparse or native-control overlap below 0.70'})
            continue
        if not pbox:
            raise RuntimeError(('package missing native-visible popup', n[0], p[0], str(n[2]), str(p[2])))
        if counts[1] < 256:
            raise RuntimeError(('package missing visible Planet landmark', counts,
                                n[0], p[0], str(n[2]), str(p[2])))
        overlap = dice(native_mask, package_mask)
        required_overlap = max(.70, control_overlap - .15)
        if overlap < required_overlap:
            raise RuntimeError(('Planet mask overlap', overlap, required_overlap, control_overlap,
                                n[0], p[0], str(n[2]), str(p[2])))
        results.append({'native_phase': n[0], 'package_phase': p[0], 'hud_frame': n[1],
                        'native_image': str(n[2]), 'package_image': str(p[2]),
                        'native_package_control_recording_pts_seconds':
                            [frame_pts[str(row[2])] for row in (n, p, control)],
                        'native_marker': n[3], 'package_marker': p[3], 'no_blur_marker': control[3],
                        'native_popup': nbox, 'package_popup': pbox,
                        'no_blur_image': str(control[2]), 'no_blur_phase': control[0],
                        'blur_control_top_mad': control_top, 'blur_control_outside_mad': control_outside,
                        'planet_mask_overlap': overlap, 'native_control_overlap': control_overlap,
                        'planet_mask_overlap_minimum': required_overlap,
                        'top_mad': popup.mad(ni, pi, top_box), 'popup_mad': popup.mad(ni, pi, nbox)})
    if (any(sum(r['hud_frame'] == state for r in results) < 2 for state in (0, 1)) or
            any(not any(lo <= r['native_phase'] < hi for r in results)
                for lo, hi in ((.05, .30), (.30, .70), (.70, .95)))):
        raise RuntimeError('insufficient early/middle/late phase or HUD-state coverage with matched popup and blur control')
    return {'layout': layout, 'window_mode': window_mode, 'matched_frames': results,
            'sparse_frames_unwitnessed': sparse_frames,
            'scope': 'Raster phase and visible HUD content identity only; sparse frames unwitnessed; not full-frame parity, capture or presentation timing; visual review required.'}


def main():
    if '--layers' in sys.argv:
        layers()
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, required=True)
    parser.add_argument('--pci', default=smoke_gpu_session.DEFAULT_PCI)
    parser.add_argument('--private-lib', type=Path, required=True,
                        help='Matching NVIDIA runtime directory for the isolated selected GPU session')
    parser.add_argument('--layout', choices=('focused', 'monitor', 'all', 'solar_system'), required=True)
    parser.add_argument('--window-mode', choices=('surface', 'floating', 'fade'), default='surface')
    parser.add_argument('--recorder', type=Path)
    parser.add_argument('--duration-ms', type=int, default=2000)
    args = parser.parse_args()
    if args.layout == 'focused' and args.window_mode == 'floating':
        parser.error('focused package does not support floating mode')
    if args.duration_ms < 1000:
        parser.error('duration must be at least 1000 ms')
    popup.DURATION = args.duration_ms
    output = args.output.resolve()
    plugin = resolve_plugin(parser, args.plugin, '--plugin')
    native_plugin = resolve_plugin(parser, args.native_plugin, '--native-plugin')
    output.mkdir(parents=True, exist_ok=False)
    recorder = construction.recorder_path(str(args.recorder) if args.recorder else None)
    with tempfile.TemporaryDirectory(prefix='planet-marked-package-', dir='/var/tmp') as tmp:
        manifest = marked_package(Path(tmp) / 'planet-hop', args.layout)
        recordings = {}
        for route in ('native', 'native-no-blur', 'package'):
            chosen = plugin if route == 'package' else native_plugin
            recordings[route] = smoke_gpu_session.session_run(
                output / route, chosen,
                lambda session: record_route(session, manifest, recorder, args.layout, args.window_mode,
                                             route, output_name=session.output, duration_ms=args.duration_ms),
                private_lib=args.private_lib, child_env={'HYPRIMATE_PLANET_PHASE_MARKER': '1'}, pci=args.pci)
            recordings[route]['plugin'] = str(chosen)
            recordings[route]['plugin_sha256'] = evidence.construction.digest(chosen)
            evidence.save(output / route / 'recording.json', recordings[route])
        observations = compare_recordings(recordings)
        shutil.copytree(manifest.parent, output / 'marked-package')
        observations['marked_present_sha256'] = evidence.construction.digest(manifest.parent / 'present.frag')
        observations['marked_manifest_sha256'] = evidence.construction.digest(manifest)
    observations['recordings'] = recordings
    evidence.save(output / 'observations.json', observations)
    print(f'Planet popup/blur evidence written to {output}')


if __name__ == '__main__':
    main()
