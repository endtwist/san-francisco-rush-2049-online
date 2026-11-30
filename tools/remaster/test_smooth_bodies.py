#!/usr/bin/env python3
"""Tests of tools/remaster/smooth_bodies.py (no ROM: the extracted car meshes in the repository).

  python3 tools/remaster/test_smooth_bodies.py
"""
import json, os, sys, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import smooth_bodies as sb

SHIPPED = os.path.join(sb.ROOT, 'Rush2049-Mac/Resources/models/body_smoothing.json')


class SmoothBodies(unittest.TestCase):
    def test_box_keeps_its_edges(self):
        # a cube: every edge is 90 degrees, so each corner has three groups (the face normals) and no edge curves
        v = [(x, y, z) for x in (0, 1) for y in (0, 1) for z in (0, 1)]
        quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
        tris = [t for a, b, c, d in quads for t in ((v[a], v[b], v[c]), (v[a], v[c], v[d]))]
        groups, curved = sb.smoothing(tris, 40)
        self.assertTrue(all(len(g) == 3 for g in groups.values()))
        self.assertEqual({e for e in curved if sb.dot(sb.sub(e[1], e[0]), sb.sub(e[1], e[0])) == 1}, set())   # cube edges straight
        # the diagonals inside each face are flat: same normal on both sides, curving changes nothing there
        self.assertEqual(len(curved), 6)

    def test_gentle_fold_curves(self):
        # two triangles meeting at 20 degrees: one group per position, the shared edge curves
        tris = [((0, 0, 0), (10, 0, 0), (0, 0, 10)), ((10, 0, 0), (0, 0, 0), (0, -2, -10))]
        groups, curved = sb.smoothing(tris, 40)
        self.assertEqual(len(groups[(0, 0, 0)]), 1)
        self.assertIn(frozenset(((0, 0, 0), (10, 0, 0))), {frozenset(e) for e in curved})

    def test_curved_edges_match_on_both_sides(self):
        # the renderer's rule (group nearest the face normal) gives both faces of a curved edge the same end normals
        for car in range(sb.CARS):
            tris = sb.body_triangles(car)
            groups, curved = sb.smoothing(tris, 40)
            curved = {frozenset(e) for e in curved}
            ends = {}
            for t in tris:
                n = sb.unit(sb.cross(sb.sub(t[1], t[0]), sb.sub(t[2], t[0])))
                for k in range(3):
                    a, b = t[k], t[(k + 1) % 3]
                    e = frozenset((a, b))
                    if e in curved:
                        na, nb = groups[a][sb.pick(groups[a], n)], groups[b][sb.pick(groups[b], n)]
                        ends.setdefault(e, set()).add(tuple(sorted([(a, na), (b, nb)])))
            self.assertTrue(all(len(s) == 1 for s in ends.values()), 'car %d' % car)

    def test_shipped_data_is_the_script_output(self):
        doc = json.load(open(SHIPPED))
        self.assertEqual(len(doc['bodies']), 13)
        for car, b in enumerate(doc['bodies']):
            fresh = sb.car_entry(car, doc['crease_degrees'])
            self.assertEqual(json.loads(json.dumps(fresh)), b)
        self.assertTrue(set(doc['allow']) <= {'CAR%d' % (c + 1) for c in range(13)})


if __name__ == '__main__':
    unittest.main()
