#!/usr/bin/env python3
"""Tests of tools/remaster/ui_blender/ui_models.py and ui_meshes.py: the menus' UI models from resource 54 and their smooth
replacements. Needs no ROM (the resource is in Rush2049-Mac/Resources/data) and no Blender.

  python3 tools/remaster/ui_blender/test_ui_meshes.py
"""
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ui_meshes  # noqa: E402
import ui_models  # noqa: E402


class UiMeshes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = cls.tmp.name
        r = subprocess.run([sys.executable, os.path.join(HERE, 'ui_models.py'), '--out', os.path.join(d, 'n64')],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        r = subprocess.run([sys.executable, os.path.join(HERE, 'ui_meshes.py'), '--meshes', os.path.join(d, 'n64'),
                            '--out', os.path.join(d, 'glb'), '--json', os.path.join(d, 'json')], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        cls.d = d

    def n64(self, name):
        return json.load(open(os.path.join(self.d, 'n64', name + '.json')))

    def smooth(self, name):
        return json.load(open(os.path.join(self.d, 'json', name + '.json')))

    def test_models_of_the_resource(self):
        names = {n for n, *_ in ui_models.records(open(ui_models.RES, 'rb').read())}
        self.assertTrue({'AB_BUTTONG1', 'CURSORG1', 'ARROW_FGG1', 'BUTTON_S1G1', 'BUTTON_S8G1'} <= names)
        self.assertEqual(len(self.n64('AB_BUTTONG1')['triangles']), 75)
        self.assertEqual(len(self.n64('BUTTON_S1G1')['triangles']), 156)

    def test_same_size_pivot_and_orientation(self):
        """the smooth models fill the N64 bounds (to within the N64's polygon sag), centred where the N64's are"""
        for name in ['AB_BUTTONG1', 'CURSORG1', 'BUTTON_S0G1', 'BUTTON_S1G1', 'BUTTON_S8G1']:
            a = [p for t in self.n64(name)['triangles'] for p in t['p']]
            b = [q for part in self.smooth(name)['parts'] for q in part['positions']]
            for i in range(3):
                lo_a, hi_a = min(p[i] for p in a), max(p[i] for p in a)
                lo_b, hi_b = min(p[i] for p in b), max(p[i] for p in b)
                tol = 0.03 * (hi_a - lo_a) + 2
                self.assertAlmostEqual(lo_a, lo_b, delta=tol, msg=f'{name} axis {i} min')
                self.assertAlmostEqual(hi_a, hi_b, delta=tol, msg=f'{name} axis {i} max')

    def test_round_outlines(self):
        """the outline in the menu plane is a circle (the ball, the coin) or a stadium (the pills): every outer vertex at the
        radius"""
        ball = [q for part in self.smooth('AB_BUTTONG1')['parts'] for q in part['positions'] if abs(q[1]) < 1e-6]
        r = [math.hypot(q[0], q[2]) for q in ball]
        self.assertGreater(len(r), 64)
        self.assertLess(max(r) - min(r), 0.5)
        pill = [q for part in self.smooth('BUTTON_S1G1')['parts'] if part['part'] == 'edge' for q in part['positions']]
        c, ro = 1599 - 272, 272
        for q in pill:
            ax = abs(q[0])
            d = math.hypot(ax - c, q[2]) if ax > c else abs(q[2])
            self.assertAlmostEqual(d, ro, delta=0.5)

    def test_texture_map_is_the_n64s(self):
        """at the N64's own vertices the smooth models' map gives the N64's s, t"""
        for name in ['AB_BUTTONG1', 'CURSORG1', 'BUTTON_S1G1', 'BUTTON_S3G1', 'BUTTON_S8G1']:
            m = self.n64(name)
            _, f, err = ui_meshes.build(name, m, 32)
            self.assertLess(err, 0.1, name)
            for t in m['triangles']:
                for p, st in zip(t['p'], t['st']):
                    s, tt = f(p)
                    self.assertAlmostEqual(s, st[0], delta=0.1)
                    self.assertAlmostEqual(tt, st[1], delta=0.1)

    def test_winding_as_the_n64s(self):
        """cross(b - a, c - a) points into the solid, as on the N64 models (the ball and the coin are convex)"""
        for name, centre in (('AB_BUTTONG1', (0, 10, 0)), ('CURSORG1', (0, 26, 0))):
            for part in self.smooth(name)['parts']:
                P, ix = part['positions'], part['indices']
                inward = 0
                for k in range(0, len(ix), 3):
                    a, b, c = (P[ix[k + j]] for j in range(3))
                    u = [b[i] - a[i] for i in range(3)]
                    v = [c[i] - a[i] for i in range(3)]
                    n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                    m = [(a[i] + b[i] + c[i]) / 3 - centre[i] for i in range(3)]
                    inward += sum(n[i] * m[i] for i in range(3)) < 0
                self.assertGreater(inward, 0.99 * len(ix) / 3, name)

    def test_pill_walls_take_the_rows_above_the_pill(self):
        """the walls between a pill's rims sample the rows above the pill (ui_pieces.py paints them): the light row on the
        pill's high-t side, the dark row on its low-t side"""
        for name in ['BUTTON_S1G1', 'BUTTON_S8G1']:
            parts = {p['part']: p for p in self.smooth(name)['parts']}
            edge = parts['edge']
            self.assertEqual({st[0] for st in edge['st']}, {ui_meshes.WALL_S})
            wall_t = [st[1] for st in edge['st']]
            self.assertAlmostEqual(min(wall_t), min(ui_meshes.WALL_T))
            self.assertAlmostEqual(max(wall_t), max(ui_meshes.WALL_T))
            self.assertLess(max(wall_t), 8)
            z = [q[2] for q in edge['positions']]
            high = [t for t, q in zip(wall_t, z) if q == max(z)]      # the wall at the pill's largest z: its high-t side
            for t in high:
                self.assertAlmostEqual(t, ui_meshes.WALL_T[0], 5)
            face = [st[1] for st in parts['front']['st']]
            self.assertGreater(min(face), 9)

    def test_glb_names_the_game_tile(self):
        path = os.path.join(self.d, 'glb', 'BUTTON_S1G1.glb')
        data = open(path, 'rb').read()
        magic, version, _ = struct.unpack('<III', data[:12])
        self.assertEqual((magic, version), (0x46546C67, 2))
        n = struct.unpack('<I', data[12:16])[0]
        doc = json.loads(data[20:20 + n])
        self.assertEqual(doc['materials'][0]['extras']['rhle_n64_tile'], 0)
        self.assertEqual(doc['nodes'][0]['name'], 'BUTTON_S1G1')


if __name__ == '__main__':
    unittest.main()
