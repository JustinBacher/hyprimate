import struct
import unittest

import numpy as np

import smoke_live_phase_compare as compare


def image(value, *, flipped=False, legacy=False, bad_magic=False):
    bits = struct.unpack('<I', struct.pack('<f', value))[0]
    pixels = np.full((80, 100, 3), 90, dtype=np.uint8)
    side = 10 if legacy else 12
    inner = side - 2
    for row in range(side):
        for col in range(side):
            if row in (0, side - 1) or col in (0, side - 1):
                white = (row + col) % 2 == 0
            else:
                bit = (row - 1) * inner + col - 1
                word = (compare.MAGIC ^ int(bad_magic)) if bit >= 64 else bits
                white = bool((word >> (bit % 32)) & 1) != (32 <= bit < 64)
            y = side - 1 - row if flipped else row
            pixels[12 + 4*y:16 + 4*y, 20 + 4*col:24 + 4*col] = 255 if white else 0
    return pixels


class MarkerComparisonTests(unittest.TestCase):
    def test_decodes_raster_both_orientations_and_rejects_corruption(self):
        for flipped in (False, True):
            pixels = image(1.25, flipped=flipped)
            result = compare.marker(pixels)
            self.assertIsNotNone(result)
            self.assertEqual(result[0], 1.25)
            # Damage one data cell, including all possible center samples.
            pixels[16:20, 24:28] = 127
            self.assertIsNone(compare.marker(pixels))

    def test_rejects_old_complement_code_and_bad_magic(self):
        value = struct.unpack('<f', struct.pack('<I', 0x44444444))[0]
        self.assertIsNone(compare.marker(image(value, legacy=True)))
        self.assertIsNone(compare.marker(image(value, bad_magic=True)))
        self.assertIsNone(compare.marker(image(1.25), (0, 0, 48, 48)))

    def test_rejects_two_distinct_marker_locations(self):
        frame = np.full((80, 200, 3), 90, dtype=np.uint8)
        frame[:, :100] = image(1.25)
        frame[:, 100:] = image(1.25)
        self.assertIsNone(compare.marker(frame))
        self.assertEqual(compare.marker(frame, (0, 0, 100, 80))[0], 1.25)

    def test_masked_means_match_pixel_mask_for_rectangle_unions(self):
        difference = np.arange(8 * 9 * 3, dtype=np.int16).reshape(8, 9, 3)
        boxes = [((0, 0, 2, 2), (6, 5, 9, 8)),
                 ((1, 1, 6, 6), (3, 3, 8, 7)),
                 ((1, 1, 8, 7), (2, 2, 4, 4)),
                 ((1, 1, 3, 4), (3, 1, 5, 4))]
        for first, second in boxes:
            with self.subTest(first=first, second=second):
                valid = np.ones(difference.shape[:2], dtype=bool)
                for x1, y1, x2, y2 in (first, second):
                    valid[y1:y2, x1:x2] = False
                self.assertEqual(compare.mean_excluding(difference, first, second),
                                 float(difference[valid].mean()))

    def test_rejects_repeated_old_clock_after_progress(self):
        frames = np.stack([image(0.0), image(1.0), image(0.0)])
        with self.assertRaisesRegex(RuntimeError, 'phase decreased'):
            compare.tagged(frames, list(range(3)), 0)

    def test_repeated_times_and_adjacent_phase_controls(self):
        values = [1.0, 1.0, 1.02, 1.04]
        frames = np.stack([image(value) for value in values])
        samples, counts = compare.tagged(frames, list(range(4)), 0)
        self.assertEqual(counts['repeated'], 1)
        self.assertEqual([item[0] for item in samples], [float(np.float32(x)) for x in (1.0, 1.02, 1.04)])
        base = compare.metrics(samples, samples, frames, frames, 0)
        before = compare.metrics(samples, samples, frames, frames, -1)
        after = compare.metrics(samples, samples, frames, frames, 1)
        self.assertEqual(base['samples'], 1)
        self.assertEqual(base['mean_abs_rgb'], 0)
        self.assertEqual(before['samples'], 1)
        self.assertLess(before['phase_delta_s_max'], 0)
        self.assertEqual(after['samples'], 1)
        self.assertGreater(after['phase_delta_s_min'], 0)

if __name__ == '__main__':
    unittest.main()
