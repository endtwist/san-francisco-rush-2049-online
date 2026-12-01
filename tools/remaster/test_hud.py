#!/usr/bin/env python3
"""Tests of tools/remaster/hud.py that need no disc: the keys the game gives the HUD textures (measured in race frames),
the minimap rasterisation, the replacements' sizes and see-through texels, and the digit pages from a stand-in
Dreamcast digit font (the digits keep its proportions: none drawn narrower).

  python3 tools/remaster/test_hud.py
"""
import os, sys, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np
import hud, fonts

# keys of race frames' texture dumps (tools/remaster/texpack/screens.py captures, track 1 and track 3 app frames)
MEASURED = {
    'SPEEDBG': '892E6A7D834550BB', 'ELAPSEBG': '68D897F9275CA416', 'MAPDOT': '57D90D70A4AB9A97',
    'RADAR_LG': 'D427F6F93A412A6D', 'RADARBLIP': '62B4963A7C7385BB',
}
ODOMETER_WINDOWS = {'77627365AEDB666D': 80, '77FECDE42A2140AC': 68}     # key: the window's first row
MINIMAPS = {(1, 'forward', False): '4698BB22C3BA580A', (3, 'forward', False): 'FBCE93A3BBB9BF25'}
S = hud.SCALE


class Keys(unittest.TestCase):
    def test_records(self):
        recs = hud.hud_records()
        for name, key in MEASURED.items():
            self.assertEqual(recs[name].key(), key, name)

    def test_odometer_windows(self):
        r = hud.hud_records()['ODOMETER']
        for key, y in ODOMETER_WINDOWS.items():
            self.assertEqual(r.key(r.values[y:y + 8, :16]), key)

    def test_minimap_rasterisation(self):
        r = hud.hud_records()['MAP_LG']
        for (track, direction, mirrored), key in MINIMAPS.items():
            base = hud.ROUTE_FORWARD if direction == 'forward' else hud.ROUTE_BACKWARD
            map_net, pts, eligible = hud.route_points(base + track - 1)
            self.assertEqual(r.key(hud.map_values(map_net, pts, eligible, r.w, mirrored)), key)


class Replacements(unittest.TestCase):
    def test_frames(self):
        """The frames are their texels, each a SCALE x SCALE block: the same rim on every side, the same stepped corners."""
        for name in ('SPEEDBG', 'SPEEDBG2', 'ELAPSEBG', 'ELAPSEBG2'):
            r = hud.hud_records()[name]
            img = hud.to_rgba8(hud.texels(r))
            self.assertEqual(img.shape, (r.h * S, r.w * S, 4))
            n64 = r.rgba()
            for y in range(r.h):
                for x in range(r.w):
                    block = img[y * S:(y + 1) * S, x * S:(x + 1) * S]
                    self.assertTrue((block[..., 3] == n64[y, x, 3]).all(), (name, x, y))
                    if n64[y, x, 3]:
                        self.assertTrue((block[..., :3] == n64[y, x, :3]).all(), (name, x, y))

    def test_frames_symmetric(self):
        """A frame is one closed outline per band with the same chamfer at all four corners: its image over the frame's
        extent equals itself flipped top to bottom and left to right."""
        for name in ('SPEEDBG', 'SPEEDBG2', 'ELAPSEBG', 'ELAPSEBG2'):
            r = hud.hud_records()[name]
            a = hud.to_rgba8(hud.box(r)).astype(int)
            cols = np.nonzero((r.values != 0).any(0))[0]
            rows = np.nonzero((r.values != 0).any(1))[0]
            f = a[rows[0] * S:(rows[-1] + 1) * S, cols[0] * S:(cols[-1] + 1) * S]
            self.assertEqual(np.abs(f - f[::-1]).max(), 0, name)
            self.assertEqual(np.abs(f - f[:, ::-1]).max(), 0, name)

    def test_key_fringe(self):
        """RADAR_LG's opaque magenta corner texels are see-through in the replacement, and no magenta is left."""
        r = hud.hud_records()['RADAR_LG']
        img = hud.to_rgba8(hud.box(r))
        n64 = r.rgba()
        magenta = (r.values == 5)
        self.assertTrue(magenta.any())
        centres = img[S // 2::S, S // 2::S]
        self.assertTrue((centres[magenta][..., 3] == 0).all())
        # see-through texels take a neighbour's colour, never the magenta
        self.assertFalse(any(hud.key_fringe(c) for c in img.reshape(-1, 4)[:, :3][::97]))

    def test_odometer(self):
        r = hud.hud_records()['ODOMETER']
        strip, windows = hud.odometer(r)
        self.assertEqual(strip.shape[:2], (r.h * S, r.w * S))
        keys = {r.key(r.values[y:y + 8, :16]) for y in range(r.h - 7)}
        self.assertEqual(set(windows), keys)
        for y in (0, 37, 80):
            k = r.key(r.values[y:y + 8, :16])
            self.assertTrue(np.array_equal(windows[k], strip[y * S:(y + 8) * S]))
        # cells' digit areas: the drawn strip, box-averaged back to N64 texels, resembles the N64's digits as stored
        lum = lambda a: a[..., :3].astype(float).mean(-1)
        small = lum(hud.to_rgba8(strip)).reshape(r.h, S, r.w, S).mean((1, 3))
        n64 = lum(r.rgba())
        cc = [np.corrcoef(small[c * 8 + 1:c * 8 + 7, 1:7].ravel(), n64[c * 8 + 1:c * 8 + 7, 1:7].ravel())[0, 1]
              for c in range(11)]
        self.assertGreater(np.mean(cc), 0.6)

    def test_small_records(self):
        recs = hud.hud_records()
        for name, fn in (('MAPDOT', hud.mapdot), ('RADAR_LG', hud.texels), ('RADARBLIP', hud.texels)):
            r = recs[name]
            img = hud.to_rgba8(fn(r))
            self.assertEqual(img.shape, (r.h * S, r.w * S, 4), name)
            # see-through exactly where the N64 is, away from shape edges: compare at texel centres
            centres = img[S // 2::S, S // 2::S, 3]
            n64 = r.rgba()[..., 3]
            agree = (centres > 127) == (n64 > 127)
            self.assertGreater(agree.mean(), 0.9, name)
        md = hud.hud_records(hud.HUD_MD_RESOURCE)['RADAR_MD']
        self.assertEqual(hud.to_rgba8(hud.texels(md)).shape, (md.h * S, md.w * S, 4))

    def test_mapdot_round(self):
        """Each player disc is round and centred in its 8x8 cell: as wide as it is tall, its middle the cell's."""
        r = hud.hud_records()['MAPDOT']
        a = hud.to_rgba8(hud.mapdot(r))[..., 3] / 255.0
        for cell in range(4):
            c = a[:, cell * 8 * S:(cell + 1) * 8 * S]
            cols, rows = c.sum(0), c.sum(1)
            w, h = (cols > 0.5).sum(), (rows > 0.5).sum()
            self.assertLessEqual(abs(w - h), 1)
            ys, xs = np.nonzero(c > 0.5)
            self.assertAlmostEqual(xs.mean(), 4 * S - 0.5, delta=1.0)
            self.assertAlmostEqual(ys.mean(), 4 * S - 0.5, delta=1.0)

    def test_minimap_image(self):
        r = hud.hud_records()['MAP_LG']
        map_net, pts, eligible = hud.route_points(hud.ROUTE_FORWARD)
        img = hud.to_rgba8(hud.map_image(r, map_net, pts, eligible, False))
        values = hud.map_values(map_net, pts, eligible, r.w, False)
        centres = img[S // 2::S, S // 2::S]
        road = values == 14
        # where the N64 draws the road's light inside, the line's light colour lies (most texels: the line is smooth)
        light = np.array(r.colour(14)[:3])
        near = np.abs(centres[..., :3].astype(int) - light).sum(-1) < 30
        self.assertGreater((near & road).sum() / road.sum(), 0.8)


class Digits(unittest.TestCase):
    """The digit pages from a stand-in Dreamcast font: the N64 font's own 7-segment shapes would do, but the design is
    measured from the Dreamcast font; a SegmentDesign drawn at 2x the N64 '8' size plays it."""

    def stand_in(self, font_res, metrics_res, width=17, height=29):
        design = hud.SegmentDesign(width, height, 4.5, 4.4, 4.6, 4.6, {
            '0': 'abcdef', '1': 'bc', '2': 'abdeg', '3': 'abcdg', '4': 'bcfg', '5': 'acdfg', '6': 'acdefg', '7': 'abc',
            '8': 'abcdefg', '9': 'abcdfg'})
        cell_w, cell_h = width + 6, height + 6
        glyphs, sheet = {}, np.zeros((cell_h * 2, cell_w * 16))
        codes = [ord(c) for c in '0123456789:./X-']
        for i, code in enumerate(codes):
            x0 = i * cell_w
            if chr(code).isdigit() or chr(code) == '-':
                seg = design.lit[chr(code)] if chr(code).isdigit() else 'g'
                if chr(code) == '1':
                    left = x0 + 3 - (width - 6)
                else:
                    left = x0 + 3
                cov = hud.coverage(cell_h, cell_w, design.inside(seg, left - x0, 3, 1.0))
            else:
                cov = np.zeros((cell_h, cell_w))
                if chr(code) in '.:':
                    cov[3 + height - 7:3 + height, 3:7] = 1
                    if chr(code) == ':':
                        cov[3 + 9:3 + 16, 3:7] = 1
                elif chr(code) == 'X':
                    cov[3:3 + height, 3:3 + width] = 1
                elif chr(code) == '/':
                    for y in range(height):
                        x = int(3 + (width - 5) * (1 - y / height))
                        cov[3 + y, x:x + 5] = 1
            sheet[:cell_h, x0:x0 + cell_w] = cov
            glyphs[code] = (0, x0, 0, x0 + cell_w - 1, cell_h - 1)
        return sheet, glyphs

    def test_pages(self):
        class Files:
            def __init__(self, t):
                self.t = t

            def font(self, stem):
                return self.t.stand_in(None, None)
        out = hud.digit_pages(Files(self))
        for dc_stem, font_res, metrics_res in hud.DIGIT_FONTS:
            notes = out[('notes', font_res)]
            pages = fonts.n64_pages(font_res)
            for p in pages:
                img = out[p.key][0]
                self.assertEqual(img.shape[1:], (p.width * S, 4))
                self.assertGreaterEqual(img.shape[0], p.height * S)
            glyphs = fonts.glyph_records(hud.read_bytes(os.path.join(fonts.RES, metrics_res + '.bin')))
            page = out[pages[0].key][0][..., 3] / 255.0
            records = {tuple(r[:4]): r for r in out[('boxes', pages[0].key)]['glyphs']}
            # none shrunk or squeezed: in its cell every digit other than '1' has the stand-in's ink size (17 x 29
            # Dreamcast texels at the font's one scale), wherever its N64 box is narrower
            k = notes['texels_per_dc_texel']
            for d in '023456789':
                _, x0, y0, x1, y1 = glyphs[ord(d)]
                u0, v0, u1, v1 = records[(x0, y0, x1, y1)][4:8]
                cell = page[int(round(v0 * S)):int(round(v1 * S)), int(round(u0 * S)):int(round(u1 * S))]
                cols, rows = fonts.ink_extent(cell, 0, 0.5), fonts.ink_extent(cell, 1, 0.5)
                if d in '08':       # both sides lit: the full width (the others' pointed ends stop short of a side)
                    self.assertAlmostEqual((cols[1] - cols[0]) / k, 17, delta=1.5, msg='%s %s' % (font_res, d))
                if d in '08':
                    self.assertAlmostEqual((rows[1] - rows[0]) / k, 29, delta=1.5, msg='%s %s' % (font_res, d))
                # the page layout's box keeps its gutters empty
                box = page[y0 * S:(y1 + 1) * S, x0 * S:(x1 + 1) * S]
                gl, gr, gt, gb = fonts.gutters(glyphs, ord(d))
                if gl:
                    self.assertTrue((box[:, :gl] == 0).all())
                if gr:
                    self.assertTrue((box[:, box.shape[1] - gr:] == 0).all())
            # the speedometer draws each digit over a dim '8' at the same position: every digit, cut from its cell and
            # placed as the game places it, lights only the '8''s ink, whatever its N64 box's width ('1' is narrower,
            # quiver20's '5' wider)
            metrics = hud.read_bytes(os.path.join(fonts.RES, metrics_res + '.bin'))
            by_code = {code: records[tuple(glyphs[code][1:])] for code in glyphs if glyphs[code][0] == 0}
            misses = hud.ghost_misses(page, by_code, metrics)
            self.assertEqual(set(misses), set('0123456789'), font_res)
            self.assertEqual(misses, dict.fromkeys('0123456789', 0), font_res)
            # the image keeps the page layout on top, its height a multiple of the scale
            self.assertEqual(out[pages[0].key][0].shape[1], pages[0].width * S)
            self.assertEqual(out[pages[0].key][0].shape[0] % S, 0)
            self.assertIn('8', notes['drawn'])


if __name__ == '__main__':
    unittest.main()
