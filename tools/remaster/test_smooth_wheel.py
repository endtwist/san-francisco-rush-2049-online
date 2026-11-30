#!/usr/bin/env python3
"""Tests of tools/remaster/smooth_wheel.py (no ROM: the extracted car mesh in the repository).

  python3 tools/remaster/test_smooth_wheel.py
"""
import json, math, os, struct, sys, tempfile, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import smooth_wheel as sw

MESH = os.path.join(sw.ROOT, 'tools/content/meshes/car_00_mesh.json')
REPORT = os.path.join(sw.ROOT, 'assets/cars/car_00/report.json')
SHIPPED = os.path.join(sw.ROOT, 'Rush2049-Mac/Resources/models/WHEELWHEEL1_LOD_LOD0.glb')


def read_glb(path):
    data = open(path, 'rb').read()
    n = struct.unpack_from('<I', data, 12)[0]
    doc = json.loads(data[20:20 + n])
    blob = data[20 + n + 8:]

    def accessor(i):
        a = doc['accessors'][i]
        v = doc['bufferViews'][a['bufferView']]
        comps = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[a['type']]
        fmt = {5126: 'f', 5123: 'H'}[a['componentType']]
        vals = struct.unpack_from('<%d%s' % (a['count'] * comps, fmt), blob, v['byteOffset'])
        return [vals[k:k + comps] for k in range(0, len(vals), comps)] if comps > 1 else list(vals)
    return doc, accessor


class SmoothWheel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.n64 = sw.n64_wheel(MESH, REPORT)
        cls.m = sw.Measured(cls.n64)

    def test_n64_wheel_in_model_space(self):
        self.assertEqual(len(self.n64), 44)
        self.assertEqual(sum(1 for t in self.n64 if t[3] == sw.HUB_TILE), 20)     # 20 face triangles on tile 0, 24 tread on tile 2
        for pts, _, _, _ in self.n64:
            for p in pts:
                self.assertTrue(all(float(c).is_integer() for c in p))           # the s16 vertices, back from the car's placement

    def test_measurements(self):
        self.assertEqual(self.m.half_width, 7)
        self.assertAlmostEqual(self.m.radius, 14.88, places=2)
        self.assertEqual(self.m.tread_period, 8)                                  # one 8-texel tread period per N64 side
        self.assertLess(self.m.s_residual, 1e-9)                                  # the tread's s is affine in x

    def test_hub_mapping_is_the_n64_one(self):
        for side, faces in self.m.faces.items():
            for yz, st in faces:
                for (y, z), (s, t) in zip(yz, st):
                    hs, ht = self.m.hub_st(side, y, z)
                    self.assertAlmostEqual(hs, s, places=9)
                    self.assertAlmostEqual(ht, t, places=9)

    def test_tread_t_at_n64_vertices(self):
        for pts, st, _, tile in self.n64:
            if tile != sw.TREAD_TILE:
                continue
            for p, (_, t) in zip(pts, st):
                d = (self.m.tread_t(sw.Measured.angle(p[1], p[2])) - t) % self.m.tread_period
                self.assertLess(min(d, self.m.tread_period - d), 1e-9)            # equal up to whole tread periods (the wrap)

    def test_glb(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, 'wheel.glb')
            sw.write_glb(out, sw.build(self.m, sides=24, shoulder=2.0, shoulder_steps=3), self.m.color)
            doc, accessor = read_glb(out)
        self.assertTrue(doc['asset']['extras']['rhle_high_quality_only'])
        prims = doc['meshes'][0]['primitives']
        self.assertEqual([doc['materials'][p['material']]['extras']['rhle_n64_tile'] for p in prims], [0, 2])
        for p in prims:
            pos = accessor(p['attributes']['POSITION'])
            idx = accessor(p['indices'])
            self.assertEqual(len(idx) % 3, 0)
            self.assertLess(max(idx), len(pos))
            for x, y, z in pos:
                self.assertLessEqual(abs(x), self.m.half_width + 1e-5)
                self.assertLessEqual(math.hypot(y, z), self.m.radius + 1e-4)
        self.assertEqual(len(accessor(prims[0]['indices'])) // 3, 2 * 24)               # two fans
        self.assertEqual(len(accessor(prims[1]['indices'])) // 3, 2 * 24 * (2 * 3 + 1))  # 3 + 3 shoulder bands and the tread

    def test_shipped_model_is_the_script_output(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, 'wheel.glb')
            sw.write_glb(out, sw.build(self.m), self.m.color)
            self.assertEqual(open(out, 'rb').read(), open(SHIPPED, 'rb').read())


if __name__ == '__main__':
    unittest.main()
