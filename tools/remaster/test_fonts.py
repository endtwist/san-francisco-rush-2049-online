#!/usr/bin/env python3
"""Tests of tools/remaster/fonts.py that need no disc: the page keys, the repacking into the N64 layout, the texels.

  python3 tools/remaster/test_fonts.py
"""
import os, sys, unittest
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'content'))
import numpy as np
import fonts
import rdp


def n64_font(slot):
    dc_stem, font_res, metrics_res = slot
    pages = fonts.n64_pages(font_res)
    glyphs = fonts.glyph_records(open(os.path.join(fonts.RES, metrics_res + '.bin'), 'rb').read())
    return pages, glyphs


def stand_in_dreamcast_font(pages, glyphs):
    """A Dreamcast-like font made from the N64 one: every glyph at 2x (nearest), packed in its own order with a few
    empty texels around it, so the repack has to find each one by its box and ink."""
    order = sorted(glyphs, reverse=True)
    sheet = np.zeros((1024, 1024))
    boxes, x, y, row_h = {}, 3, 3, 0
    for code in order:
        b, x0, y0, x1, y1 = glyphs[code]
        g = np.kron(pages[b].alpha[y0:y1 + 1, x0:x1 + 1], np.ones((2, 2)))
        if x + g.shape[1] + 3 > sheet.shape[1]:
            x, y, row_h = 3, y + row_h + 3, 0
        sheet[y:y + g.shape[0], x:x + g.shape[1]] = g
        boxes[code] = (0, x, y, x + g.shape[1] - 1, y + g.shape[0] - 1)
        x += g.shape[1] + 3
        row_h = max(row_h, g.shape[0])
    return sheet, boxes


class PageKeys(unittest.TestCase):
    def test_key_matches_the_extractors_key(self):
        """fonts.Page.key against tools/content/rdp.py texture_key (the same key as game/render/rdl_tmem.c)."""
        for slot in fonts.SLOTS:
            for page in n64_font(slot)[0]:
                bits = 4 if page.tex_siz == 0 else 8
                d = dict(fmt_id=page.tex_type, siz=page.tex_siz, w=page.width, h=page.height, mode_s=2, mode_t=2,
                         tlut_type=None, bits=bits, vals=[int(v) for v in page.values.ravel()])
                self.assertEqual(page.key, rdp.texture_key(d), slot)

    def test_pages_and_keys(self):
        keys = []
        for slot in fonts.SLOTS:
            pages, glyphs = n64_font(slot)
            self.assertTrue(pages)
            for page in pages:
                self.assertLessEqual(page.width * page.height * (4 if page.tex_siz == 0 else 8), 4096 * 8, 'fits TMEM')
                keys.append(page.key)
            for code, (b, x0, y0, x1, y1) in glyphs.items():
                self.assertLess(b, len(pages))
                self.assertLessEqual(x1, pages[b].width - 1)
                self.assertLessEqual(y1, pages[b].height - 1)
        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(len(keys), 9)     # the three digit fonts are hud.py's


class Repack(unittest.TestCase):
    def test_2x_glyphs_come_back_in_place(self):
        """A stand-in font of the N64 glyphs at 2x repacks to the N64 page at 2x, but for the gutters."""
        for slot in fonts.SLOTS:
            pages, glyphs = n64_font(slot)
            sheet, boxes = stand_in_dreamcast_font(pages, glyphs)
            covs, notes = fonts.repack(slot[0], pages, glyphs, sheet, boxes)
            self.assertTrue(notes['same_height'], slot)
            # one offset for the whole font: 0, or raised to clear the bottom gutters
            shift = -notes['baseline_offset']
            self.assertTrue(0 <= shift <= fonts.SHAPE_TOLERANCE, slot)
            self.assertEqual(notes['missing'], [])
            self.assertEqual(notes['realigned'], [])
            for code, (b, x0, y0, x1, y1) in glyphs.items():
                want = np.kron(pages[b].alpha[y0:y1 + 1, x0:x1 + 1], np.ones((2, 2)))
                if shift:
                    if want[:shift].any():
                        continue                 # ink at the box top: resampled to keep the shared baseline
                    want = np.concatenate([want[shift:], np.zeros((shift, want.shape[1]))])
                got = covs[b][2 * y0:2 * y1 + 2, 2 * x0:2 * x1 + 2]
                h, w = got.shape
                cols, rows = fonts.ink_extent(want, 0, fonts.COVERED), fonts.ink_extent(want, 1, fonts.COVERED)
                if not cols:
                    continue
                gl, gr, gt, gb = fonts.kept_gutters(glyphs, code, cols[1] - cols[0], rows[1] - rows[0])
                inner = np.zeros_like(want, bool)
                inner[gt:h - gb, gl:w - gr] = True
                if code in notes['fitted'] or code in notes['faint_trimmed']:
                    continue
                if not want[~inner].any():      # the ink clear of the gutters: back exactly where it was
                    np.testing.assert_allclose(got, want, atol=1e-9, err_msg='%s %r' % (slot[0], chr(code)))
                else:                           # slid inside them, whole
                    self.assertFalse(got[~inner].any(), '%s %r' % (slot[0], chr(code)))
                    self.assertAlmostEqual(got.sum(), want.sum(), 6)

    def test_glyph_drawn_low_is_realigned(self):
        """A Dreamcast glyph whose ink sits lower in its box than 2x the N64's (the colons) is placed back on the N64 ink."""
        for slot in fonts.SLOTS:
            pages, glyphs = n64_font(slot)
            if ord(':') not in glyphs:
                continue
            sheet, boxes = stand_in_dreamcast_font(pages, glyphs)
            straight, _ = fonts.repack(slot[0], pages, glyphs, sheet, boxes)
            # the same colon 6 texels lower: its box grows 6 empty rows at the top
            _, x0, y0, x1, y1 = boxes[ord(':')]
            colon = sheet[y0:y1 + 1, x0:x1 + 1].copy()
            low = np.zeros((1200, 1024)); low[:1024] = sheet
            low[y0:y1 + 1, x0:x1 + 1] = 0
            ly = 1030
            low[ly + 6:ly + 6 + colon.shape[0], 3:3 + colon.shape[1]] = colon
            low_boxes = dict(boxes); low_boxes[ord(':')] = (0, 3, ly, 2 + colon.shape[1], ly + 5 + colon.shape[0])
            covs, notes = fonts.repack(slot[0], pages, glyphs, low, low_boxes)
            self.assertEqual(notes['realigned'], [ord(':')], slot)
            self.assertEqual(notes['missing'], [])
            b, gx0, gy0, gx1, gy1 = glyphs[ord(':')]
            np.testing.assert_allclose(covs[b][2 * gy0:2 * gy1 + 2, 2 * gx0:2 * gx1 + 2],
                                       straight[b][2 * gy0:2 * gy1 + 2, 2 * gx0:2 * gx1 + 2], atol=1e-9, err_msg=slot[0])

    def test_gutters_only_against_touching_boxes(self):
        glyphs = {65: (0, 0, 0, 3, 9), 66: (0, 4, 0, 7, 9), 67: (0, 10, 0, 12, 9), 68: (0, 0, 10, 3, 19), 69: (1, 13, 0, 15, 9)}
        self.assertEqual(fonts.gutters(glyphs, 65), (0, 1, 0, 1))   # B to the right, D below
        self.assertEqual(fonts.gutters(glyphs, 66), (1, 0, 0, 0))   # A to the left; C is two texels away
        self.assertEqual(fonts.gutters(glyphs, 67), (0, 0, 0, 0))   # E is on another page
        self.assertEqual(fonts.gutters(glyphs, 68), (0, 0, 1, 0))

    def test_wider_ink_is_fitted_inside_the_gutters(self):
        pages = [fonts.Page('T', 12, 4, fonts.TEX_TYPE_I, 0, np.full((4, 12), 15, np.uint8))]
        glyphs = {65: (0, 0, 0, 5, 3), 66: (0, 6, 0, 11, 3)}
        sheet = np.zeros((16, 40))
        sheet[0:8, 0:12] = 1.0         # A: exactly 2x the box, one gutter to fit -> 11 texels wide
        sheet[0:8, 14:27] = 1.0        # B: one texel wider than 2x
        boxes = {65: (0, 0, 0, 11, 7), 66: (0, 14, 0, 26, 7)}
        covs, notes = fonts.repack('T', pages, glyphs, sheet, boxes)
        page = covs[0]
        self.assertEqual(page[:, 11].max(), 0)     # A's right gutter
        self.assertEqual(page[:, 12].max(), 0)     # B's left gutter
        self.assertGreater(page[:, :11].min(), 0.9)
        self.assertGreater(page[:, 13:].min(), 0.9)
        self.assertEqual(notes['fitted'], {65: 1, 66: 2})

    def test_narrow_ink_keeps_its_gutters(self):
        """An 'I' as wide as its 2x box is resampled into the room between its gutters: ink in a box's edge column would
        show beside the glyph that touches it (the filter reads half a texel past a rectangle)."""
        pages = [fonts.Page('T', 6, 4, fonts.TEX_TYPE_I, 0, np.full((4, 6), 15, np.uint8))]
        glyphs = {73: (0, 0, 0, 1, 3), 66: (0, 2, 0, 5, 3)}
        sheet = np.zeros((16, 40))
        sheet[0:8, 0:4] = 1.0
        sheet[0:8, 10:18] = 1.0
        boxes = {73: (0, 0, 0, 3, 7), 66: (0, 10, 0, 17, 7)}
        covs, notes = fonts.repack('T', pages, glyphs, sheet, boxes)
        self.assertEqual(notes['fitted'].get(73), 1)
        self.assertEqual(covs[0][:, 3].max(), 0)     # the I's right gutter
        self.assertEqual(covs[0][:, 4].max(), 0)     # B's left gutter
        self.assertGreater(covs[0][:, 0:3].min(), 0.5)

    def test_no_ink_on_touching_edges_of_the_real_pages(self):
        """Every glyph of every N64 font, repacked from the stand-in: no coverage in an edge row or column another box touches."""
        for slot in fonts.SLOTS:
            pages, glyphs = n64_font(slot)
            sheet, boxes = stand_in_dreamcast_font(pages, glyphs)
            covs, _ = fonts.repack(slot[0], pages, glyphs, sheet, boxes)
            for code, (b, x0, y0, x1, y1) in glyphs.items():
                box = covs[b][2 * y0:2 * y1 + 2, 2 * x0:2 * x1 + 2]
                l, r, t, bt = fonts.kept_gutters(glyphs, code, 0, 0)
                for on, edge in ((l, box[:, 0]), (r, box[:, -1]), (t, box[0]), (bt, box[-1])):
                    if on:
                        self.assertEqual(edge.max(), 0, '%s %d' % (slot[0], code))


class PageScale(unittest.TestCase):
    """Pages above 2x (PAGE_SCALES) and the 7-point fonts resampled from the Dreamcast's 2.3x (SMALL_SLOTS)."""

    def test_small_slot_keys_match_the_extractors_key(self):
        keys = []
        for slot in fonts.SMALL_SLOTS:
            for page in n64_font(slot)[0]:
                d = dict(fmt_id=page.tex_type, siz=page.tex_siz, w=page.width, h=page.height, mode_s=2, mode_t=2,
                         tlut_type=None, bits=4 if page.tex_siz == 0 else 8, vals=[int(v) for v in page.values.ravel()])
                self.assertEqual(page.key, rdp.texture_key(d), slot)
                keys.append(page.key)
        self.assertEqual(len(keys), 3)
        self.assertIn('D92FA239FEEC134A', keys)    # aero_plain7: the race HUD's MPH, the players screen's small text

    def test_dreamcast_font_at_keeps_one_baseline(self):
        """Line cells (the Dreamcast boxes): two glyphs of different heights ending on their cells' last row, one cell on the
        sheet's first row (where a clipped pad once raised the menus' A, V and W by 5 texels at 8x). Resampled by 2, 8/2.3
        and 1/1.15, their ink bottoms stay level in their boxes, and the glyphs scale by the factor."""
        sheet = np.zeros((60, 40))
        sheet[4:16, 2:8] = 1.0           # 'A': cell rows 0..15, ink rows 4..15
        sheet[40:48, 20:30] = 1.0        # 'B': cell rows 32..47, ink rows 8..15 of its cell
        glyphs = {65: (0, 2, 0, 7, 15), 66: (0, 20, 32, 29, 47)}
        for factor in (2, 8 / 2.3, 1 / 1.15):
            alpha, boxes = fonts.dreamcast_font_at(sheet, glyphs, factor)
            rows = {}
            for code in glyphs:
                _, x0, y0, x1, y1 = boxes[code]
                rows[code] = fonts.ink_extent(alpha[y0:y1 + 1, x0:x1 + 1], 1, 0.5)
            self.assertEqual(rows[65][1], rows[66][1], factor)
            self.assertAlmostEqual((rows[65][1] - rows[65][0]) / 12, factor, delta=1.5 / 12)
        self.assertIs(fonts.dreamcast_font_at(sheet, glyphs, 1)[0], sheet)

    def test_narrow_glyph_keeps_its_width_at_8x(self):
        """The players screen's '1': a 2-texel N64 box between touching boxes, Dreamcast ink as wide as 2x the box. At 2x
        the two gutters leave it half its width; at 8x it keeps 7/8 of it (one texel of 8 on each side)."""
        pages = [fonts.Page('T', 10, 4, fonts.TEX_TYPE_I, 0, np.full((4, 10), 15, np.uint8))]
        glyphs = {65: (0, 0, 0, 3, 3), 49: (0, 4, 0, 5, 3), 66: (0, 6, 0, 9, 3)}
        sheet = np.zeros((16, 40))
        sheet[0:8, 0:8] = 1.0
        sheet[0:8, 12:16] = 1.0          # the '1': 4 texels at 2x
        sheet[0:8, 20:28] = 1.0
        dc = {65: (0, 0, 0, 7, 7), 49: (0, 12, 0, 15, 7), 66: (0, 20, 0, 27, 7)}
        widths = {}
        for scale in (2, 8):
            alpha, boxes = fonts.dreamcast_font_at(sheet, dc, scale / 2)
            covs, notes = fonts.repack('T', pages, glyphs, alpha, boxes, scale)
            one = covs[0][:, 4 * scale:6 * scale]
            self.assertEqual(one[:, 0].max(), 0)       # the gutters stay (the LAP 1/3 tick)
            self.assertEqual(one[:, -1].max(), 0)
            cols = fonts.ink_extent(one, 0)
            widths[scale] = (cols[1] - cols[0]) * 2 / scale
        self.assertEqual(widths[2], 2)
        self.assertGreaterEqual(widths[8], 3.5)

    def test_8x_stand_in_comes_back_in_place(self):
        """The N64 glyphs at 8x as the Dreamcast font repack at 8x: every glyph whose ink clears its gutters is back exactly."""
        total_back = 0
        for slot in fonts.SLOTS + fonts.SMALL_SLOTS:
            if fonts.PAGE_SCALES.get(slot[1]) != 8:
                continue
            pages, glyphs = n64_font(slot)
            sheet, boxes = stand_in_dreamcast_font(pages, glyphs)
            alpha, boxes = fonts.dreamcast_font_at(sheet, boxes, 1)
            sheet8 = np.kron(alpha, np.ones((4, 4)))
            boxes8 = {c: (b, 4 * x0, 4 * y0, 4 * x1 + 3, 4 * y1 + 3) for c, (b, x0, y0, x1, y1) in boxes.items()}
            covs, notes = fonts.repack(slot[0], pages, glyphs, sheet8, boxes8, 8)
            self.assertEqual(notes['scale'], 8)
            back = 0
            for code, (b, x0, y0, x1, y1) in glyphs.items():
                want = np.kron(pages[b].alpha[y0:y1 + 1, x0:x1 + 1], np.ones((8, 8)))
                got = covs[b][8 * y0:8 * y1 + 8, 8 * x0:8 * x1 + 8]
                if (code in notes['narrowed_in_page'] or code in notes['fitted'] or code in notes['faint_trimmed']
                        or code in notes['realigned'] or notes['baseline_offset']):
                    continue
                cols, rows = fonts.ink_extent(want, 0, fonts.COVERED), fonts.ink_extent(want, 1, fonts.COVERED)
                if not cols:
                    continue
                gl, gr, gt, gb = fonts.kept_gutters(glyphs, code, cols[1] - cols[0], rows[1] - rows[0], 8)
                h, w = got.shape
                inner = np.zeros_like(want, bool)
                inner[gt:h - gb, gl:w - gr] = True
                if not want[~inner].any():      # the ink clear of the gutters: back exactly where it was
                    np.testing.assert_allclose(got, want, atol=1e-9, err_msg='%s %r' % (slot[0], code))
                    back += 1
                else:                           # slid inside them, whole
                    self.assertFalse(got[~inner].any(), '%s %r' % (slot[0], code))
                    self.assertAlmostEqual(got.sum(), want.sum(), 6)
            total_back += back
        self.assertGreater(total_back, 10)

    def test_stray_speck_is_not_part_of_the_glyph(self):
        g = np.zeros((20, 6))
        g[0, 3] = 0.07                   # a neighbour's faint texel, apart from the glyph
        g[7:20, 1:5] = 1.0
        g[3:5, 2] = 0.6                  # an accent with solid ink, apart from the glyph: kept
        self.assertEqual(fonts.glyph_extent(g, 1), (3, 20))
        g[3:5, 2] = 0
        self.assertEqual(fonts.glyph_extent(g, 1), (7, 20))
        self.assertEqual(fonts.glyph_extent(g, 0), (1, 5))

    def test_larger_than_box(self):
        glyphs = {65: (0, 0, 0, 3, 3), 66: (0, 4, 0, 7, 3)}
        sheet = np.zeros((10, 30))
        sheet[0:8, 0:8] = 1.0            # A: 2x its box
        sheet[0:8, 10:19] = 1.0          # B: a texel wider
        dc = {65: (0, 0, 0, 7, 7), 66: (0, 10, 0, 18, 7)}
        self.assertEqual(fonts.larger_than_box(glyphs, sheet, dc, 2), [66])
        self.assertEqual(fonts.larger_than_box(glyphs, sheet, dc, 2.3), [])   # 9 / 2.3 * 2 < 8

    def test_size_ratio(self):
        pages, glyphs = n64_font(fonts.SMALL_SLOTS[1])
        sheet, boxes = stand_in_dreamcast_font(pages, glyphs)
        self.assertAlmostEqual(fonts.size_ratio([p.alpha for p in pages], glyphs, sheet, boxes), 2.0)


class GlyphCells(unittest.TestCase):
    """glyph_atlas: every glyph of the 8x fonts whole in a cell of its own below the page layout."""

    def check_records(self, page, image, records, scale):
        self.assertEqual(image.shape[1], page.width * scale)
        self.assertEqual(image.shape[0] % scale, 0)
        taken = np.zeros(image.shape, bool)
        taken[:page.height * scale] = True
        for x0, y0, x1, y1, u0, v0, u1, v1, left, top, right, bottom in records:
            self.assertAlmostEqual(u1 - u0, x1 - x0 + 1 + left + right)
            self.assertAlmostEqual(v1 - v0, y1 - y0 + 1 + top + bottom)
            self.assertTrue(min(left, top, right, bottom) >= 0)
            cx0, cy0, cx1, cy1 = (int(round(v * scale)) for v in (u0, v0, u1, v1))
            # inside the image, apart from the page layout and from every other cell (by CELL_SPACING)
            self.assertTrue(0 < cx0 and cx1 < image.shape[1] and cy1 < image.shape[0])
            sp = fonts.CELL_SPACING - 1
            self.assertFalse(taken[max(0, cy0 - sp):cy1 + sp, max(0, cx0 - sp):cx1 + sp].any())
            taken[cy0:cy1, cx0:cx1] = True

    def test_stand_in_glyphs_come_back_whole_in_their_boxes(self):
        """The N64 glyphs at 8x as the Dreamcast font: each cell is its box, holding the glyph exactly."""
        for slot in fonts.SLOTS + fonts.SMALL_SLOTS:
            if slot[1] not in fonts.ATLAS_FONTS:
                continue
            pages, glyphs = n64_font(slot)
            sheet, boxes = stand_in_dreamcast_font(pages, glyphs)
            sheet8 = np.kron(sheet, np.ones((4, 4)))
            boxes8 = {c: (b, 4 * x0, 4 * y0, 4 * x1 + 3, 4 * y1 + 3) for c, (b, x0, y0, x1, y1) in boxes.items()}
            covs, _ = fonts.repack(slot[0], pages, glyphs, sheet8, boxes8, 8)
            images, records, notes = fonts.glyph_atlas(pages, glyphs, sheet8, boxes8, covs, 8)
            self.assertEqual(notes['narrowed'], {}, slot)
            self.assertEqual(notes['realigned'], [], slot)
            self.assertEqual(notes['baseline_offset'], 0, slot)
            for page, image, cov, recs in zip(pages, images, covs, records):
                self.check_records(page, image, recs, 8)
                np.testing.assert_array_equal(image[:cov.shape[0]], cov)   # the page layout as repack wrote it
                for x0, y0, x1, y1, u0, v0, u1, v1, left, top, right, bottom in recs:
                    code = [c for c, g in glyphs.items() if g[1:] == (x0, y0, x1, y1) and g[0] == pages.index(page)][0]
                    want = np.kron(page.alpha[y0:y1 + 1, x0:x1 + 1], np.ones((8, 8)))
                    cell = image[int(v0 * 8):int(v1 * 8), int(u0 * 8):int(u1 * 8)]
                    ox, oy = int(left * 8), int(top * 8)
                    got = cell[oy:oy + want.shape[0], ox:ox + want.shape[1]]
                    np.testing.assert_allclose(got, want, atol=1e-9, err_msg='%s %d' % (slot[0], code))
                    self.assertAlmostEqual(cell.sum(), want.sum(), 6)

    def test_ink_larger_than_its_box_overhangs_it(self):
        """A glyph twice as wide as 2x its box keeps every texel: its cell runs past the box on both sides, and its
        neighbour's cell is apart from it."""
        pages = [fonts.Page('T', 24, 4, fonts.TEX_TYPE_I, 0, np.full((4, 24), 15, np.uint8))]
        glyphs = {65: (0, 0, 0, 5, 3), 66: (0, 6, 0, 11, 3)}
        sheet = np.zeros((40, 140))
        sheet[0:32, 0:96] = 1.0        # A: 8x its box in height, twice 8x in width
        sheet[0:32, 100:124] = 1.0     # B: narrower than its box
        boxes = {65: (0, 0, 0, 95, 31), 66: (0, 100, 0, 123, 31)}
        covs, _ = fonts.repack('T', pages, glyphs, sheet, boxes, 8)
        images, records, notes = fonts.glyph_atlas(pages, glyphs, sheet, boxes, covs, 8)
        self.check_records(pages[0], images[0], records[0], 8)
        self.assertEqual(notes['narrowed'], {})
        a = [r for r in records[0] if r[0] == 0][0]
        self.assertAlmostEqual(a[8] + a[10], 6 + 2 / 8)   # 96 texels for a 48-texel box, and the margins
        self.assertIn(65, notes['overhang'])
        self.assertLessEqual(max(notes['overhang'].get(66, (0,))), fonts.CELL_MARGIN / 8)   # B: at most the margin
        cell = images[0][int(a[5] * 8):int(a[7] * 8), int(a[4] * 8):int(a[6] * 8)]
        self.assertAlmostEqual(cell.sum(), 96 * 32)

    def test_taller_accented_capital_keeps_the_baseline(self):
        """A glyph whose ink stands on the baseline and only runs higher than the N64's (geneva10's flattened accented
        capitals) is not realigned."""
        n64 = np.zeros((10, 4)); n64[3:10, :] = 1        # 7 rows of ink, bottom at row 10
        dc = np.zeros((40, 8)); dc[0:20, :] = 1          # 2x: on the N64 baseline (row 20), 6 rows higher
        top, realigned = fonts.ink_top(dc, (0, 28), n64, True, 0, 0, 2)
        self.assertFalse(realigned)
        dc_low = np.zeros((40, 8)); dc_low[10:40, :] = 1  # its bottom 20 rows below the baseline: realigned
        self.assertTrue(fonts.ink_top(dc_low, (10, 40), n64, True, 0, 0, 2)[1])


class Texels(unittest.TestCase):
    def test_alpha_scaled_to_the_n64_top_level(self):
        i4 = fonts.Page('I', 2, 1, fonts.TEX_TYPE_I, 0, np.zeros((1, 2), np.uint8))
        ia = fonts.Page('IA', 2, 1, fonts.TEX_TYPE_IA, 1, np.zeros((1, 2), np.uint8))
        cov = np.array([[0.0, 1.0]])
        self.assertEqual(fonts.page_rgba(i4, cov)[0, 1].tolist(), [221] * 4)          # 13/15 of 255
        self.assertEqual(fonts.page_rgba(ia, cov)[0, 1].tolist(), [221, 221, 221, 255])
        # an empty texel takes the ink's grey (alpha 0), so filtering never pulls the edge toward black
        self.assertEqual(fonts.page_rgba(i4, cov)[0, 0].tolist(), [221, 221, 221, 0])
        self.assertEqual(fonts.page_rgba(ia, cov)[0, 0].tolist(), [221, 221, 221, 0])


if __name__ == '__main__':
    unittest.main()
