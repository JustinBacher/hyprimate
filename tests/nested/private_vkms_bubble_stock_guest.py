#!/usr/bin/env python3
"""Stock-default Bubble lifecycle proof on isolated guest vkms / Mesa GLES 3.0.

Deliberately NOT the patched-host --bubble-wake witness: no private Hyprland,
no private continuation env, no explicit package ``effect=`` selection. The
plugin was compiled with its bundled shader dir beneath /var/tmp (see
--bubble-bundled-root in private_vkms_hypr_evidence.py); that compile-time
root is symlinked here to the staged wasm-bubble package, as Cloth maps its
bundled root. style="bubble" thus selects the bundled package by default for
Open / translated Move / Close; independent (size-only) Resize has no Bubble
package event and must stay ordinary.

Stock AcceptedOwnerDraw is categorically denied (production safety decision:
no owner-privacy revalidation or capture repair on stock), so the wake case
requires denied-ordinary: no accepted or presented continuation draw rows at
any point, ordinary translated-Move presentation, and an exact post-close
erase. Positive wake parity stays with the patched --bubble-wake control.
Captures are not phase-locked; this is not patched-host receipt, parity, or
direct-scanout privacy proof.
"""
import json
import os
import re
from pathlib import Path
import sys
import time
import traceback

sys.path.insert(0, '/mnt/project/tests/nested')
from PIL import ImageChops, ImageStat
import compute_evidence as evidence
from bubble_package_evidence import BubbleReadback, configure, drag_bottom_right
from private_vkms_liquid_guest import require_mesa
from swarm_close_evidence import count_frames, profile, require
from swarm_open_evidence import stable_wallpaper

OUT = Path('/evidence')
PLUGIN = Path('/mnt/artifacts/hyprimate.so')
STAGED = Path('/mnt/artifacts/bubble')  # contains wasm-bubble/
IDENT = 'bubble-stock-lifecycle'
DURATION = 8000
WAKE_DURATION = 6000


class GuestDrmSession(BubbleReadback, evidence.DrmSession):
    def wrap_argv(self, argv):
        return argv


def active(on):
    return 'true' if on else 'false'


def select(session, opening, movement, closing, duration=DURATION):
    # Stock-default only: no effect= anywhere; durations extended for sampling.
    configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
              f'open={{enabled={active(opening)},options={{bubble={{duration=5000,count=32}}}}}},'
              f'close={{enabled={active(closing)},options={{bubble={{duration=900}}}}}},'
              f'movement={{enabled={active(movement)}}},'
              f'move={{effect_duration={duration}}},resize={{effect_duration={duration}}}}}')


def disabled(session):
    configure(session, 'workspace={enabled=false},window={enabled=false}')


def same_image(session, name, expected):
    def match():
        image = session.snap(name)
        return image if not ImageChops.difference(image, expected).getbbox() else None
    return evidence.until(match, session.hypr)


def fallback_lines(session, offset):
    with session.instance_log.open(errors='replace') as stream:
        stream.seek(offset)
        return [line.strip() for line in stream if 'using native fallback' in line]


def require_no_fallback(session, offset, label):
    lines = fallback_lines(session, offset)
    require(not lines, (label, 'native fallback on a stock-package route', lines))


def specimen(session, floating):
    rule = 'float=true,move="96 96"' if floating else 'float=false'
    session.hc('eval', f'hl.window_rule({{name="bubble-stock-specimen",'
               f'match={{title="^PaperEvidence-{IDENT}$"}},{rule}}})')


def positive_case(session, background, flat):
    """Open, translated Move, Close and interrupted Open->Close stay bundled."""
    result = {}
    offset = session.instance_log.stat().st_size
    profile(session, 'start')
    require(not session.open(IDENT, image=True)['floating'], 'Bubble Open fixture must be tiled')
    # Request real screencopy samples while waiting on software VKMS, then
    # check package attribution and the exact settled frame separately.
    def painted():
        session.snap('stock-open-probe')
        return count_frames(profile(session, 'report'), 'shared', 'shader') > 0

    evidence.until(painted, session.hypr)
    same_image(session, 'stock-open-handoff', flat)
    report = profile(session, 'stop')
    require(count_frames(report, 'shared', 'shader') > 0, 'stock-default Open did not draw')
    require(count_frames(report, 'shared', 'bubble') == 0, 'native Open fallback')
    evidence.save(session.out / 'stock-open-profile.json', report)
    result['open'] = {'exact_flat_handoff': True,
                      'shader_shared': count_frames(report, 'shared', 'shader')}
    disabled(session)
    session.close(IDENT)
    same_image(session, 'stock-open-control-erased', background)
    specimen(session, True)
    source = session.open(IDENT, image=True)
    require(source['floating'], 'Bubble Move fixture must be floating')
    time.sleep(.7)
    select(session, False, True, True)
    profile(session, 'start')
    origin = source['at']
    for step in range(1, 9):
        session.move(source, origin[0] + 14 * step, origin[1] + 4 * step)
        time.sleep(.025)
    evidence.until(lambda: count_frames(profile(session, 'report'), 'shared', 'shader') > 1,
                   session.hypr)
    session.snap('stock-move-active')
    session.close(IDENT)
    same_image(session, 'stock-move-close-erased', background)
    report = profile(session, 'stop')
    require(count_frames(report, 'shared', 'shader') > 1 and
            count_frames(report, 'close', 'shader') > 1,
            'translated Move to Close did not stay package-owned')
    require(count_frames(report, 'shared', 'bubble') == 0 and
            count_frames(report, 'close', 'bubble') == 0, 'native Move/Close fallback')
    evidence.save(session.out / 'stock-move-close-profile.json', report)
    result['move_close'] = {'exact_erase': True,
                            'shader_shared': count_frames(report, 'shared', 'shader'),
                            'shader_close': count_frames(report, 'close', 'shader')}
    specimen(session, False)
    select(session, True, False, True)
    profile(session, 'start')
    require(not session.open(IDENT, image=True)['floating'], 'interrupted Bubble Open fixture must be tiled')
    evidence.until(painted, session.hypr)
    session.close(IDENT)
    same_image(session, 'stock-open-close-erased', background)
    report = profile(session, 'stop')
    require(count_frames(report, 'shared', 'shader') > 0 and
            count_frames(report, 'close', 'shader') > 1,
            'interrupted Open to Close did not stay package-owned')
    require(count_frames(report, 'shared', 'bubble') == 0 and
            count_frames(report, 'close', 'bubble') == 0,
            'native interrupted Open/Close fallback')
    evidence.save(session.out / 'stock-open-close-profile.json', report)
    result['open_close'] = {'exact_erase': True,
                            'shader_shared': count_frames(report, 'shared', 'shader'),
                            'shader_close': count_frames(report, 'close', 'shader')}
    require_no_fallback(session, offset, 'positive lifecycle')
    return result


def wake_case(session, background):
    """Movement-on translated Move on stock: the wake must be denied outright.

    Production safety decision: stock AcceptedOwnerDraw is categorically
    denied (a stock wake has no owner-privacy revalidation or capture
    repair), so this stock witness requires the denied-ordinary result --
    no continuation acceptance, no under-owner or post-windows presented
    draw, no terminal row, and no stock continuation damage -- while the
    translated Move itself presents ordinarily and the post-close
    screencopy erases to the exact background. Any accepted or presented
    stock wake row fails. Positive wake parity remains with the existing
    patched-host (--bubble-wake) and offscreen controls, not this guest.
    """
    configure(session, 'workspace={enabled=false},window={enabled=true,style="bubble",'
              'open={enabled=false},close={enabled=false},movement={enabled=true},'
              f'move={{effect_duration={WAKE_DURATION}}}}}')
    ident = IDENT + '-wake'
    stderr_log = session.out / 'hyprland.log'
    start = stderr_log.stat().st_size
    offset = session.instance_log.stat().st_size
    last = ['']

    def log():
        try:
            with stderr_log.open('rb') as stream:
                stream.seek(start)
                last[0] = stream.read().decode(errors='replace')
        except OSError:
            pass
        return last[0]

    def count(pattern):
        return len(re.findall(pattern, log()))

    accepted = r'\[hyprimate\] continuation accepted owner='
    staged = r'\[hyprimate\] continuation staged '
    packet = r'\[hyprimate\] continuation packet '
    under = r'\[hyprimate\] continuation draw placement=under_owner'
    post = r'\[hyprimate\] continuation draw placement=post_windows'
    any_draw = r'\[hyprimate\] continuation draw '
    terminal = r'\[hyprimate\] continuation terminal '
    damage = r'\[hyprimate\] stock damage '
    owner = session.open(ident, image=True)
    time.sleep(.7)
    origin = owner['at']
    for step in range(1, 9):
        session.move(owner, origin[0] + 14 * step, origin[1] + 4 * step)
        time.sleep(.025)
    time.sleep(.5)
    moved = session.lookup(ident)
    require(moved and tuple(moved['at']) == (origin[0] + 112, origin[1] + 32),
            ('translated Move did not reach its destination', moved, origin))
    require(ImageChops.difference(session.snap('stock-wake-moved'), background).getbbox(),
            'moved owner not presented on the denied ordinary route')
    # No wake may be accepted or presented while the owner is live either.
    require(count(accepted) == 0 and count(staged) == 0 and count(packet) == 0 and
            count(any_draw) == 0 and count(terminal) == 0 and count(damage) == 0,
            ('stock wake rows appeared before owner close',
             count(accepted), count(any_draw), count(terminal), count(damage)))
    session.close(ident)
    evidence.until(lambda: not session.lookup(ident), session.scene)
    # Bounded settle: a wrongly-accepted wake would draw post-close within
    # this window; the denied route must stay at zero throughout.
    time.sleep(2.0)
    counts = {'accepted': count(accepted), 'staged': count(staged),
              'packet': count(packet), 'under_owner_draws': count(under),
              'post_windows_draws': count(post), 'all_draws': count(any_draw),
              'terminal': count(terminal), 'stock_damage_rows': count(damage)}
    require(not any(counts.values()),
            ('stock wake was not categorically denied', counts))
    same_image(session, 'stock-wake-denied-erased', background)
    require_no_fallback(session, offset, 'denied wake')
    return {'route': 'denied-ordinary', **counts, 'exact_erase': True,
            'scope': 'stock AcceptedOwnerDraw categorically denied; no accepted or '
                     'presented wake rows, ordinary translated Move, exact post-close erase'}


def resize_case(session, background):
    """Independent size-only Resize: no Bubble package event, ordinary route."""
    disabled(session)
    ident = IDENT + '-resize'
    client = session.open(ident, image=True)
    time.sleep(.7)
    require(ImageChops.difference(session.snap('stock-resize-before'),
                                  background).getbbox(), 'resize fixture absent')
    at, size = tuple(client['at']), tuple(client['size'])
    target = (size[0] + 120, size[1] + 80)
    offset = session.instance_log.stat().st_size
    select(session, True, True, True)
    profile(session, 'start')
    drag_bottom_right(session, client, 120, 80)
    evidence.until(lambda: (current := session.lookup(ident)) and
                   current['address'] == client['address'] and
                   tuple(current['at']) == at and tuple(current['size']) == target,
                   session.hypr)
    require(ImageChops.difference(session.snap('stock-resize-final'),
                                  background).getbbox(), 'resized client not presented')
    report = profile(session, 'stop')
    evidence.save(session.out / 'stock-resize-profile.json', report)
    result = {'route': 'ordinary-resize', 'at_unchanged': list(at),
              'size_before': list(size), 'size_after': list(target),
              'shader_resize_draws': count_frames(report, 'resize', 'shader'),
              'bubble_resize_draws': count_frames(report, 'resize', 'bubble'),
              'fallback_lines_during_resize': fallback_lines(session, offset)}
    require(result['shader_resize_draws'] == 0 and result['bubble_resize_draws'] == 0,
            ('independent Resize drew a Bubble resize effect', result))
    session.close(ident)
    same_image(session, 'stock-resize-erased', background)
    result['exact_erase'] = True
    return result


def protected_case(session, background):
    """Denied capture route: a no_screen_share client must not be screencopied."""
    select(session, True, False, True)
    offset = session.instance_log.stat().st_size
    private = session.open('protected', image=True)
    require(session.hc('getprop', 'address:' + private['address'],
                       'no_screen_share') == 'true', 'protected fixture rule missing')
    time.sleep(.4)
    image = session.snap('stock-protected-capture')
    mean = sum(ImageStat.Stat(image.crop(evidence.client_box(private))).mean) / 3
    require(mean <= 140, ('protected source visible in screencopy', mean))
    session.close('protected')
    same_image(session, 'stock-protected-erased', background)
    return {'route': 'denied-protected-capture', 'no_screen_share': True,
            'capture_mean': mean, 'exact_erase': True,
            'fallback_lines': fallback_lines(session, offset),
            'scope': 'screencopy protection only; not a direct scanout privacy proof'}


def verify(session):
    monitor = session.monitor()
    require(monitor['scale'] == 1 and monitor['transform'] == 0, monitor)
    disabled(session)
    session.hc('eval', 'hl.animation({leaf="windowsMove",enabled=false}); '
               'hl.animation({leaf="fade",enabled=false}); '
               'hl.config({decoration={blur={enabled=false}}})')
    gaps = f'top=160,left=180,right={monitor["width"] - 620},bottom={monitor["height"] - 460}'
    session.hc('eval', 'hl.config({general={gaps_out={' + gaps + '}}})')
    specimen(session, False)
    background = stable_wallpaper(session)
    source = session.open(IDENT, image=True)
    time.sleep(.7)
    flat = session.snap('stock-flat-reference')
    require(ImageChops.difference(flat, background).getbbox(), 'flat client absent')
    session.close(IDENT)
    same_image(session, 'stock-flat-erased', background)
    select(session, True, False, True)
    results = {'monitor': monitor, 'baseline': {'exact_erase': True}}
    results.update(positive_case(session, background, flat))
    results['wake'] = wake_case(session, background)
    results['resize'] = resize_case(session, background)
    results['protected'] = protected_case(session, background)
    results['kind'] = 'stock-bubble-default'
    results['host'] = 'stock Hyprland; no private libs, continuation env, or patched receipts'
    results['patched_wake_control'] = ('separate --bubble-wake run on the private patched host; '
                                       'not claimed by this stock evidence')
    results['selection'] = 'style="bubble" defaults only; no effect= selection in any case'
    results['compositor'] = json.loads(session.hc('-j', 'version'))
    results['scope'] = ('stock-default bundled Bubble Open/translated Move/Close package draws, '
                        'categorically denied stock wake (no accepted/presented rows), ordinary independent '
                        'Resize, and denied screencopy protection on Mesa vkms')
    results['limitations'] = [
        'Private KVM guest, Mesa software GLES 3.0 and vkms; not hardware or physical-display evidence.',
        'Captures are not phase locked and do not establish visual parity, refraction provenance, '
        'protected-pixel scanout isolation, or resource retirement.',
        'Wake rows are stock plugin stderr/profile evidence only; committed-receipt wake proof '
        'belongs to the separate patched --bubble-wake control.']
    return results


def main():
    if list(Path('/dev/input').glob('event*')):
        raise RuntimeError('guest unexpectedly has input devices')
    if Path('/mnt/worker-proof').exists() or os.environ.get('HYPRLAND_PRIVATE_CONTINUATION_BODY_TEST'):
        raise RuntimeError('stock Bubble guest staged with private-host markers')
    root = Path('/mnt/bubble-stock-mode').read_text().strip()
    target = Path(root)
    require(target.is_absolute() and target.parts[:3] == ('/', 'var', 'tmp'),
            ('bubble bundled root must be the compile-time path beneath /var/tmp', root))
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.exists():
        target.symlink_to(STAGED, target_is_directory=True)
    manifest = target / 'wasm-bubble' / 'effect.json'
    require(manifest.is_file() and (target / 'wasm-bubble' / 'simulation.wasm').is_file(),
            ('staged bundled wasm-bubble package missing at compile-time root', str(manifest)))
    evidence.DrmSession = GuestDrmSession
    os.environ['HYPRIMATE_EVIDENCE_BACKEND'] = 'drm-vkms'
    output = OUT / 'bubble-stock'
    try:
        result = evidence.session_run(output, PLUGIN, None, 'native', verify,
                                      es30=True, compute=False)
        require_mesa(result, output)
        result['plugin_sha256'] = evidence.construction.digest(PLUGIN)
        result['bundled_root'] = root
        result['package_artifacts'] = {
            str(p.relative_to(STAGED.parent)): evidence.construction.digest(p)
            for p in sorted(STAGED.rglob('*')) if p.is_file()}
        evidence.save(output / 'observations.json', result)
    except Exception:
        output.mkdir(parents=True, exist_ok=True)
        (output / 'failure.txt').write_text(traceback.format_exc())
        raise
    print('HYPR_BUBBLE_STOCK_COMPLETE', flush=True)


if __name__ == '__main__':
    main()
