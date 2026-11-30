#!/usr/bin/env python3
"""Tests of tools/remaster/car_models.py and car_paint.py that need no disc: paint maps, GLB layout, normals.

  python3 tools/remaster/test_car_models.py
"""
import json, os, struct, sys, tempfile, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import car_models, car_paint


def read_glb(path):
    data = open(path, 'rb').read()
    magic, version, total = struct.unpack_from('<III', data, 0)
    length, kind = struct.unpack_from('<II', data, 12)
    return magic, version, total, len(data), json.loads(data[20:20 + length]), kind


class PaintMaps(unittest.TestCase):
    def test_palette_slots_and_ramp_shades(self):
        self.assertEqual([car_paint.palette_slot(i) for i in (31, 32, 63, 64, 95, 96, 126, 127)], [0, 1, 1, 2, 2, 3, 3, 0])
        self.assertEqual(car_paint.palette_shade(32), 1.0)
        self.assertEqual(car_paint.palette_shade(33), 1.0)                     # lerp ratio 0: the colour itself
        self.assertAlmostEqual(car_paint.palette_shade(35), (255 - 16) / 256)  # two steps of 8 toward black
        self.assertEqual(car_paint.palette_shade(10), 1.0)

    def test_fit_separates_paint_from_fixed_detail(self):
        paints = np.array([[0.9, 0.1, 0.1], [0.1, 0.1, 0.9], [0.1, 0.8, 0.1]])
        a_true = np.array([1.0, 0.5, 0.0, 0.0])
        fixed_true = np.array([[0, 0, 0], [0, 0, 0], [0.8, 0.8, 0.8], [0.1, 0.1, 0.1]])
        stacks = a_true[None, :, None] * paints[:, None, :] + fixed_true[None]
        a, fixed, varying, P = car_paint.fit_paint(np.repeat(stacks, 8, 1))
        np.testing.assert_array_equal(varying[::8], [True, True, False, False])
        np.testing.assert_allclose((a[::8, None] * P[0] + fixed[::8])[:2], stacks[0, :2], atol=1e-6)
        np.testing.assert_allclose(fixed[::8][2:], fixed_true[2:])

    def test_compose_adds_weighted_colours(self):
        fixed = np.zeros((1, 2, 4), np.uint8); fixed[..., 3] = 200; fixed[0, 1, :3] = 40
        weights = np.zeros((1, 2, 3), np.uint8); weights[0, 0] = [255, 0, 0]; weights[0, 1] = [0, 128, 0]
        out = car_paint.compose(fixed, weights, [[200, 10, 10], [100, 100, 100], [0, 0, 0]])
        np.testing.assert_array_equal(out[0, 0], [200, 10, 10, 200])
        np.testing.assert_array_equal(out[0, 1], [90, 90, 90, 200])

    def test_dark_glass_loses_colour_keeps_lightness(self):
        blue = np.array([[20.0, 30.0, 90.0]] * 40)
        out = car_paint.fixed_to_n64(blue, blue, np.zeros((40, 3)), 10.0)
        self.assertIsNotNone(out)
        self.assertLess(np.ptp(out[0]), 3)                                   # grey
        self.assertAlmostEqual(car_paint.lab(out)[0, 0], car_paint.lab(blue)[0, 0], delta=1.5)
        self.assertIsNone(car_paint.fixed_to_n64(blue, blue, blue, 10.0))    # alike: kept

    def test_lab_round_trip(self):
        rgb = np.array([[230.0, 0, 0], [12, 200, 90], [128, 128, 128]])
        np.testing.assert_allclose(car_paint.lab_to_rgb(car_paint.lab(rgb)), rgb, atol=0.5)

    def test_regions_split_at_colour_edges(self):
        img = np.zeros((8, 8, 3), np.uint8); img[:, 4:] = 255
        labels = car_paint.regions(img)
        self.assertEqual(len(np.unique(labels)), 2)
        self.assertNotEqual(labels[0, 0], labels[0, 7])

    def test_designs_group_recolours_not_new_art(self):
        def livery(colour, art):
            img = np.zeros((16, 16, 4), np.uint8); img[..., 3] = 255
            img[:, :8, :3] = colour                       # the paint
            img[:, 8:, :3] = 230                          # white detail
            if art:
                img[4:12, 2:6, :3] = 10                   # a decal only one paint job has
            return {'T': img}
        liveries = {'base': livery([230, 200, 0], False), 'PJ1': livery([20, 20, 230], False), 'PJ2': livery([230, 0, 0], True)}
        self.assertEqual(car_paint.design_family(liveries, 'T'), [['base', 'PJ1'], ['PJ2']])

    def _fix_arrays(self, w=8, h=4):
        n = w * h
        return dict(rgb=np.full((n, 3), 120.0), height=np.arange(n, dtype=float) // w, varying=np.zeros(n, bool),
                    slot_n64=np.full(n, car_paint.SLOT_PRIMARY), n64_rgb=np.zeros((n, 3)), slot=np.full(n, 1),
                    source=np.full(n, 1), bake=np.zeros((n, 3)), mix=np.zeros((n, 3)))

    def _apply(self, fix, arrays, w=8, h=4):
        return fix.apply(w, h, arrays['rgb'], arrays['height'], arrays['varying'], arrays['slot_n64'], arrays['n64_rgb'],
                         arrays['slot'], arrays['source'], arrays['bake'], arrays['mix'])

    def test_fix_selects_by_rect_and_height(self):
        t = self._fix_arrays()
        sel = self._apply(car_paint.PaintFix('T', 'test', rect=(2, 0, 4, 4), size=(8, 4), below=1.0, slot='third'), t)
        self.assertEqual(sorted(np.nonzero(sel)[0]), [2, 3, 10, 11])                     # columns 2-3, rows 0-1
        self.assertTrue((t['slot'][sel] == car_paint.SLOT_THIRD).all() and (t['source'][sel] == 2).all())
        self.assertEqual(t['slot'][0], 1)
        with self.assertRaises(ValueError):                                              # measured on another size
            self._apply(car_paint.PaintFix('T', 'test', rect=(0, 0, 1, 1), size=(16, 4), unpainted=True), t)

    def test_fix_hue_unpainted_and_colour(self):
        t = self._fix_arrays()
        t['rgb'][:4] = [200, 20, 20]                                                     # a red light
        sel = self._apply(car_paint.PaintFix('T', 'light', hue=(330, 60), min_chroma=30, unpainted=True), t)
        self.assertEqual(list(np.nonzero(sel)[0]), [0, 1, 2, 3])
        self.assertTrue((t['slot'][:4] == car_paint.SLOT_FIXED).all() and (t['source'][:4] == 0).all())
        t['rgb'][4:8] = [20, 30, 90]                                                     # blue glass, made grey and darker
        self._apply(car_paint.PaintFix('T', 'glass', rect=(4, 0, 8, 1), size=(8, 4), colour=(10, 0, 0)), t)
        out = car_paint.lab(t['bake'][4:8])
        self.assertTrue((t['source'][4:8] == 3).all())
        np.testing.assert_allclose(out[:, 0], 10, atol=1); np.testing.assert_allclose(out[:, 1:], 0, atol=1)

    def test_fix_n64_labels_fill_holes_along_rows(self):
        t = self._fix_arrays()
        labels = t['slot_n64'].reshape(4, 8)
        labels[1:3] = car_paint.SLOT_SECOND                                              # a band in rows 1-2 ...
        labels[:, 3:5] = car_paint.SLOT_FIXED                                            # ... cut by a fin
        self._apply(car_paint.PaintFix('T', 'band', n64=True, fill_along='rows'), t)
        slot = t['slot'].reshape(4, 8)
        np.testing.assert_array_equal(slot[1:3], car_paint.SLOT_SECOND)                  # the band runs through the hole
        np.testing.assert_array_equal(slot[0], car_paint.SLOT_PRIMARY)
        np.testing.assert_allclose(t['mix'].sum(1), 1)

    def test_paint_fixes_name_their_reason(self):
        for car, fixes in car_models.PAINT_FIXES.items():
            for fix in fixes:
                self.assertTrue(fix.why and fix.texture.startswith(('C%d' % car, 'C%dA' % car)), (car, fix.texture))

    def test_n64_paint_table(self):
        self.assertEqual(len(car_models.N64_PAINT), 32)
        self.assertEqual(car_models.N64_PAINT[5], 'e60000')


class GlbLayout(unittest.TestCase):
    def test_one_textured_triangle(self):
        tri = (np.array([[0, 0, 0], [16, 0, 0], [0, 16, 0]], float), np.array([[0, 0], [1, 0], [0, 1]], float),
               np.ones((3, 4)), 0)
        normals = car_models.smooth_normals([tri])
        np.testing.assert_allclose(normals[0], [[0, 0, 1]] * 3)
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'CAR3FRAME1@paint.glb')
            car_models.write_glb(path, [tri], normals, ['C3_SDE01'], lambda n: 'textures/CAR3/%s.png' % n, set(),
                                 lambda n: 'textures/CAR3/%s.paint.png' % n)
            magic, version, total, size, gltf, kind = read_glb(path)
            self.assertEqual((magic, version, total, kind), (0x46546C67, 2, size, 0x4E4F534A))
            self.assertEqual(gltf['images'], [{'uri': 'textures/CAR3/C3_SDE01.png'}])
            self.assertEqual(gltf['materials'][0]['extras'], {'rhle_paint': 'textures/CAR3/C3_SDE01.paint.png'})
            attrs = gltf['meshes'][0]['primitives'][0]['attributes']
            self.assertEqual(sorted(attrs), ['COLOR_0', 'NORMAL', 'POSITION', 'TEXCOORD_0'])
            self.assertEqual(gltf['accessors'][attrs['POSITION']]['max'], [16, 16, 0])

    def test_empty_model_has_no_mesh(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'CAR3SHEEN@paint.glb')
            car_models.write_glb(path, [], [], [], lambda n: n, set())
            magic, version, total, size, gltf, _ = read_glb(path)
            self.assertEqual(total, size)
            self.assertEqual(gltf['scenes'], [{'nodes': []}])
            self.assertNotIn('meshes', gltf)


class Arguments(unittest.TestCase):
    def test_car_ranges(self):
        self.assertEqual(car_models.parse_cars('1-3,7'), [1, 2, 3, 7])


if __name__ == '__main__':
    unittest.main()
