#!/usr/bin/env python3
"""Tests of tools/remaster/menu_hd.py that need no art: pieces and pictures made from the N64 texels themselves.

  python3 tools/remaster/test_menu_hd.py
"""
import os, subprocess, sys, tempfile, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np
from PIL import Image
import menu_hd
import title_hd

SCRIPT = os.path.join(HERE, 'menu_hd.py')


def n64_texels(key):
    return Image.open(os.path.join(title_hd.N64_TEXTURES, key + '.png')).convert('RGBA')


def run(*args):
    return subprocess.run([sys.executable, SCRIPT, *args], capture_output=True, text=True)


class Pieces(unittest.TestCase):
    def piece(self, folder, record, image):
        image.save(os.path.join(folder, record.lower() + '.png'))

    def test_every_texture_of_the_record_at_8x(self):
        textures, (w, h) = menu_hd.record_textures('A1')
        self.assertEqual((w, h), (64, 64))
        whole = [t for t in textures if t[1:] == (0, 0, 64, 64)][0][0]
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'pieces'))
            self.piece(os.path.join(d, 'pieces'), 'A1', n64_texels(whole).resize((256, 256), Image.NEAREST))   # 4x in, 8x out
            r = run('--out', d, '--pieces', os.path.join(d, 'pieces'))
            self.assertEqual(r.returncode, 0, r.stderr)
            for key, x, y, tw, th in textures:
                out = Image.open(os.path.join(d, 'local', 'textures', key + '.png'))
                self.assertEqual(out.size, (tw * 8, th * 8))
            back = np.asarray(Image.open(os.path.join(d, 'local', 'textures', whole + '.png')).convert('RGB').resize((64, 64), Image.BOX), float)
            self.assertLess(np.abs(back - np.asarray(n64_texels(whole).convert('RGB'), float)).mean(), 3)

    def test_a_part_of_the_record_is_cut_at_its_place(self):
        textures, (w, h) = menu_hd.record_textures('BACKGROUND_SFX')
        parts = [t for t in textures if t[1:] != (0, 0, w, h) and menu_hd.record_palette(t[0]) == 'own']
        other = [t for t in textures if menu_hd.record_palette(t[0]) == 'other']
        whole = [t for t in textures if t[1:] == (0, 0, w, h)][0][0]
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'pieces'))
            src = n64_texels(whole).resize((w * 8, h * 8), Image.NEAREST)
            self.piece(os.path.join(d, 'pieces'), 'BACKGROUND_SFX', src)
            self.assertEqual(run('--out', d, '--pieces', os.path.join(d, 'pieces'), '--own-palette-only').returncode, 0)
            for key, x, y, tw, th in parts:
                out = np.asarray(Image.open(os.path.join(d, 'local', 'textures', key + '.png')).convert('RGB'))
                self.assertTrue((out == np.asarray(src.convert('RGB'))[y * 8:(y + th) * 8, x * 8:(x + tw) * 8]).all())
            for key, *_ in other:   # drawn with another palette: the piece's colours are not its colours
                self.assertFalse(os.path.exists(os.path.join(d, 'local', 'textures', key + '.png')), key)

    def test_flipped_or_misshapen_pieces_are_refused(self):
        textures, _ = menu_hd.record_textures('A1')
        whole = [t for t in textures if t[1:] == (0, 0, 64, 64)][0][0]
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'pieces'))
            # the A ball turned the right way up: it is stored upside down
            self.piece(os.path.join(d, 'pieces'), 'A1', n64_texels(whole).transpose(Image.FLIP_TOP_BOTTOM).resize((512, 512)))
            r = run('--out', d, '--pieces', os.path.join(d, 'pieces'))
            self.assertNotEqual(r.returncode, 0)
            self.assertIn('flipped', r.stderr)
            self.piece(os.path.join(d, 'pieces'), 'A1', n64_texels(whole).resize((500, 512)))
            r = run('--out', d, '--pieces', os.path.join(d, 'pieces'))
            self.assertIn('not a whole multiple', r.stderr)


class Pictures(unittest.TestCase):
    def test_the_backgrounds_strips_round_trip(self):
        """the N64 picture, at 8x, cut back into strips: each strip is its N64 texels at 8x (rows in the stored order)"""
        images = menu_hd.BACKGROUND_IMAGES
        strips = title_hd.picture_strips(images)
        self.assertEqual(len(strips), 35)
        pic = title_hd.n64_picture(strips, images).astype(np.uint8)
        with tempfile.TemporaryDirectory() as d:
            art = os.path.join(d, 'background.png')
            Image.fromarray(pic).resize((2560, 1760), Image.NEAREST).save(art)
            self.assertEqual(run('--out', d, '--background', art).returncode, 0)
            for key, image, y, w, h in strips:
                out = Image.open(os.path.join(d, 'local', 'textures', key + '.png')).convert('RGB')
                self.assertEqual(out.size, (w * 8, h * 8))
                small = np.asarray(out.resize((w, h), Image.NEAREST))
                self.assertTrue((small == np.asarray(n64_texels(key).convert('RGB'))).all(), key)


class Holes(unittest.TestCase):
    def test_a_picture_with_holes_keeps_them(self):
        """the menus' background: its transparent texels (the traces) stay transparent in the strips"""
        images = menu_hd.BACKGROUND_IMAGES
        strips = title_hd.picture_strips(images)
        pic = np.zeros((220, 320, 4), np.uint8)
        for key, image, y, w, h in strips:
            top, bottom = title_hd.screen_rows(y, h, 1)
            pic[top:bottom, images[image]:images[image] + w] = np.asarray(n64_texels(key))[::-1]
        with tempfile.TemporaryDirectory() as d:
            art = os.path.join(d, 'background.png')
            Image.fromarray(pic, 'RGBA').resize((2560, 1760), Image.NEAREST).save(art)
            self.assertEqual(run('--out', d, '--background', art).returncode, 0)
            for key, image, y, w, h in strips:
                out = Image.open(os.path.join(d, 'local', 'textures', key + '.png'))
                self.assertEqual(out.mode, 'RGBA')
                small = np.asarray(out.resize((w, h), Image.NEAREST))
                self.assertTrue((small[..., 3] == np.asarray(n64_texels(key))[..., 3]).all(), key)


if __name__ == '__main__':
    unittest.main()
