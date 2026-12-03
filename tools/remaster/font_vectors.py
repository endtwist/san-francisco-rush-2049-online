#!/usr/bin/env python3
"""The game's fonts as vector outlines, and the distance-field pages the renderers draw text from at any resolution.

  font_vectors.py [--pack PACK] [--out DIR] [--review DIR] [--fonts NAME,...]
      -> DIR/fonts/<font>.otf          one OpenType (CFF) font per game font: the outlines, the game's advances and kerning
         DIR/textures/<KEY>.png        each page of those fonts as a multi-channel signed distance field (msdf.py)
         DIR/textures/glyph_boxes.json the pages' glyph cells, each page marked "msdf"
  PACK defaults to the repository's pack (Rush2049-Mac/Resources/pack), DIR to PACK/local: the outlines are traced from the
  pack's font pages, which are made from the Dreamcast discs (fonts.py), so what is made from them stays out of the
  repository as the pack's other art from outside it does (local/ is git-ignored and searched before the pack's textures).

Source. The pack's font pages hold every glyph of the fonts drawn from glyph cells (fonts.py ATLAS_FONTS) at 8x the N64 in a
cell of its own, placed on the N64 glyph box (glyph_boxes.json: the box, its cell, how far the cell runs past the box). Those
glyphs are the Dreamcast fonts (the same designs the N64 draws at half the size: Aero for the menus, the HUD faces), resampled
from about 2x to 8x. They are too soft to trace into clean outlines (a trace wobbles where the design is straight and lumps
where it is round), so they are only measured: each glyph is traced (outline.trace and outline.clean, in N64 texel units
relative to its box's top-left corner) for its ink box, and the font for its cap top and baseline, stem and bar widths
(outline.FontShape) and corner radius (fit_radius on its 'O').

Construction (type_design.py). Every glyph is then drawn from geometric parts with those measures: rounded-rectangle frames
with concentric corners, bars, stems and straight diagonals of the font's one stem and bar width, merged with exact boolean
operations (skia-pathops). The shapes inside each glyph follow the design (read from the Dreamcast glyphs, compared glyph by
glyph); its ink edges are the font's own glyph's, so it sits where the pack draws the glyph today. A code the design has no
shape for keeps its cleaned trace.

Metrics stay the game's (font resource headers and glyph records, game/frontend/text_glyphs_emit.c): one font unit is 1/64 N64
texel, the em the line height (ascent + descent bytes of the header), the baseline the ascent below the box top, the advance
the box width plus the font's character gap, the kerning the font's kerning rows. The renderers never read the OTF files: they
are the outlines in a form any font tool opens, and what the distance fields are made from.

Distance fields (msdf.py): each page is drawn again at the pack page's scale (8 texels per N64 texel) with the same layout:
the page layout at the top (every glyph's outline in its N64 box, cut at the box), the cells below it, each glyph's cell
grown to MSDF_MARGIN around its outline. The page is marked "msdf": 1 for an I4 page (the texel's intensity is both its grey
and its alpha) or 2 for an IA8 page, and the renderers (RHLEShaders.swift, hle_shaders.c: sample_tile) take the glyph's
coverage at each screen pixel from the field and make the texel the page's format would hold for it.
"""
import argparse, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE)

import numpy as np
from PIL import Image

import fonts
import msdf
import outline
import type_design

PACK = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'pack')
UNITS = 64                  # font units per N64 texel
I4, IA8 = 1, 2              # glyph_boxes.json "msdf": the page's N64 format
MSDF_RANGE = 1.0            # N64 texels: the distance a field spans from 0 to 1 (the renderers' MSDF_RANGE)
MSDF_MARGIN = 1.0           # N64 texels of field kept around a glyph's outline in its cell
MSDF_SPACING = 2            # page texels between cells


def metrics_resource(font_res):
    """'032_font_aero_plain12' -> '048_fontmetrics_aero_plain12' (resource ids 22-37 -> 38-53)."""
    num, rest = font_res.split('_', 1)
    return '%03d_fontmetrics_%s' % (int(num) + 16, rest.split('_', 1)[1])


class GameFont:
    """One of the game's fonts as the pack draws it: the N64 header and glyph boxes, the pages and their glyph cells."""

    def __init__(self, pack, font_res, keys, boxes_json):
        self.name = font_res
        d = open(os.path.join(fonts.RES, metrics_resource(font_res) + '.bin'), 'rb').read()
        self.header = d[:16]
        self.ascent, self.descent = d[2], d[3]
        self.space_width, self.char_gap, self.monospace, self.fixed_width = d[7], d[8], d[9], d[6]
        self.mode = I4 if d[1] == 1 else IA8
        n = d[12]
        self.glyphs = fonts.glyph_records(d)                  # code -> (bank, x0, y0, x1, y1)
        # glyph index per code (the record order) and the kerning rows: n x n bytes after the records, row = the glyph,
        # column = the glyph before it (text_glyphs_emit: x -= kern_row(glyph)[prev])
        self.index = {d[16 + 12 * i + 4]: i for i in range(n)}
        kern_at = 16 + 12 * n
        self.kerning = (np.frombuffer(d, np.uint8, n * n, kern_at).reshape(n, n)
                        if d[10] and len(d) >= kern_at + n * n else None)
        self.keys = keys
        self.pages = fonts.n64_pages(font_res)
        self.images, self.cells = [], []
        for key in keys:
            img = np.asarray(Image.open(os.path.join(pack, 'textures', key + '.png')).convert('RGBA'))
            self.images.append(img)
            page = boxes_json[key]
            self.scale = page['scale']
            self.cells.append({tuple(r[:4]): r[4:] for r in page['glyphs']})

    def coverage(self, bank):
        """The page image's glyph coverage 0..1 (fonts.page_rgba: I4 alpha is coverage x ALPHA_SCALE)."""
        a = self.images[bank][..., 3] / 255.0
        return np.clip(a / fonts.ALPHA_SCALE, 0, 1) if self.mode == I4 else a

    def cell_of(self, code):
        """(coverage of the glyph's cell, (left, top) of the cell relative to the box top-left in N64 texels), or None."""
        b, x0, y0, x1, y1 = self.glyphs[code]
        rec = self.cells[b].get((x0, y0, x1, y1))
        if rec is None:
            return None
        u0, v0, u1, v1, left, top, _, _ = rec
        s = self.scale
        cov = self.coverage(b)[int(round(v0 * s)):int(round(v1 * s)), int(round(u0 * s)):int(round(u1 * s))]
        return cov, (-left, -top)

    def advance(self, code):
        b, x0, y0, x1, y1 = self.glyphs[code]
        return (self.fixed_width if self.monospace else x1 - x0 + 1) + self.char_gap


TRACE_CACHE = None   # --trace-cache: a folder of <font>.pkl (traced() results), keyed by the font's page keys


def traced(font):
    """code -> contours (N64 texels, relative to the glyph box's top-left), cleaned (outline.clean)."""
    if TRACE_CACHE:
        import pickle
        path = os.path.join(TRACE_CACHE, '%s_%s.pkl' % (font.name, '_'.join(font.keys)))
        if os.path.exists(path):
            return pickle.load(open(path, 'rb'))
        out = traced_now(font)
        os.makedirs(TRACE_CACHE, exist_ok=True)
        pickle.dump(out, open(path, 'wb'))
        return out
    return traced_now(font)


def traced_now(font):
    out = {}
    for code in sorted(font.glyphs):
        cell = font.cell_of(code)
        if cell is None:
            continue
        cov, (ox, oy) = cell
        cs = outline.trace(cov, font.scale)
        cs = [[tuple_shift(s, ox, oy) for s in c] for c in cs]
        out[code] = outline.clean(cs)
    return out


def tuple_shift(seg, dx, dy):
    return (seg[0],) + tuple((p[0] + dx, p[1] + dy) for p in seg[1:])


def char_of(code):
    return chr(code) if code < 128 else bytes([code]).decode('mac_roman')


def ink_box(contours):
    """(x0, y0, x1, y1) of traced contours (their curves flattened), or None."""
    pts = [p for c in contours for p in outline.flatten(c, 0.05)]
    if not pts:
        return None
    a = np.array(pts)
    return a[:, 0].min(), a[:, 1].min(), a[:, 0].max(), a[:, 1].max()


def level_width(contours):
    """The ink's width along the level line through the middle of its height (a slash's level stroke width)."""
    box = ink_box(contours)
    y = (box[1] + box[3]) / 2
    xs = []
    for c in contours:
        p = outline.flatten(c, 0.02)
        q = np.roll(p, -1, axis=0)
        cross = (p[:, 1] - y) * (q[:, 1] - y) < 0
        xs += list(p[cross, 0] + (y - p[cross, 1]) * (q[cross, 0] - p[cross, 0]) / (q[cross, 1] - p[cross, 1]))
    return max(xs) - min(xs) if len(xs) >= 2 else None


def fit_radius(contours):
    """The outer corner radius of a rounded-rectangle 'O': at each corner of its ink box, the trace passes r (sqrt 2 - 1)
    from the corner along the diagonal."""
    pts = np.concatenate([outline.flatten(c, 0.02) for c in contours])
    x0, y0, x1, y1 = pts[:, 0].min(), pts[:, 1].min(), pts[:, 0].max(), pts[:, 1].max()
    gaps = [np.hypot(pts[:, 0] - cx, pts[:, 1] - cy).min() for cx in (x0, x1) for cy in (y0, y1)]
    return float(np.median(gaps)) / (np.sqrt(2) - 1)


def accent_parts(contours, metrics):
    """An accented capital's traced contours split into the letter (the contours that reach into the cap height) and the
    mark (above the cap top or below the baseline): their ink boxes as type_design.Glyph, or None."""
    letter, marks = [], []
    for c in contours:
        b = ink_box([c])
        inside = b[3] > metrics.top + metrics.height * 0.3 and b[1] < metrics.base - metrics.height * 0.3
        (letter if inside else marks).append(c)
    if letter and not marks:
        # a mark joined to the letter (a cedilla touching the C): the ink beyond the cap height or the baseline
        pts = np.concatenate([outline.flatten(c, 0.02) for c in letter])
        out = (pts[:, 1] < metrics.top - 0.3) | (pts[:, 1] > metrics.base + 0.3)
        if not out.any():
            return None
        lb, q = ink_box(letter), pts[out]
        below = q[:, 1].mean() > metrics.base
        mb = (q[:, 0].min(), metrics.base if below else q[:, 1].min(), q[:, 0].max(),
              q[:, 1].max() if below else metrics.top)
        lb = (lb[0], max(lb[1], metrics.top), lb[2], min(lb[3], metrics.base))
        return [type_design.Glyph(lb[0], lb[2], lb[1], lb[3]), type_design.Glyph(mb[0], mb[2], mb[1], mb[3])]
    if not letter or not marks:
        return None
    lb, mb = ink_box(letter), ink_box(marks)
    return [type_design.Glyph(lb[0], lb[2], lb[1], lb[3]), type_design.Glyph(mb[0], mb[2], mb[1], mb[3])]


def vector_font(font):
    """code -> constructed contours (type_design), and the font's measures (outline.FontShape, type_design.Metrics).

    The glyphs are traced (traced(), outline.clean) only to measure them: the font's cap top and baseline and its stem and bar
    widths (outline.FontShape), its corner radius (fit_radius on 'O'), and each glyph's ink box. type_design draws every glyph
    from those; a code it has no design for keeps its cleaned trace."""
    raw = traced(font)
    em = font.ascent + font.descent
    shape = outline.FontShape.measure(raw, set(fonts.REFERENCE_CODES), em)
    base, top = max(shape.zones), min(shape.zones)
    radius = fit_radius(raw[ord('O')]) if raw.get(ord('O')) else (base - top) * 0.3
    metrics = type_design.Metrics(top, base, shape.stem, shape.bar, radius)
    out = {}
    for code, cs in raw.items():
        ch = char_of(code)
        box = ink_box(cs)
        contours = None
        if box is not None:
            g = type_design.Glyph(box[0], box[2], box[1], box[3], level_width(cs) if ch in '/\\' else None)
            parts = accent_parts(cs, metrics) if ch in type_design.ACCENTED else None
            if ch in type_design.ACCENTED and parts is None:
                # the font's own glyph has no mark (aero's 'Û' is a plain 'U'): the letter alone
                ch = type_design.ACCENTED[ch][0]
            contours = type_design.build(ch, metrics, g, parts)
        out[code] = outline.orient(contours) if contours else outline.refine(cs, shape, em)
    return out, shape


# ------------------------------------------------------------------ OpenType

def unicode_of(code):
    return code if code < 128 else ord(bytes([code]).decode('mac_roman'))


def write_otf(path, font, vectors, baseline):
    """The font as OpenType CFF: 1 unit = 1/UNITS N64 texel, em = the line height, the baseline `baseline` texels below the
    glyph boxes' top (the N64 ink's bottom row; the header's ascent byte is one less)."""
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.t2CharStringPen import T2CharStringPen
    from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
    em = (font.ascent + font.descent) * UNITS
    ascent, descent = baseline, font.ascent + font.descent - baseline
    names = {code: 'uni%04X' % unicode_of(code) for code in vectors}
    order = ['.notdef', 'space'] + [names[c] for c in sorted(vectors)]
    fb = FontBuilder(em, isTTF=False)
    fb.setupGlyphOrder(order)
    cmap = {32: 'space'}
    cmap.update({unicode_of(c): names[c] for c in vectors})
    fb.setupCharacterMap(cmap)

    def pt(p, x0):
        return (round((p[0] + x0) * UNITS), round((ascent - p[1]) * UNITS))
    charstrings, metrics = {}, {}
    for name in ('.notdef', 'space'):
        pen = T2CharStringPen(0, None)
        charstrings[name] = pen.getCharString()
        metrics[name] = (font.space_width * UNITS, 0)
    for code, contours in vectors.items():
        _, x0, y0, x1, y1 = font.glyphs[code]
        off = (font.fixed_width - (x1 - x0 + 1)) // 2 if font.monospace else 0
        adv = font.advance(code) * UNITS
        pen = T2CharStringPen(adv, None)
        for c in contours:
            pen.moveTo(pt(outline.start_of(c, 0), off))
            for s in c:
                if s[0] == 'L':
                    pen.lineTo(pt(s[1], off))
                else:
                    pen.curveTo(pt(s[1], off), pt(s[2], off), pt(s[3], off))
            pen.closePath()
        charstrings[names[code]] = pen.getCharString()
        xs = [p[0] for c in contours for s in c for p in s[1:]]
        metrics[names[code]] = (adv, int(np.floor((min(xs) + off) * UNITS)) if xs else 0)
    family = 'Rush 2049 ' + font.name.split('_', 2)[2].replace('_', ' ').title()
    fb.setupCFF(family.replace(' ', ''), {'FullName': family}, charstrings, {})
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=ascent * UNITS, descent=-descent * UNITS)
    fb.setupNameTable({'familyName': family, 'styleName': 'Regular'})
    fb.setupOS2(sTypoAscender=ascent * UNITS, sTypoDescender=-descent * UNITS, usWinAscent=ascent * UNITS,
                usWinDescent=descent * UNITS)
    fb.setupPost()
    if font.kerning is not None and not font.monospace:
        by_index = {i: c for c, i in font.index.items()}
        rules = []
        for cur, row in enumerate(font.kerning):
            for prev, k in enumerate(row):
                a, b = by_index.get(prev), by_index.get(cur)
                if k and a in names and b in names:
                    rules.append('pos %s %s %d;' % (names[a], names[b], -int(k) * UNITS))
        if rules:
            addOpenTypeFeaturesFromString(fb.font, 'feature kern {\n%s\n} kern;\n' % '\n'.join(rules))
    fb.save(path)


# ------------------------------------------------------------------ distance-field pages

def outline_box(contours):
    """(x0, y0, x1, y1) of contours (control points included: they bound the curves)."""
    pts = np.array([p for c in contours for s in c for p in s[1:]], float)
    return pts[:, 0].min(), pts[:, 1].min(), pts[:, 0].max(), pts[:, 1].max()


def msdf_pages(font, vectors):
    """Per page: (RGBA uint8 image, glyph records) with the page layout and each glyph's cell as distance fields."""
    s = font.scale
    images, records = [], []
    for b, page in enumerate(font.pages):
        width, layout_h = page.width * s, page.height * s
        mine = [(code, g) for code, g in sorted(font.glyphs.items()) if g[0] == b and code in vectors]
        layout = np.zeros((layout_h, width, 4))
        cells = []
        for code, (_, x0, y0, x1, y1) in mine:
            bw, bh = (x1 - x0 + 1) * s, (y1 - y0 + 1) * s
            layout[y0 * s:y0 * s + bh, x0 * s:x0 * s + bw] = msdf.field(vectors[code], bw, bh, s, (0, 0), MSDF_RANGE)
            # the cell: the box and the outline with MSDF_MARGIN around it, in whole page texels
            ox0, oy0, ox1, oy1 = outline_box(vectors[code]) if vectors[code] else (0, 0, 0, 0)
            left = max(0, int(np.ceil((-ox0 + MSDF_MARGIN) * s)))
            top = max(0, int(np.ceil((-oy0 + MSDF_MARGIN) * s)))
            right = max(0, int(np.ceil((ox1 - (x1 - x0 + 1) + MSDF_MARGIN) * s)))
            bottom = max(0, int(np.ceil((oy1 - (y1 - y0 + 1) + MSDF_MARGIN) * s)))
            cw, ch = bw + left + right, bh + top + bottom
            cells.append(((x0, y0, x1, y1), msdf.field(vectors[code], cw, ch, s, (-left / s, -top / s), MSDF_RANGE),
                          (left, top, right, bottom)))
        placed, x, y, row_h = [], MSDF_SPACING, layout_h + MSDF_SPACING, 0
        for box, f, grow in cells:
            h, w = f.shape[:2]
            if x + w + MSDF_SPACING > width:
                x, y, row_h = MSDF_SPACING, y + row_h + MSDF_SPACING, 0
            placed.append((box, f, grow, x, y))
            x += w + MSDF_SPACING
            row_h = max(row_h, h)
        height = -(-(y + row_h + MSDF_SPACING) // s) * s
        image = np.zeros((height, width, 4))
        image[:layout_h] = layout
        recs = []
        for (x0, y0, x1, y1), f, (gl, gt, gr, gb), cx, cy in placed:
            h, w = f.shape[:2]
            image[cy:cy + h, cx:cx + w] = f
            recs.append([x0, y0, x1, y1, cx / s, cy / s, (cx + w) / s, (cy + h) / s, gl / s, gt / s, gr / s, gb / s])
        images.append(np.round(image * 255).astype(np.uint8))
        records.append(recs)
    return images, records


# ------------------------------------------------------------------ review

def review_sheet(path, font, vectors, k=None):
    """Per glyph: the pack's cell (left) beside the outline's coverage at the same scale (right), on a dark ground."""
    k = k or font.scale
    tiles = []
    for code, cs in sorted(vectors.items()):
        cov, (ox, oy) = font.cell_of(code)
        h, w = cov.shape
        mine = outline.coverage(cs, w, h, k, origin=(ox, oy), ss=2)
        tiles.append(np.concatenate([cov, np.full((h, 2), 0.35), mine], 1))
    cols = 8
    rows = [tiles[i:i + cols] for i in range(0, len(tiles), cols)]
    th = max(t.shape[0] for t in tiles) + 6
    tw = max(t.shape[1] for t in tiles) + 6
    sheet = np.zeros((th * len(rows), tw * cols))
    for r, row in enumerate(rows):
        for c, t in enumerate(row):
            sheet[r * th:r * th + t.shape[0], c * tw:c * tw + t.shape[1]] = t
    img = (20 + sheet[..., None] * np.array([231, 229, 221])).clip(0, 255).astype(np.uint8)
    Image.fromarray(img, 'RGB').save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--pack', default=PACK)
    ap.add_argument('--out', help='output folder (default PACK/local)')
    ap.add_argument('--review', help='folder for review sheets')
    ap.add_argument('--fonts', help='only these font resources (comma separated, e.g. 032_font_aero_plain12)')
    ap.add_argument('--trace-cache', help='folder keeping each font\'s traces between runs (they depend on the pack\'s pages only)')
    args = ap.parse_args()
    global TRACE_CACHE
    TRACE_CACHE = args.trace_cache
    out = args.out or os.path.join(args.pack, 'local')
    report = json.load(open(os.path.join(args.pack, 'fonts.json')))
    boxes = json.load(open(os.path.join(args.pack, 'textures', fonts.GLYPH_BOXES)))
    only = set(args.fonts.split(',')) if args.fonts else None
    tex_dir, otf_dir = os.path.join(out, 'textures'), os.path.join(out, 'fonts')
    os.makedirs(tex_dir, exist_ok=True)
    os.makedirs(otf_dir, exist_ok=True)
    boxes_path = os.path.join(tex_dir, fonts.GLYPH_BOXES)
    local_boxes = json.load(open(boxes_path)) if os.path.exists(boxes_path) else {}
    for font_res, notes in sorted(report.items()):
        if only and font_res not in only:
            continue
        if not all(k in boxes for k in notes['keys']):
            continue
        font = GameFont(args.pack, font_res, notes['keys'], boxes)
        vectors, shape = vector_font(font)
        baseline = int(round(max(shape.zones))) if shape.zones else font.ascent
        write_otf(os.path.join(otf_dir, font_res + '.otf'), font, vectors, baseline)
        images, records = msdf_pages(font, vectors)
        for key, image, recs in zip(font.keys, images, records):
            Image.fromarray(image, 'RGBA').save(os.path.join(tex_dir, key + '.png'), optimize=True)
            local_boxes[key] = {'scale': font.scale, 'msdf': font.mode, 'glyphs': recs}
        nodes = sum(len(c) for cs in vectors.values() for c in cs)
        print('[font_vectors] %s: %d glyphs, %d segments, alignment heights %s, stem %s, bar %s, %d page(s) %s' % (
            font_res, len(vectors), nodes, ' '.join('%.2f' % z for z in shape.zones) or 'none',
            '%.2f' % shape.stem if shape.stem else 'none', '%.2f' % shape.bar if shape.bar else 'none', len(images),
            ' '.join('%dx%d' % (i.shape[1], i.shape[0]) for i in images)), flush=True)
        if args.review:
            os.makedirs(args.review, exist_ok=True)
            review_sheet(os.path.join(args.review, 'outline_%s.png' % font_res), font, vectors)
    with open(boxes_path, 'w') as f:
        json.dump(local_boxes, f, sort_keys=True, separators=(',', ':'))


if __name__ == '__main__':
    main()
