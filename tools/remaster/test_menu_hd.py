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


class Wide(unittest.TestCase):
    def test_each_backgrounds_wide_picture_goes_under_its_own_key(self):
        """--wide under the menus' background's first strip, --wide2 under the track-select background's (the renderers look a
        wide picture up by the keys of the background they cover)"""
        with tempfile.TemporaryDirectory() as d:
            for name in ('menu', 'track'):
                Image.new('RGBA', (48, 20), (0, 0, 49, 255)).save(os.path.join(d, name + '.png'))
                with open(os.path.join(d, name + '.cover'), 'w') as f:
                    f.write('picture 10 0 28 20 rows 1 look 0 layers 1\n')
            r = run('--out', d, '--wide', os.path.join(d, 'menu.png'), '--wide2', os.path.join(d, 'track.png'))
            self.assertEqual(r.returncode, 0, r.stderr)
            for images in (menu_hd.BACKGROUND_IMAGES, menu_hd.BACKGROUND2_IMAGES):
                key = title_hd.picture_strips(images)[0][0]
                for ext in ('.png', '.cover'):
                    self.assertTrue(os.path.exists(os.path.join(d, 'local', 'wide', key + ext)), key + ext)
            self.assertNotEqual(title_hd.picture_strips(menu_hd.BACKGROUND_IMAGES)[0][0],
                                title_hd.picture_strips(menu_hd.BACKGROUND2_IMAGES)[0][0])

    def test_the_track_select_picture_keeps_its_holes(self):
        """BACKGROUND2: its transparent texels (the coastline, the freeways, the callouts) stay transparent in the strips"""
        images = menu_hd.BACKGROUND2_IMAGES
        strips = title_hd.picture_strips(images)
        self.assertEqual(len(strips), 35)
        pic = np.zeros((220, 320, 4), np.uint8)
        for key, image, y, w, h in strips:
            top, bottom = title_hd.screen_rows(y, h, 1)
            pic[top:bottom, images[image]:images[image] + w] = np.asarray(n64_texels(key))[::-1]
        with tempfile.TemporaryDirectory() as d:
            art = os.path.join(d, 'background2.png')
            Image.fromarray(pic, 'RGBA').resize((2560, 1760), Image.NEAREST).save(art)
            self.assertEqual(run('--out', d, '--background2', art).returncode, 0)
            for key, image, y, w, h in strips:
                out = Image.open(os.path.join(d, 'local', 'textures', key + '.png'))
                self.assertEqual(out.mode, 'RGBA')
                small = np.asarray(out.resize((w, h), Image.NEAREST))
                self.assertTrue((small[..., 3] == np.asarray(n64_texels(key))[..., 3]).all(), key)


class TrackMapArt(unittest.TestCase):
    """the committed redraw (tools/remaster/trackmap.py render) against the N64 picture it redraws"""
    ART = os.path.join(title_hd.ROOT, 'remaster-art', 'menu')

    def n64(self):
        images = menu_hd.BACKGROUND2_IMAGES
        pic = np.zeros((220, 320, 4), np.uint8)
        for key, image, y, w, h in title_hd.picture_strips(images):
            top, bottom = title_hd.screen_rows(y, h, 1)
            pic[top:bottom, images[image]:images[image] + w] = np.asarray(n64_texels(key))[::-1]
        return pic

    def test_the_4x3_picture_is_the_n64_picture_at_8x(self):
        path = os.path.join(self.ART, 'background2.png')
        if not os.path.exists(path):
            self.skipTest('no ' + path)
        art = Image.open(path)
        self.assertEqual(art.size, (2560, 1760))
        self.assertEqual(art.mode, 'RGBA')
        a = np.asarray(art).astype(np.float32)
        n = self.n64().astype(np.float32)
        # the holes where the N64's are: the art's alpha box-filtered to the texel grid against the N64's transparent texels
        cov = 1.0 - a[..., 3].reshape(220, 8, 320, 8).mean((1, 3)) / 255.0
        holes = n[..., 3] == 0
        self.assertGreater(cov[holes].mean(), 0.55)
        self.assertLess(cov[~holes].mean(), 0.05)
        # the colours: the opaque texels' mean colour within a few levels of the N64's, the ground (top right, navy) exact
        small = a[..., :3].reshape(220, 8, 320, 8, 3).mean((1, 3))
        solid = ~holes & (cov < 0.02)
        self.assertLess(np.abs(small[solid].mean(0) - n[..., :3][solid].mean(0)).max(), 6.0)
        self.assertLess(np.abs(small[5:15, 140:180] - n[5:15, 140:180, :3]).max(), 3.0)

    def test_the_wide_picture_holds_the_4x3_picture(self):
        path = os.path.join(self.ART, 'wide', 'background2.png')
        if not os.path.exists(path):
            self.skipTest('no ' + path)
        cover = open(os.path.splitext(path)[0] + '.cover').read().split()
        x, y, w, h = (float(v) for v in cover[1:5])
        self.assertEqual(cover[-2:], ['layers', '1'])
        wide = Image.open(path).convert('RGBA')
        self.assertGreaterEqual(wide.size[0] / wide.size[1], 2.39)
        mid = np.asarray(wide.crop((int(x), int(y), int(x + w), int(y + h))).resize((320, 220), Image.BOX)).astype(np.float32)
        n = self.n64().astype(np.float32)
        solid = n[..., 3] > 0
        self.assertLess(np.abs(mid[..., :3][solid] - n[..., :3][solid]).mean(), 12.0)


if __name__ == '__main__':
    unittest.main()
