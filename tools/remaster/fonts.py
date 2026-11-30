#!/usr/bin/env python3
"""Dreamcast fonts for the remaster pack: the game's own font pages redrawn at 2x-8x the resolution from the
Dreamcast fonts, so menu and HUD text draws sharper. Run by build_pack.sh --dc.

  fonts.py --dc DIR --out PACK [--review DIR]   -> PACK/textures/<KEY>.png, PACK/textures/glyph_boxes.json, PACK/fonts.json

How the game draws text (game/frontend/text_glyphs_emit.c): each font page (a texture record of the font
resource, I4 or IA8, at most 96 x 85 texels) is loaded whole with tex_image_load_emit (clamped in s and t,
TLUT off, no mips) and every glyph is a texture rectangle over its box [x0..x1] x [y0..y1] (inclusive) of the
font metrics. So a page is one texture key (rdl_tmem.c tex_decode: fmt, size, w, h, clamp, the texel values),
the same wherever and whenever it is drawn, and a larger image under that key is sampled by the same rectangles.

Each replacement page is the N64 page at 2x or 8x with every N64 glyph box filled by the Dreamcast glyph of the same
character code (repack): the Dreamcast boxes are not 2x the N64 boxes (different packing, +-1-3 texels), so the
glyph's ink is placed in its box horizontally centred on the N64 glyph's ink and vertically on the font's
baseline (font_fit), inside a one-texel empty gutter where another box touches (gutters), resampled to fit where it
is wider. The glyphs keep their own size: MENULG's capitals are 18 texels where 2x the N64's are 22, and they stand on
the N64 baseline (the owner's choice over stretching them to 22). Glyphs
drawn at another height (the low colons of MENULG and MENUMD) are realigned: their ink centred vertically on 2x the N64
glyph's ink. Only a code the Dreamcast font lacks keeps the N64 glyph, enlarged. The N64 metrics (advances, kerning)
stay the game's, so text lands where the game puts it. Alpha is scaled by 13/15: the N64 I4 fonts top out at 13,
the Dreamcast ones at 15.

The fonts at 8x are drawn from glyph cells (glyph_atlas, ATLAS_FONTS): below the page layout, each glyph whole in a cell
of its own, its N64 box grown as far as the Dreamcast ink runs past it, on the N64 baseline with no gutters, so no glyph
is narrowed or shortened. textures/glyph_boxes.json lists each box and its cell, and the renderers (RHLEGlyphCells.swift,
Rush2049-Win/src/hle_glyph.c) draw a rectangle that samples exactly a glyph box from its cell, its screen rectangle grown
by the same amount: the glyph overhangs its box, the layout stays the game's. Any other rectangle samples the page layout.

The output is a function of the disc files and the repository's resources only (same bytes on every run).

Fonts replaced (Dreamcast font file -> N64 font resource; the 1ST_READ.BIN table at 0x8C0C4390 lists the
Dreamcast fonts in the order of N64 font resources 22-37): the ones drawn at 2x the N64 point size (SLOTS; PAK, the
Controller Pak note names, is the menus' rounded design where the N64 has Geneva), and the
7-point fonts the Dreamcast draws at about 2.3x (SMALL_SLOTS: HUDSM for hud_p7, MENUSM for aero_plain7 and
aero_plain7b), their ink resampled from that size to 2x first (size_ratio, dreamcast_font_at). Most pages are drawn at 8x
(PAGE_SCALES): the glyph rectangles are the N64 boxes, the Dreamcast ink fills about 2x of them, and the one-texel
gutters of the page layout cost a quarter of a 2x texel there instead of a whole one (at 2x a 4-texel '1' kept 2). A
glyph whose ink is larger than 2x its N64 box (larger_than_box; fonts.json lists them) only keeps its size in its cell.

Not replaced: DIGITSM (quiver7, the results' small digits; the DIGIT* fonts are the HUD lane's, drawn from the page
layout at 2x), and the debug font (MONACO9: its Dreamcast glyphs are drawn differently, '1', '<' and '>' twice the N64
width).
"""
import argparse, hashlib, json, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
RES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res')
sys.path.insert(0, os.path.join(ROOT, 'tools', 'dc'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'census'))
sys.path.insert(0, os.path.join(HERE, 'texpack'))

import numpy as np
from PIL import Image

# (Dreamcast font, N64 font resource, N64 metrics resource)
SLOTS = [
    ('DIGITLG', '023_font_quiver16', '039_fontmetrics_quiver16'),
    ('DIGITMD', '024_font_quiver12', '040_fontmetrics_quiver12'),
    ('DIGITXL', '026_font_quiver20', '042_fontmetrics_quiver20'),
    ('HUDLG', '027_font_hud_p16', '043_fontmetrics_hud_p16'),
    ('HUDMD', '028_font_hud_p12', '044_fontmetrics_hud_p12'),
    ('HUDXL', '030_font_hud_p20', '046_fontmetrics_hud_p20'),
    ('HUDXXL', '031_font_hud_p24', '047_fontmetrics_hud_p24'),
    ('MENULG', '032_font_aero_plain12', '048_fontmetrics_aero_plain12'),
    ('MENUMD', '033_font_aero_plain10', '049_fontmetrics_aero_plain10'),
    ('MENUTITLE', '035_font_aero_plain16', '051_fontmetrics_aero_plain16'),
    ('PAK', '036_font_geneva10', '052_fontmetrics_geneva10'),
]
# The 7-point fonts and the second 7-point menu font (Dreamcast font, N64 font resource, N64 metrics resource): the Dreamcast
# draws them at about 2.3x the N64 point size, so their ink is first resampled from that size to the page's scale (size_ratio, dreamcast_font_at). aero_plain7b is aero_plain7 with 16
# punctuation glyphs drawn differently (same metrics, same design); the Dreamcast lists TESTFONT, a grey test pattern, in its
# place, so it takes MENUSM too.
SMALL_SLOTS = [
    ('HUDSM', '029_font_hud_p7', '045_fontmetrics_hud_p7'),
    ('MENUSM', '034_font_aero_plain7', '050_fontmetrics_aero_plain7'),
    ('MENUSM', '037_font_aero_plain7b', '053_fontmetrics_aero_plain7b'),
]
SCALE = 2
# Page scale over the N64 page, per N64 font resource (SCALE for the rest). The glyph rectangles are the N64 boxes, and the
# Dreamcast ink is about as wide as 2x the box; the one-texel gutters (kept_gutters) take 2 texels of it, which at 2x squeezed
# a 4-texel '1' to 2. At 8x the gutters cost a quarter of a 2x texel, so the ink keeps its width wherever it fits the box.
DENSE_SCALE = 8
PAGE_SCALES = {res: DENSE_SCALE for res in (
    '027_font_hud_p16', '028_font_hud_p12', '030_font_hud_p20', '031_font_hud_p24',
    '032_font_aero_plain12', '033_font_aero_plain10', '035_font_aero_plain16',
    '029_font_hud_p7', '034_font_aero_plain7', '037_font_aero_plain7b', '036_font_geneva10')}
# The fonts whose glyphs are drawn from glyph cells (glyph_atlas): every font at DENSE_SCALE. The DIGIT* pages keep the page
# layout only.
ATLAS_FONTS = frozenset(PAGE_SCALES)
CELL_MARGIN = 1      # empty texels of the page kept around a glyph's ink inside its cell (the filter's reach)
CELL_SPACING = DENSE_SCALE   # empty texels between cells, and between the page and the first row of cells (mip levels)
GLYPH_BOXES = 'glyph_boxes.json'   # PACK/textures/GLYPH_BOXES: per page key, each glyph box and its cell
ALPHA_SCALE = 13 / 15
MIN_ROOM = 2         # 2x texels a glyph box keeps for ink between its gutters (kept_gutters)
GUTTER = 1           # empty 2x texels on each side of every glyph box (repack)
SIZE_TOLERANCE = 0.10  # a font whose glyphs are more than this far from 2x the N64's height is of another height
SHAPE_TOLERANCE = 3    # 2x texels a glyph's ink top or bottom may sit from 2x the N64's before it is realigned on the N64's
INK = 0.25           # coverage that counts as ink when measuring a font's size and baseline
SOLID = 0.99         # coverage of a texel whose grey is the ink's (page_rgba)
COVERED = 1 / 32     # coverage that counts when cutting out, centring and checking a glyph (its faint edges too)
KEY_MAGIC = b'R2049TEX1'
TEX_TYPE_I, TEX_TYPE_IA = 4, 3
DC_PIXEL = {0x0002: '4444', 0x0102: '565', 0x0202: '1555'}   # Dreamcast TXHD format word -> pvrtex pixel format


# ------------------------------------------------------------------ N64 side (the repository's resources)

class Page:
    """One texture record of an N64 font resource: the texture the game loads for the glyphs of one bank."""
    def __init__(self, name, width, height, tex_type, tex_siz, values):
        self.name, self.width, self.height = name, width, height
        self.tex_type, self.tex_siz = tex_type, tex_siz
        self.values = values          # (h, w) uint8: the texel values the RDP samples (I4: 0-15, IA8: the byte)

    @property
    def alpha(self):
        """Coverage 0..1 per texel, as the game's combiner takes it."""
        if self.tex_type == TEX_TYPE_I:
            return self.values / 15.0
        return (self.values & 15) / 15.0

    @property
    def key(self):
        """The texture key of this page as the game loads it (game/render/rdl_tmem.c tex_decode, tools/content/rdp.py
        key_bytes): clamped in s and t (mode 2), no TLUT, the texel values in row order, one byte each."""
        head = struct.pack('>BBHHBBB', self.tex_type, self.tex_siz, self.width, self.height, 2, 2, 0)
        return hashlib.sha256(KEY_MAGIC + head + self.values.tobytes()).hexdigest()[:16].upper()


def n64_pages(resource):
    """The texture records of an N64 font resource (a big-endian OBJS container, tools/census/objs.py):
    TXHD records of 0x24 bytes {name[16], u16 w, u16 h, u16 format (siz << 8 | type), s16 palette, u32 image offset
    in IMAG, ...}."""
    import objs
    d = open(os.path.join(RES, resource + '.bin'), 'rb').read()
    e = objs.directory(d)
    img0 = e['IMAG'][0]
    o, n = e['TXHD']
    pages = []
    for k in range(n):
        r = d[o + 0x24 * k:o + 0x24 * (k + 1)]
        name = r[:16].split(b'\0')[0].decode('ascii', 'replace')
        w, h, fmt, _pal, off = struct.unpack_from('>HHHhI', r, 16)
        tex_type, tex_siz = fmt & 0xFF, fmt >> 8
        start = img0 + off
        if (tex_type, tex_siz) == (TEX_TYPE_I, 0):
            raw = np.frombuffer(d, np.uint8, w * h // 2, start)
            values = np.stack([raw >> 4, raw & 15], -1).reshape(h, w)
        elif (tex_type, tex_siz) == (TEX_TYPE_IA, 1):
            values = np.frombuffer(d, np.uint8, w * h, start).reshape(h, w)
        else:
            raise ValueError('%s: page format type %d size %d' % (resource, tex_type, tex_siz))
        pages.append(Page(name, w, h, tex_type, tex_siz, values.astype(np.uint8)))
    return pages


def glyph_records(d):
    """Font metrics (N64 and Dreamcast alike): a 16-byte header, byte 12 the glyph count, then 12-byte records
    {u32 image, u8 code, u8 bank, u8 x0, y0, x1, y1 (inclusive), u16 0} (native/font.h NlFontGlyph)."""
    n = d[12]
    out = {}
    for i in range(n):
        code, bank, x0, y0, x1, y1 = d[16 + 12 * i + 4:16 + 12 * i + 10]
        out[code] = (bank, x0, y0, x1, y1)
    return out


# ------------------------------------------------------------------ Dreamcast side (your own disc)

class DreamcastFontFiles:
    """<FONT>FONTTEX.LZS / <FONT>FONTDAT.LZS from a disc folder or a folder of disc folders, each from the newest disc that has it."""
    def __init__(self, root):
        import gdfs
        from sources import disc_dirs, ip_bin
        discs = []
        for d in disc_dirs(root):
            disc = gdfs.Disc(d)
            discs.append((ip_bin(disc), disc))
        discs.sort(key=lambda x: x[0], reverse=True)
        self.files = {}
        for _, disc in discs:
            for path in disc.files:
                base = path.split('/')[-1].split(';')[0]
                self.files.setdefault(base, (disc, path))

    def get(self, name):
        import lzs
        if name not in self.files:
            return None
        disc, path = self.files[name]
        return lzs.decode(disc.get(path))

    def font(self, stem):
        """(coverage (h, w) float 0..1, {code: (bank, x0, y0, x1, y1)}) or None when the disc lacks the font."""
        import dcobjs, pvrtex
        tex, dat = self.get(stem + 'FONTTEX.LZS'), self.get(stem + 'FONTDAT.LZS')
        if tex is None or dat is None:
            return None
        (t,) = dcobjs.textures(tex)
        rgba = pvrtex.decode(tex, t['off'], t['w'], t['h'], DC_PIXEL[t['fmt']], vq=bool(t['w28'] & 0x2000))
        return rgba[..., 3] / 255.0, glyph_records(dat)


# ------------------------------------------------------------------ repacking

def ink_extent(a, axis, threshold=INK):
    """[first, last + 1) of the rows (axis 1) or columns (axis 0) with coverage of at least threshold, or None."""
    idx = np.nonzero((a >= threshold).any(axis=axis))[0]
    return (int(idx[0]), int(idx[-1]) + 1) if len(idx) else None


def glyph_extent(a, axis):
    """[first, last + 1) of the rows (axis 1) or columns (axis 0) of a glyph's ink, faint edges included (COVERED), less
    the specks: a run of covered lines with no solid texel (INK), set apart from the rest by an empty line, is another
    glyph's stray texel in the Dreamcast sheet (MENUTITLE's 'E' has one 7 rows above it), not part of this glyph. Parts
    with solid ink (a colon's dots, an accent) all count. None when nothing is covered."""
    covered = (a >= COVERED).any(axis=axis)
    solid = (a >= INK).any(axis=axis)
    keep, start = [], None
    for i, c in enumerate(list(covered) + [False]):
        if c and start is None:
            start = i
        elif not c and start is not None:
            if solid[start:i].any():
                keep.append((start, i))
            start = None
    if not keep:
        return ink_extent(a, axis, COVERED)
    return keep[0][0], keep[-1][1]


REFERENCE_CODES = [c for c in list(range(ord('0'), ord('9') + 1)) + list(range(ord('A'), ord('Z') + 1))
                   if c not in (ord('J'), ord('Q'))]   # glyphs without descenders: they set a font's size and baseline


def ink_box(alpha, glyph):
    """(columns, rows) ink extents of a glyph (bank, x0, y0, x1, y1) in a page's coverage, or None."""
    _, x0, y0, x1, y1 = glyph
    g = alpha[y0:y1 + 1, x0:x1 + 1]
    cols, rows = ink_extent(g, 0), ink_extent(g, 1)
    return (cols, rows) if cols and rows else None


def font_fit(n64_page_alpha, n64_glyphs, dc_alpha, dc_glyphs, scale=None):
    """(same height, baseline offset) of the Dreamcast glyphs against 2x the N64 ones. The glyphs keep their own size:
    `same height` is whether the median ink height of the reference glyphs is within SIZE_TOLERANCE of 2x the N64's
    (MENULG's capitals are 18 texels tall where 2x the N64's are 22: not the same); the offset (rows) is the median of 2x
    the N64 ink bottom minus the Dreamcast ink bottom, which puts the Dreamcast glyphs on the N64 baseline. `scale`: the
    page's scale over the N64 page (SCALE when None), the Dreamcast glyphs already at it (dreamcast_font_at)."""
    scale = scale or SCALE
    pairs = []
    for code in REFERENCE_CODES:
        if code in n64_glyphs and code in dc_glyphs:
            n = ink_box(n64_page_alpha[n64_glyphs[code][0]], n64_glyphs[code])
            d = ink_box(dc_alpha, dc_glyphs[code])
            if n and d:
                pairs.append((n, d))
    if not pairs:
        return True, 0
    height_ratio = float(np.median([scale * (n[1][1] - n[1][0]) / (d[1][1] - d[1][0]) for n, d in pairs]))
    dy = int(np.round(np.median([scale * n[1][1] - d[1][1] for n, d in pairs])))
    return abs(height_ratio - 1) <= SIZE_TOLERANCE, dy


def resampled(g, width, height):
    """Coverage g resampled to height x width (Lanczos)."""
    im = Image.fromarray(np.round(g * 65535).astype(np.int32), 'I')
    return np.asarray(im.resize((width, height), Image.LANCZOS), np.float64).clip(0, 65535) / 65535


STRIP_PAD = 4   # empty texels around each glyph when it is resampled on its own (dreamcast_font_at)


def dreamcast_font_at(dc_alpha, dc_glyphs, factor):
    """The Dreamcast font resampled by `factor` (Lanczos: area-weighted when shrinking), as (coverage, {code: box}).

    Each glyph box is resampled on its own, padded with STRIP_PAD empty texels on every side, so no neighbour's ink bleeds
    into it and every glyph is sampled on the same grid relative to its box: the Dreamcast boxes are line cells (the
    capitals' ink ends on the cells' last row), and the repack places ink by its rows in the box, so all glyphs keep one
    baseline. The padded boxes are laid side by side in a new sheet."""
    if factor == 1:
        return dc_alpha, dc_glyphs
    cells, x = [], 0
    for code, (_, x0, y0, x1, y1) in sorted(dc_glyphs.items()):
        width, height = x1 - x0 + 1 + 2 * STRIP_PAD, y1 - y0 + 1 + 2 * STRIP_PAD
        cell = np.zeros((height, width))
        cell[STRIP_PAD:height - STRIP_PAD, STRIP_PAD:width - STRIP_PAD] = dc_alpha[y0:y1 + 1, x0:x1 + 1]
        cells.append((code, x, resampled(cell, int(round(width * factor)), int(round(height * factor)))))
        x += cells[-1][2].shape[1]
    sheet = np.zeros((max(c.shape[0] for _, _, c in cells), x))
    boxes = {}
    for code, left, cell in cells:
        sheet[:cell.shape[0], left:left + cell.shape[1]] = cell
        boxes[code] = (0, left, 0, left + cell.shape[1] - 1, cell.shape[0] - 1)
    return sheet, boxes


def size_ratio(n64_page_alpha, n64_glyphs, dc_alpha, dc_glyphs):
    """The Dreamcast glyphs' size over the N64's: the geometric mean of the median ink height and median ink width ratios
    of the reference glyphs (the Dreamcast's 7-point fonts: 2.29 for MENUSM, its capitals 2.40x as tall and 2.18x as
    wide; 2.32 for HUDSM). One factor for both axes keeps the Dreamcast glyphs' proportions."""
    heights, widths = [], []
    for code in REFERENCE_CODES:
        if code in n64_glyphs and code in dc_glyphs:
            n = ink_box(n64_page_alpha[n64_glyphs[code][0]], n64_glyphs[code])
            d = ink_box(dc_alpha, dc_glyphs[code])
            if n and d:
                heights.append((d[1][1] - d[1][0]) / (n[1][1] - n[1][0]))
                widths.append((d[0][1] - d[0][0]) / (n[0][1] - n[0][0]))
    return float(np.sqrt(np.median(heights) * np.median(widths)))


def larger_than_box(n64_glyphs, dc_alpha, dc_glyphs, dc_scale):
    """The codes whose Dreamcast solid ink, at the N64's scale times SCALE, is wider or taller than SCALE times the N64 glyph
    box: no page scale fits them unsqueezed, since the game draws each glyph as a rectangle of its N64 box."""
    out = []
    for code, (_, x0, y0, x1, y1) in sorted(n64_glyphs.items()):
        if code not in dc_glyphs:
            continue
        _, u0, v0, u1, v1 = dc_glyphs[code]
        g = dc_alpha[v0:v1 + 1, u0:u1 + 1]
        cols, rows = ink_extent(g, 0), ink_extent(g, 1)
        if cols and rows and ((cols[1] - cols[0]) * SCALE / dc_scale > (x1 - x0 + 1) * SCALE + 0.01
                              or (rows[1] - rows[0]) * SCALE / dc_scale > (y1 - y0 + 1) * SCALE + 0.01):
            out.append(code)
    return out


def gutters(glyphs, code):
    """(left, right, top, bottom) empty 2x texels for the glyph's box: GUTTER on each side another box of its page touches.

    The renderer samples the glyph rectangles bilinearly, and at 2x a rectangle's edge pixels blend in the column (row)
    just outside its box: measured in the Mac app with a probe page (first and last column of every box coloured).
    The N64 pages pack the boxes edge to edge, so that column is the neighbouring glyph's edge, and the Dreamcast ink
    there showed as thin lines beside letters. A side with no box against it needs no gutter."""
    b, x0, y0, x1, y1 = glyphs[code]
    left = right = top = bottom = 0
    for other, (b2, u0, v0, u1, v1) in glyphs.items():
        if other == code or b2 != b:
            continue
        if v0 <= y1 and y0 <= v1:
            left |= u1 == x0 - 1
            right |= u0 == x1 + 1
        if u0 <= x1 and x0 <= u1:
            top |= v1 == y0 - 1
            bottom |= v0 == y1 + 1
    return tuple(GUTTER * int(v) for v in (left, right, top, bottom))


def trim_faint(ink, axis, limit):
    """ink less its outer rows (axis 0) or columns (axis 1) of faint coverage (below INK), the fainter side first, until
    it is at most `limit` long or the next line holds solid ink; and how many lines came off the start."""
    lines = ink if axis == 0 else ink.T
    start, end = 0, lines.shape[0]
    while end - start > limit:
        faint_start, faint_end = lines[start].max() < INK, lines[end - 1].max() < INK
        if faint_start and (not faint_end or lines[start].sum() <= lines[end - 1].sum()):
            start += 1
        elif faint_end:
            end -= 1
        else:
            break
    out = lines[start:end]
    return (out if axis == 0 else out.T), start


def kept_gutters(glyphs, code, ink_width, ink_height, scale=None):
    """The glyph's gutters(), on every side another box touches, however narrow its ink: the renderer's texture rectangles
    filter half a texel past their box, so ink in a box's edge row or column shows beside the glyph that touches it (a
    ';' let into its edge drew a tick beside the '1' of LAP 1/3). Ink wider than the room is resampled to fit; only a box
    too small to keep MIN_ROOM 2x texels between its gutters goes without them on that axis. The gutters are one texel at
    any page scale (the filter's reach is half a texel of the page), so a page at a higher scale gives the ink more of
    the box."""
    scale = scale or SCALE
    _, x0, y0, x1, y1 = glyphs[code]
    bw, bh = (x1 - x0 + 1) * scale, (y1 - y0 + 1) * scale
    gl, gr, gt, gb = gutters(glyphs, code)
    min_room = MIN_ROOM * scale // SCALE
    if bw - gl - gr < min_room:
        gl = gr = 0
    if bh - gt - gb < min_room:
        gt = gb = 0
    return gl, gr, gt, gb


def baseline_raise(n64_glyphs, dc_alpha, dc_glyphs, dy, scale=None):
    """2x texels the shared baseline goes up from the N64's so that every reference glyph's ink (faint edges included)
    stays clear of its box's bottom gutter (kept_gutters); at most SHAPE_TOLERANCE (2x texels)."""
    scale = scale or SCALE
    need = 0
    for code in REFERENCE_CODES:
        if code not in n64_glyphs or code not in dc_glyphs:
            continue
        _, dx0, dy0, dx1, dy1 = dc_glyphs[code]
        g = dc_alpha[dy0:dy1 + 1, dx0:dx1 + 1]
        cols, rows = glyph_extent(g, 0), glyph_extent(g, 1)
        solid_cols, solid_rows = ink_extent(g, 0), ink_extent(g, 1)
        if not (cols and rows and solid_cols and solid_rows):
            continue
        _, x0, y0, x1, y1 = n64_glyphs[code]
        bh = (y1 - y0 + 1) * scale
        _, _, gt, gb = kept_gutters(n64_glyphs, code, solid_cols[1] - solid_cols[0], solid_rows[1] - solid_rows[0], scale)
        if rows[1] - rows[0] <= bh - gt - gb:
            need = max(need, rows[1] + dy - (bh - gb))
    return min(need, SHAPE_TOLERANCE * scale // SCALE)


def ink_top(g, rows, n64_box, same_height, dy, n64_dy, scale):
    """(top, realigned): the row of the N64 glyph's box (at the page's scale) where the Dreamcast glyph g's ink, rows
    [rows[0], rows[1]) of g, starts, for the font's baseline offset dy (n64_dy: the offset that puts it on the N64
    baseline, font_fit; dy is that raised as far as repack's gutters need). The ink keeps the baseline unless its solid ink
    sits more than SHAPE_TOLERANCE from 2x the N64's (MENULG's and MENUMD's colons sit low): then it is realigned, its
    solid ink centred vertically on the N64 glyph's solid ink."""
    shape_tolerance = SHAPE_TOLERANCE * scale // SCALE
    top = rows[0] + dy
    # the solid ink's top and bottom (faint edges aside) against 2x the N64's
    n_solid, d_solid = ink_extent(n64_box, 1), ink_extent(g, 1)
    # (a font of another height is judged by the bottom only: its tops differ by the size; and a glyph on the baseline that
    # only runs higher, PAK's accented capitals over geneva10's flattened ones, keeps the baseline)
    top_off = d_solid[0] + dy - scale * n_solid[0] if n_solid and d_solid else 0
    bottom_off = d_solid[1] + dy - scale * n_solid[1] if n_solid and d_solid else 0
    taller_on_baseline = abs(bottom_off) <= shape_tolerance and top_off < 0
    if n_solid and d_solid and max(abs(top_off) if same_height and not taller_on_baseline else 0,
                                   abs(bottom_off)) > shape_tolerance:
        solid_top = d_solid[0] - rows[0]
        solid_height = d_solid[1] - d_solid[0]
        top = int(np.floor(scale * (n_solid[0] + n_solid[1]) / 2 - solid_height / 2 - solid_top + 0.5)) + dy - n64_dy
        return top, True
    return top, False


def ink_left(n64_box, ink_width, scale):
    """The column of the N64 glyph's box (at the page's scale) where ink `ink_width` texels wide starts: centred on the N64
    glyph's ink (its faint edges too), or on the box when the N64 glyph is empty."""
    n_cols = ink_extent(n64_box, 0, COVERED)
    centre = scale * (n_cols[0] + n_cols[1]) / 2 if n_cols else n64_box.shape[1] * scale / 2
    return int(np.floor(centre - ink_width / 2 + 0.5))


def repack(stem, pages, n64_glyphs, dc_alpha, dc_glyphs, scale=None):
    """The 2x replacement of each page (list of (h*2, w*2) coverage arrays) and per-glyph notes.

    Each Dreamcast glyph's ink is placed in the N64 glyph's 2x box: horizontally centred on the N64 glyph's ink,
    vertically by the font's baseline offset. Where that ink rectangle runs past the box inside its gutters (gutters()),
    it is resampled to fit (the Dreamcast boxes are not exactly 2x the N64 ones: a texel or two either way).

    `scale`: the replacement pages' scale over the N64 pages (SCALE when None); the Dreamcast glyphs are given at that
    scale (dreamcast_font_at). Lengths in 2x texels (SHAPE_TOLERANCE, MIN_ROOM) scale with it; the gutters stay one texel."""
    scale = scale or SCALE
    shape_tolerance = SHAPE_TOLERANCE * scale // SCALE
    page_alpha = [p.alpha for p in pages]
    same_height, n64_dy = font_fit(page_alpha, n64_glyphs, dc_alpha, dc_glyphs, scale)
    # one vertical offset for every glyph, so all letters share one baseline: the N64 baseline, raised as far as the
    # flat-bottomed glyphs need to clear their bottom gutters (a glyph slid on its own would sit off the line)
    dy = n64_dy - baseline_raise(n64_glyphs, dc_alpha, dc_glyphs, n64_dy, scale)
    out = [np.zeros((p.height * scale, p.width * scale)) for p in pages]
    notes = {'scale': scale, 'same_height': same_height, 'baseline_offset': dy, 'missing': [], 'realigned': [], 'faint_trimmed': {}, 'fitted': {},
             'narrowed_in_page': {}, 'slid': []}
    for code, (b, x0, y0, x1, y1) in sorted(n64_glyphs.items()):
        if b >= len(pages):
            continue
        bw, bh = (x1 - x0 + 1) * scale, (y1 - y0 + 1) * scale
        box = np.zeros((bh, bw))
        n64_box = page_alpha[b][y0:y1 + 1, x0:x1 + 1]
        g = None
        if code in dc_glyphs:
            _, dx0, dy0, dx1, dy1 = dc_glyphs[code]
            g = dc_alpha[dy0:dy1 + 1, dx0:dx1 + 1]
        cols, rows = (glyph_extent(g, 0), glyph_extent(g, 1)) if g is not None else (None, None)
        ink = top = None
        if cols:
            ink = g[rows[0]:rows[1], cols[0]:cols[1]]
            top, realigned = ink_top(g, rows, n64_box, same_height, dy, n64_dy, scale)
            if realigned:
                notes['realigned'].append(code)
        if ink is None:
            # no Dreamcast glyph (or an empty one): the N64 glyph, enlarged
            box[:] = np.kron(n64_box, np.ones((scale, scale)))
            if g is None:
                notes['missing'].append(code)
        else:
            solid_cols, solid_rows = ink_extent(ink, 0), ink_extent(ink, 1)
            gl, gr, gt, gb = kept_gutters(n64_glyphs, code, *(
                (e[1] - e[0]) if e else n for e, n in ((solid_cols, ink.shape[1]), (solid_rows, ink.shape[0]))), scale)
            # faint edge lines that do not fit go first; only solid ink is resampled to fit
            size = ink.shape
            ink, cut_top = trim_faint(ink, 0, bh - gt - gb)
            top += cut_top
            ink, _ = trim_faint(ink, 1, bw - gl - gr)
            if ink.shape != size:
                notes['faint_trimmed'][code] = size[0] - ink.shape[0] + size[1] - ink.shape[1]
            left = ink_left(n64_box, ink.shape[1], scale)
            w, h = ink.shape[1], ink.shape[0]
            # the ink rectangle, slid inside [gl, bw - gr) when it fits, else trimmed to it (and the ink resampled)
            left = min(max(left, gl), bw - gr - w) if w <= bw - gl - gr else gl
            # vertically the ink keeps the shared baseline: ink that runs into the top gutter is resampled shorter from
            # the top down; only ink that runs past the bottom gutter is slid up (off the baseline: descenders, marks)
            bottom = top + h
            if bottom > bh - gb:
                bottom = bh - gb
                notes['slid'].append(code)
            top = max(min(bottom - h, bottom - 1), gt) if bottom - h >= gt else gt
            right = min(left + w, bw - gr)
            if (right - left, bottom - top) != (w, h):
                notes['fitted'][code] = max(w - (right - left), h - (bottom - top))
                ink = resampled(ink, right - left, bottom - top)
            box[top:bottom, left:right] = ink
            # the solid ink's loss against the Dreamcast glyph's at this scale (faint lines trimmed, then resampling), in
            # texels of the page
            placed_cols, placed_rows = ink_extent(ink, 0), ink_extent(ink, 1)
            lost = tuple(max(0, (e[1] - e[0]) - (p[1] - p[0])) if e and p else 0
                         for e, p in ((solid_cols, placed_cols), (solid_rows, placed_rows)))
            if lost != (0, 0):
                notes['narrowed_in_page'][code] = lost
        out[b][y0 * scale:y0 * scale + bh, x0 * scale:x0 * scale + bw] = box
    return out, notes


def glyph_atlas(pages, n64_glyphs, dc_alpha, dc_glyphs, page_covs, scale):
    """Every glyph drawn from a cell of its own, below the page layout: (images, boxes, notes).

    The game draws a glyph as a rectangle over its N64 box, and the N64 pages pack the boxes edge to edge, so in the page
    layout (repack) a Dreamcast glyph larger than 2x its box is resampled smaller, and every glyph gives up the gutters. A
    cell holds the Dreamcast glyph whole: the N64 box, grown on each side as far as the ink runs past it (and CELL_MARGIN
    for the filter), with the ink where repack would place it (centred on the N64 ink, on the N64 baseline, the realigned
    glyphs centred on the N64 ink vertically) and no other glyph's ink near it. The renderer draws a rectangle that samples
    exactly a glyph's box from the cell instead, its screen rectangle grown by the same amount, so the ink keeps its size
    and overhangs the box; the text layout (the N64 advances and positions) stays the game's.

    images: per page, the coverage of page_covs[b] (the page layout, scale x the N64 page, sampled by any other rectangle)
    with the cells packed in rows below it, CELL_SPACING texels apart; the width stays the page's, the height a multiple of
    `scale`, so the page layout keeps its texel coordinates. boxes: per page, one record per glyph
    [x0, y0, x1, y1, u0, v0, u1, v1, left, top, right, bottom]: the N64 box (inclusive, N64 texels), its cell (in N64
    texel units of the image: image texels / scale, end exclusive) and how far the cell runs past the box on each side
    (N64 texels). notes: 'baseline_offset' and 'realigned' as repack's (the N64 baseline: no gutters to clear), 'overhang' {code: (left, top, right, bottom)} for the cells larger than their box, and
    'narrowed' {code: (columns, rows)}: the solid ink each cell lost against the Dreamcast glyph (none: the measure that
    keeps it so)."""
    page_alpha = [p.alpha for p in pages]
    same_height, n64_dy = font_fit(page_alpha, n64_glyphs, dc_alpha, dc_glyphs, scale)
    cells = [[] for _ in pages]
    notes = {'baseline_offset': n64_dy, 'realigned': [], 'overhang': {}, 'narrowed': {}}
    for code, (b, x0, y0, x1, y1) in sorted(n64_glyphs.items()):
        if b >= len(pages):
            continue
        bw, bh = (x1 - x0 + 1) * scale, (y1 - y0 + 1) * scale
        n64_box = page_alpha[b][y0:y1 + 1, x0:x1 + 1]
        g = None
        if code in dc_glyphs:
            _, dx0, dy0, dx1, dy1 = dc_glyphs[code]
            g = dc_alpha[dy0:dy1 + 1, dx0:dx1 + 1]
        cols, rows = (glyph_extent(g, 0), glyph_extent(g, 1)) if g is not None else (None, None)
        if cols:
            ink = g[rows[0]:rows[1], cols[0]:cols[1]]
            top, realigned = ink_top(g, rows, n64_box, same_height, n64_dy, n64_dy, scale)
            if realigned:
                notes['realigned'].append(code)
            left = ink_left(n64_box, ink.shape[1], scale)
            cx0, cy0 = min(0, left - CELL_MARGIN), min(0, top - CELL_MARGIN)
            cx1, cy1 = max(bw, left + ink.shape[1] + CELL_MARGIN), max(bh, top + ink.shape[0] + CELL_MARGIN)
        else:
            # no Dreamcast glyph (or an empty one): the N64 glyph, enlarged, in a cell of its box
            ink, top, left = np.kron(n64_box, np.ones((scale, scale))), 0, 0
            cx0, cy0, cx1, cy1 = 0, 0, bw, bh
        cell = np.zeros((cy1 - cy0, cx1 - cx0))
        cell[top - cy0:top - cy0 + ink.shape[0], left - cx0:left - cx0 + ink.shape[1]] = ink
        grow = (-cx0, -cy0, cx1 - bw, cy1 - bh)
        if any(grow):
            notes['overhang'][code] = tuple(v / scale for v in grow)
        if cols:
            want, got = (ink_extent(g, 0), ink_extent(g, 1)), (ink_extent(cell, 0), ink_extent(cell, 1))
            lost = tuple(max(0, (w[1] - w[0]) - ((c[1] - c[0]) if c else 0)) if w else 0 for w, c in zip(want, got))
            if lost != (0, 0):
                notes['narrowed'][code] = lost
        cells[b].append(((x0, y0, x1, y1), cell, (-cx0, -cy0), grow))
    images, boxes = [], []
    for page, cov, page_cells in zip(pages, page_covs, cells):
        width = page.width * scale
        placed, x, y, row_height = [], CELL_SPACING, page.height * scale + CELL_SPACING, 0
        for box, cell, origin, grow in page_cells:
            h, w = cell.shape
            if w + 2 * CELL_SPACING > width:
                raise ValueError('%s: a glyph cell %d texels wide does not fit the page' % (page.name, w))
            if x + w + CELL_SPACING > width:
                x, y, row_height = CELL_SPACING, y + row_height + CELL_SPACING, 0
            placed.append((box, cell, origin, grow, x, y))
            x += w + CELL_SPACING
            row_height = max(row_height, h)
        height = -(-(y + row_height + CELL_SPACING) // scale) * scale
        image = np.zeros((height, width))
        image[:cov.shape[0], :cov.shape[1]] = cov
        records = []
        for (x0, y0, x1, y1), cell, (ox, oy), (gl, gt, gr, gb), cx, cy in placed:
            h, w = cell.shape
            image[cy:cy + h, cx:cx + w] = cell
            records.append([x0, y0, x1, y1, cx / scale, cy / scale, (cx + w) / scale, (cy + h) / scale,
                            gl / scale, gt / scale, gr / scale, gb / scale])
        images.append(image)
        boxes.append(records)
    return images, boxes, notes


def page_rgba(page, coverage):
    """The replacement texels as the renderer takes them (RGBA8, like the decode of the page's format): I4: r = g = b =
    a = intensity; IA8: grey and alpha, the grey following the coverage as the N64 fonts' do. The game's combiner
    multiplies the texel grey by its text colour and blends by the alpha (non-premultiplied), so a partly covered texel
    draws darker: that is the letters' contrast on a button of their own colour (the highlighted row's yellow on yellow),
    and it is kept. Only the empty texels (alpha 0) take the grey of the nearest solid ink texel (bleed_grey): at 2x the
    bilinear filter samples them beside every glyph edge, and black there drew a dark stripe beside a narrow 'I'."""
    a = np.clip(coverage * ALPHA_SCALE, 0, 1)
    v = np.round(a * 255).astype(np.uint8)
    grey = np.where(coverage > 0, v, bleed_grey(v, coverage))
    if page.tex_type == TEX_TYPE_I:
        return np.stack([grey, grey, grey, v], -1)
    alpha = np.round(np.clip(coverage, 0, 1) * 255).astype(np.uint8)
    return np.stack([grey, grey, grey, alpha], -1)


def bleed_grey(grey, coverage):
    """grey with every texel given the grey of the nearest fully covered texel (SOLID)."""
    from scipy import ndimage
    solid = coverage >= SOLID
    if not solid.any():
        return grey
    _, (iy, ix) = ndimage.distance_transform_edt(~solid, return_indices=True)
    return grey[iy, ix]


def review_sheet(path, rows):
    """Each page: N64 (nearest, at the replacement's scale) above the replacement, on a dark background."""
    tiles = []
    for label, n64_cov, new_cov in rows:
        k = new_cov.shape[0] // n64_cov.shape[0]
        a = np.kron(n64_cov, np.ones((k, k)))
        both = np.concatenate([a, np.full((4, a.shape[1]), 0.3), new_cov], 0)
        tiles.append(both)
    width = max(t.shape[1] for t in tiles)
    sheet = np.concatenate([np.pad(t, ((0, 8), (0, width - t.shape[1]))) for t in tiles], 0)
    img = (24 + sheet[..., None] * np.array([231, 229, 221])).clip(0, 255).astype(np.uint8)
    Image.fromarray(np.kron(img, np.ones((2, 2, 1), np.uint8)), 'RGB').save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--dc', required=True, help='Dreamcast GD-ROM folder (.gdi + tracks) or a folder of such folders')
    ap.add_argument('--out', required=True, help='the pack folder (writes textures/<KEY>.png and fonts.json)')
    ap.add_argument('--review', help='folder for review sheets (N64 page above its replacement)')
    args = ap.parse_args()
    files = DreamcastFontFiles(args.dc)
    tex_dir = os.path.join(args.out, 'textures')
    os.makedirs(tex_dir, exist_ok=True)
    if args.review:
        os.makedirs(args.review, exist_ok=True)
    report, glyph_boxes = {}, {}
    for dc_stem, font_res, metrics_res in SLOTS + SMALL_SLOTS:
        dc = files.font(dc_stem)
        if dc is None:
            print('[fonts] %s: not on the disc(s), %s stays the N64\'s' % (dc_stem, font_res), flush=True)
            continue
        dc_alpha, dc_glyphs = dc
        pages = n64_pages(font_res)
        n64_glyphs = glyph_records(open(os.path.join(RES, metrics_res + '.bin'), 'rb').read())
        scale = PAGE_SCALES.get(font_res, SCALE)
        dc_scale = (size_ratio([p.alpha for p in pages], n64_glyphs, dc_alpha, dc_glyphs)
                    if (dc_stem, font_res, metrics_res) in SMALL_SLOTS else SCALE)
        too_large = larger_than_box(n64_glyphs, dc_alpha, dc_glyphs, dc_scale)
        dc_alpha, dc_glyphs = dreamcast_font_at(dc_alpha, dc_glyphs, scale / dc_scale)
        covs, notes = repack(dc_stem, pages, n64_glyphs, dc_alpha, dc_glyphs, scale)
        notes['dreamcast_scale'] = round(dc_scale, 3)
        notes['larger_than_box'] = too_large
        images = covs
        if font_res in ATLAS_FONTS:
            images, boxes, cell_notes = glyph_atlas(pages, n64_glyphs, dc_alpha, dc_glyphs, covs, scale)
            notes.update(cell_notes)
            for page, records in zip(pages, boxes):
                glyph_boxes[page.key] = {'scale': scale, 'glyphs': records}
        else:
            notes['narrowed'] = notes['narrowed_in_page']   # drawn from the page layout
        keys = []
        for page, image in zip(pages, images):
            Image.fromarray(page_rgba(page, image), 'RGBA').save(os.path.join(tex_dir, page.key + '.png'))
            keys.append(page.key)
        if args.review:
            review_sheet(os.path.join(args.review, 'font_%s.png' % dc_stem),
                         [(p.key, p.alpha, c) for p, c in zip(pages, covs)])
        report[font_res] = dict(dreamcast=dc_stem, keys=keys, **notes)
        lost = [max(v) * SCALE / scale for v in notes['narrowed'].values()]
        overhang = [max(v) for v in notes.get('overhang', {}).values()]
        print('[fonts] %s <- %s: %d page(s) at %dx %s, %s, baseline %+d, %s, %d glyph(s) narrowed (by at most %.2f 2x '
              'texel(s); %d larger than their N64 box, %d overhanging it by at most %.2f N64 texel(s)), realigned on the '
              'N64 ink: %s%s' % (
            font_res, dc_stem, len(pages), scale, ' '.join(keys), 'same height' if notes['same_height'] else 'another height',
            notes['baseline_offset'], 'glyph cells' if font_res in ATLAS_FONTS else 'page layout',
            len(notes['narrowed']), max(lost, default=0), len(notes['larger_than_box']), len(overhang), max(overhang, default=0),
            ''.join(chr(c) if c < 128 else bytes([c]).decode('mac_roman') for c in notes['realigned']) or 'none',
            (', no Dreamcast glyph for %s' % notes['missing']) if notes['missing'] else ''), flush=True)
    with open(os.path.join(tex_dir, GLYPH_BOXES), 'w') as f:
        json.dump(glyph_boxes, f, sort_keys=True, separators=(',', ':'))
    with open(os.path.join(args.out, 'fonts.json'), 'w') as f:
        json.dump(report, f, indent=1, sort_keys=True)


if __name__ == '__main__':
    main()
