#!/usr/bin/env python3
"""web/tools/test_site_art.py -- the page's drawn files: the title art (title_art.py) and the controls glyphs (prompts.svg).

  python3 web/tools/test_site_art.py
"""
import os
import re
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE)
import input_prompts  # noqa: E402
import title_art  # noqa: E402

PACK = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'pack')


@unittest.skipUnless(os.path.isdir(os.path.join(PACK, 'textures')), 'no remaster pack')
class TitleArt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out = tempfile.mkdtemp()
        sys.argv = ['title_art.py', PACK, cls.out]
        title_art.main()

    def test_title(self):
        w, h, rows = title_art.read_png(os.path.join(self.out, 'title.png'))
        self.assertEqual((w, h), (640, 440))
        # every row is drawn (no strip missing): no row is the page's background all along
        background = bytes(title_art.PAGE_BACKGROUND + (255,)) * w
        self.assertFalse([y for y, r in enumerate(rows) if bytes(r) == background])
        # the right way up: the sky (top) is darker and bluer than the road (bottom)
        def mean(row):
            return [sum(row[4 * x + c] for x in range(w)) / w for c in range(3)]
        top, bottom = mean(rows[10]), mean(rows[-10])
        self.assertLess(sum(top), sum(bottom))
        self.assertGreater(top[2], top[0])

    def test_preview(self):
        w, h, rows = title_art.read_png(os.path.join(self.out, 'og.png'))
        self.assertEqual((w, h), (840, 440))
        self.assertEqual(bytes(rows[200][:4]), bytes(title_art.PAGE_BACKGROUND + (255,)))


class Prompts(unittest.TestCase):
    def test_every_glyph(self):
        svg = open(os.path.join(ROOT, 'web', 'shell', 'prompts.svg')).read()
        ids = set(re.findall(r'<symbol id="([^"]+)"', svg))
        self.assertEqual(ids, set(input_prompts.GLYPHS))
        # the glyphs the page names (site.js CONTROLS) are all in the sprite
        site = open(os.path.join(ROOT, 'web', 'shell', 'site.js')).read()
        named = set(re.findall(r"\['((?:key|pad)-[a-z0-9-]+)'", site))
        self.assertTrue(named)
        self.assertLessEqual(named, ids)


if __name__ == '__main__':
    unittest.main()
