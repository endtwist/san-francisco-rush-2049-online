#!/usr/bin/env python3
"""Tests of tools/remaster/outline.py and msdf.py (font_vectors.py's tracing, redrawing and distance fields) that need no
disc: shapes drawn as soft coverage images, as the pack's 8x glyph cells are.

  python3 tools/remaster/test_font_vectors.py      (needs the potracer package, as font_vectors.py does)
"""
import math, os, sys, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np
import cv2
import msdf
import outline
import type_design as td

SCALE = 8   # texels per unit, as the pack's font pages


def soft(mask, blur=1.6):
    """A hard mask (1 = ink) blurred as a resampled glyph is."""
    return np.clip(cv2.GaussianBlur(mask.astype(np.float32), (0, 0), blur), 0, 1)


def ring(w, h, x0, y0, x1, y1, hx0, hy0, hx1, hy1):
    """A rectangle (units) with a rectangular hole, as an 8x coverage image of w x h units."""
    m = np.zeros((h * SCALE, w * SCALE))
    m[int(y0 * SCALE):int(y1 * SCALE), int(x0 * SCALE):int(x1 * SCALE)] = 1
    m[int(hy0 * SCALE):int(hy1 * SCALE), int(hx0 * SCALE):int(hx1 * SCALE)] = 0
    return soft(m)


def lines_of(c):
    return [(outline.start_of(c, i), s[1]) for i, s in enumerate(c) if s[0] == 'L']


class Redraw(unittest.TestCase):
    def test_square_ring_is_eight_exact_lines_with_sharp_corners(self):
        cs = outline.clean(outline.trace(ring(10, 10, 1, 1, 9, 9, 3, 3, 7, 7), SCALE))
        self.assertEqual(len(cs), 2)
        for c in cs:
            self.assertEqual(len(c), 4)
            self.assertTrue(all(s[0] == 'L' for s in c))
            for p0, p1 in lines_of(c):   # exactly vertical or horizontal
                self.assertTrue(p0[0] == p1[0] or p0[1] == p1[1])
        outer, hole = sorted(cs, key=lambda c: -abs(outline.signed_area(c)))
        xs = sorted({round(p[0], 2) for s in outer for p in s[1:]})
        self.assertEqual(len(xs), 2)
        self.assertAlmostEqual(xs[0], 1, delta=0.06)
        self.assertAlmostEqual(xs[1], 9, delta=0.06)
        # outer clockwise on screen (y down: positive area), the hole the other way
        self.assertGreater(outline.signed_area(outer), 0)
        self.assertLess(outline.signed_area(hole), 0)

    def test_disc_is_curves_near_the_circle(self):
        n = 12 * SCALE
        yy, xx = np.mgrid[0:n, 0:n] + 0.5
        m = (np.hypot(xx - n / 2, yy - n / 2) <= 4.5 * SCALE).astype(float)
        cs = outline.clean(outline.trace(soft(m), SCALE))
        self.assertEqual(len(cs), 1)
        self.assertTrue(all(s[0] == 'C' for s in cs[0]))
        pts = outline.flatten(cs[0], 0.02)
        r = np.hypot(pts[:, 0] - 6, pts[:, 1] - 6)
        self.assertLess(np.abs(r - 4.5).max(), 0.08)

    def test_slanted_stroke_is_one_line_per_side(self):
        n = 12 * SCALE
        yy, xx = np.mgrid[0:n, 0:n] + 0.5
        # a parallelogram: a stroke leaning 30 degrees, 2 units wide, from y 1 to 11
        u = xx - (yy - 6 * SCALE) * math.tan(math.radians(30))
        m = ((u >= 5 * SCALE) & (u <= 7 * SCALE) & (yy >= SCALE) & (yy <= 11 * SCALE)).astype(float)
        cs = outline.clean(outline.trace(soft(m), SCALE))
        self.assertEqual(len(cs), 1)
        self.assertEqual(len(cs[0]), 4)
        self.assertTrue(all(s[0] == 'L' for s in cs[0]))

    def test_refine_gives_stems_the_font_width(self):
        # two stems 1.9 and 2.3 wide: with a font stem width of 2.0 both become 2.0 about their middle
        m = np.zeros((12 * SCALE, 16 * SCALE))
        m[SCALE:11 * SCALE, 2 * SCALE:int(3.9 * SCALE)] = 1
        m[SCALE:11 * SCALE, 8 * SCALE:int(10.3 * SCALE)] = 1
        cs = outline.clean(outline.trace(soft(m), SCALE))
        shape = outline.FontShape(stem=2.0)
        out = outline.refine(cs, shape, 12)
        widths = sorted(round(w, 3) for _, _, w in outline.stems(out, True, 4))
        self.assertEqual(widths, [2.0, 2.0])


class DistanceField(unittest.TestCase):
    def square(self):
        return [[('L', (8.0, 2.0)), ('L', (8.0, 8.0)), ('L', (2.0, 8.0)), ('L', (2.0, 2.0))]]

    def test_median_is_half_on_the_outline_and_signed(self):
        f = msdf.field(self.square(), 10 * SCALE, 10 * SCALE, SCALE, (0, 0), 1.0)
        med = np.median(f[..., :3], -1)
        self.assertGreater(med[5 * SCALE, 5 * SCALE], 0.99)      # deep inside
        self.assertLess(med[SCALE // 2, SCALE // 2], 0.01)       # far outside
        # the texel centres either side of x = 2 (y = 5): 0.5 +- (half a texel) / range
        row = med[5 * SCALE]
        self.assertAlmostEqual(row[2 * SCALE - 1], 0.5 - 0.5 / SCALE, delta=0.01)
        self.assertAlmostEqual(row[2 * SCALE], 0.5 + 0.5 / SCALE, delta=0.01)
        # alpha: the true distance; near a corner outside it is the distance to the corner
        self.assertAlmostEqual(f[SCALE + SCALE // 2, SCALE + SCALE // 2, 3], 0.0, delta=0.01)

    def test_rendered_corner_stays_sharp_magnified(self):
        f = msdf.field(self.square(), 10 * SCALE, 10 * SCALE, SCALE, (0, 0), 1.0)
        big = msdf.render(f, 10 * 40, 10 * 40, SCALE * 1.0)   # 40 pixels per unit
        # the pixel just inside the corner (2, 2) is ink, the one just outside it diagonally is not
        self.assertGreater(big[2 * 40 + 1, 2 * 40 + 1], 0.9)
        self.assertLess(big[2 * 40 - 2, 2 * 40 - 2], 0.1)
        cov = big.mean()
        self.assertAlmostEqual(cov, 36 / 100, delta=0.01)

    def test_hole_is_empty(self):
        hole = [[('L', (4.0, 6.0)), ('L', (6.0, 6.0)), ('L', (6.0, 4.0)), ('L', (4.0, 4.0))]]
        f = msdf.field(self.square() + hole, 10 * SCALE, 10 * SCALE, SCALE, (0, 0), 1.0)
        r = msdf.render(f, 100, 100, SCALE * 1.0)
        self.assertLess(r[50, 50], 0.01)
        self.assertGreater(r[30, 30], 0.99)


class Construction(unittest.TestCase):
    m = td.Metrics(top=4.0, base=13.0, stem=1.9, bar=1.5, radius=2.6)

    def contours(self, ch, x0=1.0, x1=10.0):
        return outline.orient(td.build(ch, self.m, td.Glyph(x0, x1, self.m.top, self.m.base)))

    def test_every_glyph_builds_inside_its_box(self):
        for ch in td.SHAPES:
            cs = self.contours(ch)
            self.assertTrue(cs, ch)
            pts = np.concatenate([outline.flatten(c, 0.05) for c in cs])
            self.assertGreaterEqual(pts[:, 0].min(), 1.0 - 1e-6, ch)
            self.assertLessEqual(pts[:, 0].max(), 10.0 + 1e-6, ch)

    def test_O_keeps_its_stroke_round_the_corners(self):
        outer, inner = sorted(self.contours('O'), key=lambda c: -abs(outline.signed_area(c)))
        # along the diagonal through a corner, the stroke is as wide as the concentric arcs give
        pts_o, pts_i = outline.flatten(outer, 0.01), outline.flatten(inner, 0.01)
        cx, cy = 1.0 + self.m.radius, 4.0 + self.m.radius
        def reach(pts):
            d = np.hypot(pts[:, 0] - cx, pts[:, 1] - cy)
            ang = np.arctan2(pts[:, 1] - cy, pts[:, 0] - cx)
            k = np.argmin(np.abs(ang + 3 * np.pi / 4))
            return d[k]
        self.assertAlmostEqual(reach(pts_o), self.m.radius, delta=0.01)
        rx, ry = self.m.radius - self.m.stem, self.m.radius - self.m.bar
        self.assertAlmostEqual(reach(pts_i), 1 / np.hypot(np.cos(np.pi / 4) / rx, np.sin(np.pi / 4) / ry), delta=0.02)

    def test_H_is_straight_stems_and_one_bar(self):
        cs = self.contours('H')
        self.assertEqual(len(cs), 1)
        self.assertTrue(all(s[0] == 'L' for s in cs[0]))
        xs = sorted({round(p[0], 6) for s in cs[0] for p in s[1:]})
        self.assertEqual(xs, [1.0, 2.9, 8.1, 10.0])


if __name__ == '__main__':
    unittest.main()
