#!/usr/bin/env python3
"""Tests of tools/remaster/car_models.py that need no disc: paint matching, GLB layout, normals.

  python3 tools/remaster/test_car_models.py
"""
import json, os, struct, sys, tempfile, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
import car_models


def read_glb(path):
    data = open(path, 'rb').read()
    magic, version, total = struct.unpack_from('<III', data, 0)
    length, kind = struct.unpack_from('<II', data, 12)
    return magic, version, total, len(data), json.loads(data[20:20 + length]), kind


class PaintMatching(unittest.TestCase):
    def test_hue_distance_of_saturated_colours(self):
        self.assertAlmostEqual(car_models.colour_distance([230, 0, 0], [148, 24, 24]), 0.0, places=3)
        self.assertGreater(car_models.colour_distance([230, 0, 0], [24, 36, 148]), 100)

    def test_hue_wraps_around(self):
        self.assertLess(car_models.colour_distance([230, 0, 20], [230, 20, 0]), 15)

    def test_grey_matches_only_grey(self):
        self.assertEqual(car_models.colour_distance([170, 170, 170], [150, 140, 140]), 0.0)
        self.assertIsNone(car_models.colour_distance([240, 240, 240], [24, 16, 16]))     # white is not chrome-black
        self.assertIsNone(car_models.colour_distance([170, 170, 170], [230, 0, 0]))
        self.assertIsNone(car_models.colour_distance([230, 0, 0], [90, 90, 90]))
        self.assertIsNone(car_models.colour_distance([0x3e, 0xc1, 0xbf], [0x39, 0x69, 0x62]))   # teal paint, gunmetal livery

    def test_dark_and_dull_paints_keep_the_n64_body(self):
        self.assertIsNone(car_models.colour_distance([0x24, 0, 0], [230, 32, 16]))           # maroon
        self.assertIsNone(car_models.colour_distance([0x8a, 0x64, 0x49], [238, 105, 16]))    # brown
        self.assertIsNotNone(car_models.colour_distance([0xe0, 0x8e, 0x1a], [238, 105, 16]))  # orange

    def test_dominant_colour_ignores_dark_and_grey_texels(self):
        img = np.zeros((4, 4, 4), np.uint8)
        img[:2] = [200, 20, 20, 255]
        img[2:] = [128, 128, 128, 255]
        np.testing.assert_array_equal(car_models.dominant_colour([img]), [200, 20, 20])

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
            path = os.path.join(d, 'CAR3FRAME1@paint5.glb')
            car_models.write_glb(path, [tri], normals, ['C3_SDE01'], lambda n: 'textures/CAR3/%s.png' % n, set())
            magic, version, total, size, gltf, kind = read_glb(path)
            self.assertEqual((magic, version, total, kind), (0x46546C67, 2, size, 0x4E4F534A))
            self.assertEqual(gltf['images'], [{'uri': 'textures/CAR3/C3_SDE01.png'}])
            attrs = gltf['meshes'][0]['primitives'][0]['attributes']
            self.assertEqual(sorted(attrs), ['COLOR_0', 'NORMAL', 'POSITION', 'TEXCOORD_0'])
            self.assertEqual(gltf['accessors'][attrs['POSITION']]['max'], [16, 16, 0])

    def test_empty_model_has_no_mesh(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'CAR3SHEEN@paint5.glb')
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
