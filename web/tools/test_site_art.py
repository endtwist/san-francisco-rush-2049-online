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

PACK = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'pack')


try:
    from PIL import Image
    import title_art  # noqa: E402  (needs Pillow)
except ImportError:
    Image = title_art = None


@unittest.skipUnless(os.path.isdir(os.path.join(PACK, 'textures')), 'no remaster pack')
@unittest.skipUnless(Image, 'title_art.py needs Pillow')
class TitleArt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out = tempfile.mkdtemp()
        sys.argv = ['title_art.py', PACK, cls.out]
        title_art.main()

    def test_title(self):
        im = Image.open(os.path.join(self.out, 'title.webp')).convert('RGB')
        w, h = im.size
        # 1600 x 1100, or the pack's own 640 x 440 without the high-resolution strips (local/)
        self.assertIn((w, h), ((1600, 1100), (640, 440)))
        # every row is drawn (no strip missing): no row is the page's background all along
        rows = im.resize((1, h), Image.BOX).getdata()
        self.assertFalse([y for y, c in enumerate(rows) if max(abs(c[i] - title_art.PAGE_BACKGROUND[i]) for i in range(3)) < 4])
        # the right way up: the sky (top) is darker and bluer than the road (bottom)
        top, bottom = rows[h // 40], rows[h - 1 - h // 40]
        self.assertLess(sum(top), sum(bottom))
        self.assertGreater(top[2], top[0])

    def test_preview(self):
        im = Image.open(os.path.join(self.out, 'og.jpg')).convert('RGB')
        self.assertIn(im.size, ((1200, 630), (840, 440)))
        corner = im.getpixel((2, im.height // 2))
        self.assertLess(max(abs(corner[i] - title_art.PAGE_BACKGROUND[i]) for i in range(3)), 6)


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
