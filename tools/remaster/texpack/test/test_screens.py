#!/usr/bin/env python3
"""Checks of tools/remaster/texpack/screens.py and the screens set in texpack.py (no disc data needed)."""
import json, os, sys, tempfile, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
import numpy as np
import screens, texpack


class Capture(unittest.TestCase):
    def test_keys_that_come_and_go_are_animated(self):
        frames = [{'A': {1}, 'B': {1}, 'F': {1}}, {'A': {1}, 'C': {0}, 'F': {1}}, {'A': {1}, 'B': {1}, 'F': {1}}]
        stable, blinking = screens.split_stable(frames, skip={'F'})
        self.assertEqual(stable, {'A'})
        self.assertEqual(blinking, {'B', 'C'})

    def test_frame_keys_reads_the_draws(self):
        d = {'textures': [{'key': 'K0'}, {'key': 'K1'}],
             'draws': [{'kind': 1, 'tex': [0]}, {'kind': 0, 'tex': [0, 1]}, {'kind': 2}]}
        with tempfile.NamedTemporaryFile('w', suffix='.json', delete=False) as f:
            json.dump(d, f)
        self.assertEqual(screens.frame_keys(f.name), {'K0': {0, 1}, 'K1': {0}})
        os.remove(f.name)

    def test_manifest_and_table(self):
        names = [s for s, _, _, _ in screens.manifest()]
        self.assertEqual(len(names), len(set(names)))
        t = screens.table()
        self.assertEqual(t['screens'], names)
        for k, row in t['textures'].items():
            self.assertTrue(os.path.exists(os.path.join(screens.TEXTURES, k + '.png')), k)
            self.assertTrue(set(row['screens']) <= set(names))
        # none of them is a venue key: texpack's venues own those
        self.assertFalse(set(t['textures']) & screens.venue_keys())


class Flipbooks(unittest.TestCase):
    def test_frames_in_memory_order_with_gaps(self):
        info = {'A': (32, 32, 0, 2, 0x1000), 'B': (32, 32, 0, 2, 0x1800), 'C': (32, 32, 0, 2, 0x2000),
                'D': (16, 16, 0, 2, 0x5000), 'E': (16, 16, 0, 2, 0x5400), 'F': (16, 16, 0, 2, 0x5C00),
                'G': (64, 8, 0, 2, 0x9000)}
        books = {tuple(b['keys']): b['complete'] for b in screens.flipbooks(set(info), info)}
        self.assertEqual(books[('A', 'B', 'C')], True)
        self.assertEqual(books[('D', 'E', 'F')], False)     # a frame at 0x5800 was not seen
        self.assertNotIn(('G',), books)                      # one key alone: no flipbook

    def test_whole_or_nothing(self):
        t = {'flipbooks': [{'keys': ['A', 'B'], 'stride': 1, 'complete': True},
                           {'keys': ['C', 'D'], 'stride': 1, 'complete': True}]}
        orig = screens.table
        screens.table = lambda: t
        try:
            sel = {'A': ('a', None), 'B': ('b', None), 'C': ('c', None), 'D': (None, 'unmatched')}
            report = texpack.whole_flipbooks(sel)
        finally:
            screens.table = orig
        self.assertEqual(sel['A'][1], None)
        self.assertEqual(sel['C'][1], 'animated')
        self.assertEqual([r[1] for r in report], [True, False])


class ScreensVenue(unittest.TestCase):
    def test_only_front_end_sets(self):
        index = {'dc/TRACK1/a.png': dict(origin='dc', set='TRACK1'), 'dc/FE_HUD/b.png': dict(origin='dc', set='FE_HUD'),
                 'arcade/FE_SELECT/c.png': dict(origin='arcade', set='FE_SELECT')}
        first, rest = texpack.venue_sets(texpack.SCREENS, index)
        self.assertEqual(first, [('arcade', 'FE_SELECT'), ('dc', 'FE_HUD')])
        self.assertEqual(rest, [])
        _, track_rest = texpack.venue_sets('track2', index)
        self.assertNotIn(('dc', 'FE_HUD'), track_rest)

    def test_bleed_keeps_alpha(self):
        img = np.zeros((4, 4, 4), np.uint8)
        img[1:3, 1:3] = (200, 100, 50, 255)
        out = texpack.bleed_rgb(img)
        self.assertTrue((out[..., 3] == img[..., 3]).all())
        self.assertTrue((out[..., :3] == (200, 100, 50)).all())

    def test_opaque_key_hides_see_through_colour(self):
        # an opaque N64 key: the source's see-through texels take the N64's texels there, never their stored colour
        n64 = np.zeros((2, 2, 4), np.uint8)
        n64[...] = (40, 80, 120, 255)
        img = np.zeros((4, 4, 4), np.uint8)
        img[...] = (255, 0, 255, 0)              # magenta, hidden
        img[:, :2] = (10, 20, 30, 255)
        out = texpack.opaque_over_hidden(img, n64)
        self.assertTrue((out[..., 3] == 255).all())
        self.assertTrue((out[:, :2, :3] == (10, 20, 30)).all())
        self.assertTrue((out[:, 2:, :3] == (40, 80, 120)).all())
        self.assertEqual(texpack.hidden_colour_texels(img, n64), 8)

    def test_opaque_key_all_see_through_takes_n64(self):
        n64 = np.zeros((2, 2, 4), np.uint8)
        n64[...] = (40, 80, 120, 255)
        img = np.zeros((4, 4, 4), np.uint8)
        img[...] = (255, 0, 255, 0)
        out = texpack.opaque_over_hidden(img, n64)
        self.assertTrue((out[..., :3] == (40, 80, 120)).all())
        self.assertTrue((out[..., 3] == 255).all())


if __name__ == '__main__':
    unittest.main()
