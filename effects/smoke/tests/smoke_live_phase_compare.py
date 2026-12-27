#!/usr/bin/env python3
"""Compare sampled Smoke rasters by their private in-band model-time tags.

Tags identify the shader raster contributing pixels, not physical presentation,
identical input history, or identical fluid state. No image-based alignment or
parity threshold is used. Invalid, obscured, and repeated tags are reported.
"""
import argparse
import bisect
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile

import numpy as np

PHASES = ('open', 'move', 'resize', 'close')
MAX_PHASE_SKEW = 1 / 120  # Half of the configured 60 Hz interval.
MAGIC = 0xd39a65c7


def marker(frame, region=None):
    """Locate one intact 48x48 marker within the known owner envelope."""
    height, width = frame.shape[:2]
    x0, y0, x1, y1 = region or (0, 0, width, height)
    x0, y0 = max(0, x0), max(0, y0)
    x1, y1 = min(width, x1), min(height, y1)
    frame = frame[y0:y1, x0:x1]
    h, w = frame.shape[:2]
    if h < 48 or w < 48:
        return None
    white = np.all(frame >= 220, axis=2)
    black = np.all(frame <= 35, axis=2)
    matches = []
    border = [(y, x) for y in range(12) for x in range(12)
              if x in (0, 11) or y in (0, 11)]
    rows = np.repeat(np.arange(1, 11), 10)
    cols = np.tile(np.arange(1, 11), 10)
    magic_bits = np.array([(MAGIC >> (i % 32)) & 1 for i in range(36)], dtype=bool)
    for flipped in (False, True):
        # Every original border predicate is applied; early predicates only
        # shrink the candidate set before the remaining indexed comparisons.
        candidates = np.ones((h - 44, w - 44), dtype=bool)
        for y, x in border[:4]:
            expected = (x + (11 - y if flipped else y)) % 2 == 0
            plane = white if expected else black
            candidates &= plane[y * 4:y * 4 + h - 44, x * 4:x * 4 + w - 44]
        ys, xs = np.nonzero(candidates)
        for y, x in border[4:]:
            expected = (x + (11 - y if flipped else y)) % 2 == 0
            plane = white if expected else black
            keep = plane[ys + y * 4, xs + x * 4]
            ys, xs = ys[keep], xs[keep]
        physical_rows = 11 - rows if flipped else rows
        for y, x in zip(ys, xs):
            positions = (y + physical_rows * 4, x + cols * 4)
            bits = white[positions]
            if (not np.all(bits | black[positions]) or
                    np.any(bits[:32] == bits[32:64]) or
                    not np.array_equal(bits[64:], magic_bits)):
                continue
            word = sum(int(bits[i]) << i for i in range(32))
            value = struct.unpack('<f', struct.pack('<I', word))[0]
            if math.isfinite(value) and 0 <= value <= 3600:
                matches.append((value, int(x), int(y)))
    if not matches:
        return None
    # Subpixel translations produce several equivalent sample positions in the
    # same cells. Distinct codes or distant locations are ambiguous, not proof.
    values = {v for v, _, _ in matches}
    xs = [x for _, x, _ in matches]
    ys = [y for _, _, y in matches]
    if len(values) != 1 or max(xs) - min(xs) > 3 or max(ys) - min(ys) > 3:
        return None
    # Include a pixel margin for fractional compositor filtering.
    return matches[0][0], (max(0, x0 + min(xs) - 4), max(0, y0 + min(ys) - 4),
                            min(width, x0 + max(xs) + 49), min(height, y0 + max(ys) + 49))


def decode(case, temporary):
    timing = json.loads((case / 'timestamps.json').read_text())
    times = timing['matched_capture_ns']
    if timing['alignment_candidates'] != 1 or not times:
        raise RuntimeError(f'capture-to-container alignment is not unique: {case}')
    width, height = timing['stream']['width'], timing['stream']['height']
    raw = temporary / (case.parent.name + '-' + case.name + '.rgb')
    with raw.open('wb') as output:
        subprocess.run(['ffmpeg', '-v', 'error', '-i', str(case / 'output.mkv'),
                        '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'],
                       stdout=output, check=True)
    if raw.stat().st_size != len(times) * width * height * 3:
        raise RuntimeError(f'decoded frame count differs from timestamp count: {case}')
    return times, np.memmap(raw, mode='r', dtype=np.uint8, shape=(len(times), height, width, 3))


def tagged(frames, times, request, region=None):
    samples, rejected, repeated = [], 0, 0
    previous = None
    for index, timestamp in enumerate(times):
        if timestamp < request:
            continue
        tag = marker(frames[index], region)
        if tag is None:
            rejected += 1
            continue
        value, box = tag
        if previous is not None and value < previous:
            raise RuntimeError(f'decoded phase decreased at frame {index}: {previous} -> {value}')
        if previous is not None and value == previous:
            repeated += 1
            continue
        previous = value
        samples.append((value, index, box))
    return samples, {'unique': len(samples), 'repeated': repeated, 'missing_or_corrupt': rejected}

def owner_envelope(route, phase):
    phases = route['phases']
    geometries = {'open': [phases['open']['settled_client']],
                  'move': [route['motion_start'], phases['move']['settled_client']],
                  'resize': [phases['move']['settled_client'], phases['resize']['settled_client']],
                  'close': [phases['resize']['settled_client']]}[phase]
    return (min(g['at'][0] for g in geometries) - 8,
            min(g['at'][1] for g in geometries) - 8,
            max(g['at'][0] + g['size'][0] for g in geometries) + 8,
            max(g['at'][1] + g['size'][1] for g in geometries) + 8)


def pairs(native, package):
    times = [sample[0] for sample in package]
    result = []
    last = -1
    for sample in native:
        pos = bisect.bisect_left(times, sample[0])
        choices = [j for j in (pos - 1, pos) if 0 <= j < len(times)]
        if not choices:
            continue
        nearest = min(choices, key=lambda j: abs(times[j] - sample[0]))
        if abs(times[nearest] - sample[0]) <= MAX_PHASE_SKEW and nearest > last:
            result.append((sample, nearest))
            last = nearest
    return result


def mean_excluding(difference, first, second):
    """Mean over RGB pixels outside the union of two in-frame rectangles."""
    total = int(difference.sum(dtype=np.int64))
    excluded = 0
    for x1, y1, x2, y2 in (first, second):
        total -= int(difference[y1:y2, x1:x2].sum(dtype=np.int64))
        excluded += (x2 - x1) * (y2 - y1)
    x1, y1 = max(first[0], second[0]), max(first[1], second[1])
    x2, y2 = min(first[2], second[2]), min(first[3], second[3])
    if x1 < x2 and y1 < y2:
        total += int(difference[y1:y2, x1:x2].sum(dtype=np.int64))
        excluded -= (x2 - x1) * (y2 - y1)
    height, width = difference.shape[:2]
    return total / ((height * width - excluded) * difference.shape[2])


def metrics(native, package, native_frames, package_frames, shift):
    means, phase_delta = [], []
    for sample, nearest in pairs(native, package):
        # Use the same native frames for both controls and the primary result.
        if nearest == 0 or nearest + 1 == len(package):
            continue
        j = nearest + shift
        if not 0 <= j < len(package):
            continue
        other = package[j]
        difference = np.subtract(native_frames[sample[1]], package_frames[other[1]], dtype=np.int16)
        np.abs(difference, out=difference)
        means.append(mean_excluding(difference, sample[2], other[2]))
        phase_delta.append(other[0] - sample[0])
    if not means:
        return {'samples': 0}
    return {'samples': len(means), 'mean_abs_rgb': float(np.mean(means)),
            'median_frame_mean': float(np.median(means)), 'worst_frame_mean': max(means),
            'first_third_mean': float(np.mean(means[:max(1, len(means) // 3)])),
            'last_third_mean': float(np.mean(means[-max(1, len(means) // 3):])),
            'phase_delta_s_min': min(phase_delta), 'phase_delta_s_max': max(phase_delta)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('evidence', type=Path)
    parser.add_argument('--phase', choices=PHASES, help='compare one phase only (default: all)')
    args = parser.parse_args()
    root = args.evidence
    result = json.loads((root / 'result.json').read_text())
    routes = {name: result['sessions'][name]['routes'][0] for name in ('native', 'package')}
    summary = {'method': 'nearest actual tagged shader time; fixed adjacent unique-phase controls',
               'max_phase_skew_s': MAX_PHASE_SKEW,
               'limitations': ['Not a presentation or scene-ownership receipt.',
                               'Model time does not prove identical input or fluid history.',
                               'Seed, per-frame geometry and update ordinal are not encoded in the marker.',
                               'Marker-covered pixels are excluded; no parity threshold is applied.'],
               'phases': {}}
    with tempfile.TemporaryDirectory(prefix='smoke-live-compare-') as directory:
        for phase in ((args.phase,) if args.phase else PHASES):
            nt, nf = decode(root / 'native' / 'native' / phase, Path(directory))
            pt, pf = decode(root / 'package' / 'package' / phase, Path(directory))
            if nf.shape[1:] != pf.shape[1:]:
                raise RuntimeError(f'capture geometry mismatch: {phase}')
            nr = routes['native']['phases'][phase]['request_monotonic_ns']
            pr = routes['package']['phases'][phase]['request_monotonic_ns']
            native_region = owner_envelope(routes['native'], phase)
            package_region = owner_envelope(routes['package'], phase)
            native, native_counts = tagged(nf, nt, nr, native_region)
            package, package_counts = tagged(pf, pt, pr, package_region)
            matched = pairs(native, package)
            summary['phases'][phase] = {
                'native': native_counts, 'package': package_counts,
                'native_owner_envelope': native_region, 'package_owner_envelope': package_region,
                'unmatched_native': len(native) - len(matched),
                'controls': {str(offset): metrics(native, package, nf, pf, offset)
                             for offset in (-1, 0, 1)}}
            del nf, pf
            for route in ('native', 'package'):
                (Path(directory) / (route + '-' + phase + '.rgb')).unlink()
    output = root / (f'phase-comparison-{args.phase}.json' if args.phase else 'phase-comparison.json')
    output.write_text(json.dumps(summary, indent=2) + '\n')
    print(output)


if __name__ == '__main__':
    main()
