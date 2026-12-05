#!/usr/bin/env python3
"""Tests of tools/remaster/trackpics.py: pictures made from the N64 texels themselves, and the committed art against the pack.

  python3 tools/remaster/test_trackpics.py
"""
import os, subprocess, sys, tempfile, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np
from PIL import Image
import trackpics
import n64res   # trackpics put texpack/ on the path

SCRIPT = os.path.join(HERE, 'trackpics.py')
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
ART = os.path.join(ROOT, 'remaster-art', 'trackpics', 'final-8x')
PACK = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'pack')


def run(*args):
    return subprocess.run([sys.executable, SCRIPT, *args], capture_output=True, text=True)


def upright_n64(name, scale=8):
    """the record's texels the way the player sees them (flipped), at scale"""
    rgba = n64res.find_record(trackpics.RESOURCE, name).rgba()[::-1]
    return Image.fromarray(np.ascontiguousarray(rgba), 'RGBA').resize((128 * scale, 128 * scale), Image.NEAREST)


class Keys(unittest.TestCase):
    def test_tpic1s_computed_keys_are_the_tables(self):
        params, table = trackpics.strip_params()
        self.assertEqual(len(table), 8)
        self.assertEqual(dict(trackpics.record_strips('TPIC1', params)), table)

    def test_every_preview_has_8_strips_of_its_own(self):
        params, _ = trackpics.strip_params()
        keys = [k for n in trackpics.RECORDS for _, k in trackpics.record_strips(n, params)]
        self.assertEqual(len(trackpics.RECORDS), 19)
        self.assertEqual(len(keys), 152)
        self.assertEqual(len(set(keys)), 152)


class Strips(unittest.TestCase):
    def test_each_strip_is_its_n64_texels_at_8x_in_the_stored_order(self):
        params, _ = trackpics.strip_params()
        with tempfile.TemporaryDirectory() as d:
            art = os.path.join(d, 'art')
            os.makedirs(art)
            for name in ('TPIC3', 'SPIC1', 'DPIC8'):
                upright_n64(name, 8).save(os.path.join(art, name + '.png'))
            r = run('--art', art, '--out', d)
            self.assertEqual(r.returncode, 0, r.stderr)
            for name in ('TPIC3', 'SPIC1', 'DPIC8'):
                stored = n64res.find_record(trackpics.RESOURCE, name).rgba()
                for y, key in trackpics.record_strips(name, params):
                    out = Image.open(os.path.join(d, 'local', 'textures', key + '.png'))
                    self.assertEqual((out.mode, out.size), ('RGBA', (1024, 128)))
                    small = np.asarray(out.resize((128, 16), Image.BOX)).astype(int)
                    n64 = stored[y:y + 16].astype(int)
                    self.assertTrue((small[..., 3] == n64[..., 3]).all(), (name, y))
                    opaque = n64[..., 3] > 0
                    self.assertLess(np.abs(small[..., :3][opaque] - n64[..., :3][opaque]).max(), 3, (name, y))

    def test_a_picture_in_the_stored_order_or_of_another_record_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            art = os.path.join(d, 'art')
            os.makedirs(art)
            upright_n64('TPIC2').transpose(Image.FLIP_TOP_BOTTOM).save(os.path.join(art, 'TPIC2.png'))
            r = run('--art', art, '--out', d)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn('does not match', r.stderr)
            os.remove(os.path.join(art, 'TPIC2.png'))
            upright_n64('DPIC1').save(os.path.join(art, 'TPIC2.png'))
            self.assertNotEqual(run('--art', art, '--out', d).returncode, 0)
            upright_n64('TPIC2').resize((1000, 1000)).save(os.path.join(art, 'TPIC2.png'))
            self.assertIn('not a whole multiple', run('--art', art, '--out', d).stderr)


class CommittedArt(unittest.TestCase):
    """remaster-art/trackpics/final-8x and the repository's pack (Rush2049-Mac/Resources/pack/local) agree"""

    def setUp(self):
        if not os.path.isdir(ART):
            self.skipTest('no ' + ART + ' (the pictures are not committed yet)')

    def test_the_packs_strips_are_the_committed_pictures(self):
        params, _ = trackpics.strip_params()
        for name in trackpics.RECORDS:
            path = os.path.join(ART, name + '.png')
            self.assertTrue(os.path.exists(path), path)
            pic = np.asarray(Image.open(path).convert('RGBA'))
            self.assertEqual(pic.shape, (1024, 1024, 4))
            stored = pic[::-1]
            for y, key in trackpics.record_strips(name, params):
                strip = np.asarray(Image.open(os.path.join(PACK, 'local', 'textures', key + '.png')).convert('RGBA'))
                self.assertTrue((strip == stored[y * 8:(y + 16) * 8]).all(), (name, y, key))

    def test_the_committed_pictures_are_upright_with_the_discs_alpha(self):
        for name in trackpics.RECORDS:
            pic = Image.open(os.path.join(ART, name + '.png'))
            flipped, as_is = trackpics.check(name, pic)
            self.assertGreater(flipped, trackpics.MIN_CORRELATION, name)
            self.assertLess(as_is, flipped, name)
            alpha = np.asarray(pic.convert('RGBA'))[..., 3].astype(np.float32).reshape(128, 8, 128, 8).mean((1, 3))
            n64 = n64res.find_record(trackpics.RESOURCE, name).rgba()[::-1, :, 3]
            self.assertGreater(alpha[n64 > 0].mean(), 250, name)
            self.assertLess(alpha[n64 == 0].mean(), 10, name)


if __name__ == '__main__':
    unittest.main()
