#!/usr/bin/env python3
"""Checks of the screens set by name: n64res (records, keys, the game's animation tables) and byname (placement, the key
mapping, the colour fit). Uses the repository's own resources only, no disc data."""
import os, sys, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
import numpy as np
import cv2
import byname, matcher, n64res, screens


class N64Resources(unittest.TestCase):
    def test_named_keys_are_their_records(self):
        """Every key named with its own palette is the record's texels there, hashed as the renderer does."""
        rows = screens.table()['textures']
        named = [(k, r) for k, r in rows.items() if r.get('n64', {}).get('palette') == 'own']
        self.assertGreater(len(named), 200)
        for k, r in named:
            rec = n64res.find_record(r['n64']['resource'], r['n64']['record'])
            self.assertEqual(n64res.key_at(rec, r['params'], r['n64']['x'], r['n64']['y']), k)

    def test_animation_tables(self):
        a = n64res.animations()
        self.assertEqual(a['explosion'], (61, ['EXP%02d' % i for i in range(1, 31)]))
        self.assertEqual(a['smoke'][1], ['SMOKENEW_%02d' % i for i in range(1, 9)])
        self.assertEqual(a['splash'][1], ['SPLASH%02d' % i for i in range(1, 9)])
        for resource, frames in a.values():
            for f in frames:
                self.assertIsNotNone(n64res.find_record(resource, f), f)

    def test_animations_are_whole_flipbooks(self):
        """A captured frame of an animation brings all its frames into the table, as one complete flipbook."""
        t = screens.table()
        for book in t['flipbooks']:
            if 'effect' in book:
                _, frames = n64res.animations()[book['effect']]
                self.assertTrue(book['complete'])
                self.assertEqual([t['textures'][k]['n64']['record'] for k in book['keys']], frames)

    def test_other_palette(self):
        rec = next(r for r in n64res.records((54,)) if r.name == 'BUTTON')
        v = rec.values()[4:12, 8:24]
        recoloured = n64res.to_rgba(v, n64res.KIND_CI_RGBA, 8, [(i * 37 % 65536) | 1 for i in range(256)])
        params = dict(fmt=2, siz=1, w=16, h=8, mode_s=2, mode_t=2, tlut=2)
        self.assertEqual(n64res.find_other_palette(rec, recoloured, params)[1], 4)

    def test_stem(self):
        self.assertEqual(n64res.stem('BACKGROUND_A'), 'BACKGROUND')
        self.assertEqual(n64res.stem('BACKGROUND2_B'), 'BACKGROUND')
        self.assertEqual(n64res.stem('CURSOR_B'), 'CURSOR')
        self.assertEqual(n64res.stem('EXP01'), 'EXP01')


def picture(h, w, seed=1):
    rng = np.random.default_rng(seed)
    small = rng.integers(0, 255, (h // 4 + 1, w // 4 + 1, 3)).astype(np.uint8)
    rgb = cv2.resize(small, (w, h), interpolation=cv2.INTER_CUBIC)
    return np.dstack([rgb, np.full((h, w), 255, np.uint8)])


class Placement(unittest.TestCase):
    def test_oriented_rect_matches_orient(self):
        a = np.arange(6 * 10).reshape(6, 10, 1)
        for o in matcher.ORIENTATIONS:
            x, y, w, h, W, H = byname.oriented_rect(2, 1, 4, 3, 10, 6, o)
            self.assertTrue(np.array_equal(matcher.orient(a[1:4, 2:6], o), matcher.orient(a, o)[y:y + h, x:x + w]), o)

    def test_record_found_at_2x_in_a_padded_flipped_source(self):
        rec = picture(32, 48)
        big = cv2.resize(rec, (96, 64), interpolation=cv2.INTER_CUBIC)
        src = np.zeros((128, 128, 4), np.uint8)
        src[10:74, 20:116] = big[::-1]
        p = byname.place(rec, src)
        self.assertEqual((p['orient'], p['sx'], p['x'], p['y'], p['cw'], p['ch']), ('fy', 2.0, 20, 10, 96, 64))
        self.assertGreater(p['cc'], 0.9)

    def test_key_cut_from_the_record(self):
        rec = picture(32, 48, seed=2)
        src = cv2.resize(rec, (96, 64), interpolation=cv2.INTER_CUBIC)
        p = dict(byname.place(rec, src), source='dc/X/000_X.png', ok=True, why=None, colour=None)

        class Rec:
            resource, name, w, h = 54, 'X', 48, 32
        c = byname.key_candidate(p, Rec, {'x': 16, 'y': 8}, rec[8:24, 16:48], src)
        self.assertTrue(c['ok'], c)
        self.assertEqual((c['x'], c['y'], c['cw'], c['ch']), (32, 16, 64, 32))

    def test_colour_fit_recolours(self):
        n64 = picture(16, 16, seed=3)
        swapped = n64[..., [2, 0, 1, 3]]
        err, matrix = byname.colour_check(n64, swapped)
        self.assertIsNotNone(matrix)
        self.assertLess(err, 1.0)
        self.assertLess(np.abs(byname.recolour(swapped, matrix).astype(int) - n64).max(), 3)


if __name__ == '__main__':
    unittest.main()
