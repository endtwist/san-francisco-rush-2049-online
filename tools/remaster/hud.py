#!/usr/bin/env python3
"""The race HUD for the remaster pack, redrawn as geometry at 8x the N64: the speedometer, timer and lap digit pages,
the odometer strip (every roll window), the speedometer and timer frames, the progress bar and its markers, the minimap
dots and the minimap of every track. Run by build_pack.sh.

  hud.py --out PACK [--dc DIR] [--review DIR]   -> PACK/textures/<KEY>.png (+ PACK/hud.json, review sheets)

At 2560x1440 an N64 texel covers about 8 screen pixels, so a 2x page (the fonts, the Dreamcast HUD art) still shows its
texels. These textures are 7-segment digits, chamfered frames, discs, lines and flat colour cells: each is drawn from its
shapes (supersampled coverage, SUPERSAMPLE x SUPERSAMPLE samples per texel), not enlarged from texels.

Every replacement keeps its N64 texture's layout, scaled by SCALE: the game samples it with the same rectangles.
  - Digit pages (DIGIT_FONTS, N64 font resources quiver12/16/20; the Dreamcast fonts DIGITMD/LG/XL are the same design at
    2x): 7-segment digits in the Dreamcast glyphs' proportions, measured from the disc (SegmentDesign.measure; needs --dc).
    A digit keeps the Dreamcast glyph's aspect: when it is wider than the N64 glyph box allows (box less its gutters), it
    is drawn smaller as a whole, never narrower (digit_pages).
  - ODOMETER (resource 64, 16x88, two columns of rolling digit cells): the game draws 16x8 windows of it at every row
    offset as the digits roll, each window its own key; the strip is redrawn whole and every window cut from it (odometer).
  - SPEEDBG, SPEEDBG2, ELAPSEBG, ELAPSEBG2: the Dreamcast frame's design (thin rim, dark band, cut corners; FRAME_*)
    over the N64 frame's extent, in the N64's colours (frame).
  - RADAR_LG and RADAR_MD (the progress bars, one to three and four players), MAPDOT (the minimap's player dots),
    RADARBLIP (the progress bar's markers: flat colour cells, enlarged exactly).
  - The minimap: the game rasterises the track's road points into MAP_LG (64x64 4-bit; MAP_MD, 32x32, for four
    players) when the race starts (game/hud/AnimateTrackMap.c), so its key depends on the track, the direction (forward
    or backward route) and the mirror setting. minimaps() runs the same rasterisation on the route resources to get each
    key, and draws the road as a stroked line through the same points at 8x.

The output is a function of the repository's resources and (for the digit pages) the disc files: same bytes every run.
"""
import argparse, hashlib, json, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
RES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res')
sys.path.insert(0, os.path.join(ROOT, 'tools', 'census'))
sys.path.insert(0, HERE)

import numpy as np
from PIL import Image

SCALE = 8            # replacement texels per N64 texel
SUPERSAMPLE = 4      # coverage samples per replacement texel, each way
KEY_MAGIC = b'R2049TEX1'
HUD_RESOURCE = 64    # hud_gauges_lg: the race HUD's records
HUD_MD_RESOURCE = 66 # hud_gauges_md: the four-player HUD's (its minimap MAP_MD)
CLAMP = 2            # the HUD textures are drawn clamped in s and t
TLUT_RGBA16 = 2


# ------------------------------------------------------------------ drawing

def coverage(height, width, inside):
    """(height, width) coverage 0..1 of a shape: inside(x, y) -> bool array, x and y in texels of the output (a texel
    (i, j) is the square [j, j+1) x [i, i+1))."""
    ys, xs = np.mgrid[0:height, 0:width].astype(np.float64)
    out = np.zeros((height, width))
    steps = (np.arange(SUPERSAMPLE) + 0.5) / SUPERSAMPLE
    for oy in steps:
        for ox in steps:
            out += inside(xs + ox, ys + oy)
    return out / SUPERSAMPLE ** 2


def paint(img, cov, rgb, alpha=255):
    """img (h, w, 4) float RGBA, straight alpha, with colour rgb laid over it at coverage cov (the 'over' operator)."""
    a = cov * (alpha / 255.0)
    under = img[..., 3]
    out_a = a + under * (1 - a)
    safe = np.where(out_a > 0, out_a, 1)
    for c in range(3):
        img[..., c] = (rgb[c] * a + img[..., c] * under * (1 - a)) / safe
    img[..., 3] = out_a


def blank(height, width):
    return np.zeros((height, width, 4))


def to_rgba8(img):
    """Float RGBA (alpha 0..1) -> uint8, every see-through texel given the colour of the nearest texel that is not (the
    renderer filters bilinearly and blends non-premultiplied: black there would draw dark edges)."""
    from scipy import ndimage
    out = np.zeros(img.shape, np.uint8)
    out[..., :3] = np.round(np.clip(img[..., :3], 0, 255))
    out[..., 3] = np.round(np.clip(img[..., 3], 0, 1) * 255)
    clear = out[..., 3] == 0
    if clear.any() and not clear.all():
        _, (iy, ix) = ndimage.distance_transform_edt(clear, return_indices=True)
        out[..., :3] = out[iy, ix, :3]
    return out


def polygon_inside(points):
    """inside(x, y) of a convex polygon given counter-clockwise or clockwise (any consistent order)."""
    pts = np.asarray(points, np.float64)
    area = np.sum(pts[:, 0] * np.roll(pts[:, 1], -1) - np.roll(pts[:, 0], -1) * pts[:, 1])
    sign = 1 if area > 0 else -1

    def inside(x, y):
        ok = np.ones(np.broadcast(x, y).shape, bool)
        for (x0, y0), (x1, y1) in zip(pts, np.roll(pts, -1, 0)):
            ok &= sign * ((x1 - x0) * (y - y0) - (y1 - y0) * (x - x0)) >= 0
        return ok
    return inside


def union(*shapes):
    def inside(x, y):
        ok = np.zeros(np.broadcast(x, y).shape, bool)
        for s in shapes:
            ok |= s(x, y)
        return ok
    return inside


# ------------------------------------------------------------------ strokes (the odometer's and the map dots' numerals)

def segment_distance(x, y, a, b):
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    t = np.clip(((x - ax) * dx + (y - ay) * dy) / max(dx * dx + dy * dy, 1e-12), 0, 1)
    return np.hypot(x - (ax + t * dx), y - (ay + t * dy))


def arc_distance(x, y, centre, radius, start, end):
    """Distance to the arc of the circle (centre, radius) from angle start to end (degrees, y down, clockwise on screen
    as the angle grows; end > start)."""
    cx, cy = centre
    ang = np.degrees(np.arctan2(y - cy, x - cx))
    rel = np.mod(ang - start, 360)
    on = rel <= (end - start)
    d_on = np.abs(np.hypot(x - cx, y - cy) - radius)
    ends = [(cx + radius * np.cos(np.radians(a)), cy + radius * np.sin(np.radians(a))) for a in (start, end)]
    d_end = np.minimum(np.hypot(x - ends[0][0], y - ends[0][1]), np.hypot(x - ends[1][0], y - ends[1][1]))
    return np.where(on, d_on, d_end)


# A rounded sans numeral per digit, as strokes in a 12 x 16 box (y down): ('line', (x0, y0), (x1, y1)) or
# ('arc', (cx, cy), r, start, end) with angles in degrees (0 = right, 90 = down; end > start, clockwise on screen).
NUMERAL_BOX = (12.0, 16.0)
NUMERALS = {
    0: [('arc', (6, 6), 4, 180, 360), ('line', (2, 6), (2, 10)), ('line', (10, 6), (10, 10)), ('arc', (6, 10), 4, 0, 180)],
    1: [('line', (7, 1.6), (7, 14.4)), ('line', (7, 1.6), (3.4, 4.8))],
    2: [('arc', (6, 5.6), 4, 180, 390), ('line', (9.46, 7.6), (2, 14.4)), ('line', (2, 14.4), (10.4, 14.4))],
    3: [('arc', (6, 4.9), 3.3, 200, 450), ('arc', (6, 10.9), 3.6, 270, 520)],
    4: [('line', (8.6, 1.6), (1.6, 10.6)), ('line', (1.6, 10.6), (10.6, 10.6)), ('line', (8.6, 1.6), (8.6, 14.4))],
    5: [('line', (10, 1.6), (3, 1.6)), ('line', (3, 1.6), (2.6, 7.8)), ('arc', (6, 10.4), 4.1, 215, 505)],
    6: [('arc', (6, 10.4), 3.9, 0, 360), ('line', (9.2, 1.6), (2.2, 9.7))],
    7: [('line', (1.6, 1.6), (10.4, 1.6)), ('line', (10.4, 1.6), (4.6, 14.4))],
    8: [('arc', (6, 4.6), 3.1, 0, 360), ('arc', (6, 11.0), 3.5, 0, 360)],
    9: [('arc', (6, 5.6), 3.9, 0, 360), ('line', (9.8, 6.3), (3.4, 14.4))],
}
NUMERAL_STROKE = 2.8   # stroke width in the 12 x 16 box


def numeral_inside(digit, left, top, height, stroke=NUMERAL_STROKE):
    """inside(x, y) of the numeral drawn in the box [left, left + height * 12/16) x [top, top + height)."""
    k = height / NUMERAL_BOX[1]

    def inside(x, y):
        u, v = (x - left) / k, (y - top) / k
        d = np.full(np.broadcast(u, v).shape, np.inf)
        for s in NUMERALS[digit]:
            if s[0] == 'line':
                d = np.minimum(d, segment_distance(u, v, s[1], s[2]))
            else:
                d = np.minimum(d, arc_distance(u, v, s[1], s[2], s[3], s[4]))
        return d <= stroke / 2
    return inside


# ------------------------------------------------------------------ N64 records

class HudRecord:
    """A 4-bit colour-indexed texture record of an N64 resource (tools/census/objs.py), as the game draws it: an RGBA16
    palette (TLUT), clamped."""
    def __init__(self, blob, header, palettes):
        self.name, self.w, self.h = header['name'], header['w'], header['h']
        if header['bits'] != 4:
            raise ValueError('%s: %d-bit texels' % (self.name, header['bits']))
        raw = np.frombuffer(blob, np.uint8, self.w * self.h // 2, header['off']).reshape(self.h, self.w // 2)
        self.values = np.stack([raw >> 4, raw & 15], -1).reshape(self.h, self.w).astype(np.uint8)
        p = palettes[header['pal']]
        n = min(p['n'], 16)
        self.palette = list(struct.unpack_from('>%dH' % n, blob, p['off'])) + [0] * (16 - n)

    def colour(self, index):
        """(r, g, b, a) of a palette entry as the renderer widens RGBA5551 (rdl_tmem.c c5)."""
        e = self.palette[index]
        c5 = lambda v: ((v & 31) << 3) | ((v & 31) >> 2)
        return (c5(e >> 11), c5(e >> 6), c5(e >> 1), 255 if e & 1 else 0)

    def key(self, values=None):
        """The renderer's texture key (rdl_tmem.c tex_decode) of these texel values (default: the whole record) drawn
        4-bit colour-indexed with the record's palette, clamped."""
        v = self.values if values is None else values
        head = struct.pack('>BBHHBBB', 2, 0, v.shape[1], v.shape[0], CLAMP, CLAMP, TLUT_RGBA16)
        tail = struct.pack('>H', 16) + struct.pack('>16H', *self.palette)
        return hashlib.sha256(KEY_MAGIC + head + v.astype(np.uint8).tobytes() + tail).hexdigest()[:16].upper()

    def rgba(self, values=None):
        v = self.values if values is None else values
        pal = np.array([self.colour(i) for i in range(16)], np.uint8)
        return pal[v]


def read_bytes(path):
    with open(path, 'rb') as f:
        return f.read()


def resource_path(number):
    for f in sorted(os.listdir(RES)):
        if f.startswith('%03d_' % number) and f.endswith('.bin'):
            return os.path.join(RES, f)
    raise FileNotFoundError('resource %d' % number)


def hud_records(resource=HUD_RESOURCE, cache={}):
    """{name: HudRecord} of a HUD resource (default: the race HUD's)."""
    if resource not in cache:
        import objs
        blob = read_bytes(resource_path(resource))
        headers, palettes = objs.textures(blob)
        cache[resource] = {h['name']: HudRecord(blob, h, palettes) for h in headers
                           if h['w'] and h['h'] and h['bits'] == 4}
    return cache[resource]


def colour_runs(record, row):
    """[(palette index, run length)] along one row of the record."""
    out = []
    for v in record.values[row]:
        if out and out[-1][0] == v:
            out[-1][1] += 1
        else:
            out.append([int(v), 1])
    return out


# ------------------------------------------------------------------ frames (SPEEDBG, ELAPSEBG and their small sizes)

# The Dreamcast frame's design (HUDCOM SPEEDBG / ELAPSEBG, drawn at 2x the N64), in N64 texels: a thin light rim, a
# darker line outside it along the top and the right, a dark band inside the rim, the black inside, and corners cut at
# 45 degrees. Measured from the disc art: rim 1 Dreamcast texel, the outer line 1, the band 3, the cut 5.5.
FRAME_RIM = 0.5
FRAME_OUTER_LINE = 0.5      # top and right only
FRAME_BAND = 1.5
FRAME_CUT = 2.75
FRAME_OUTER_SHADE = 65 / 139   # the outer line's brightness against the rim's (Dreamcast 65 against 139)


def frame(record):
    """A frame record (SPEEDBG, ELAPSEBG and their small sizes) redrawn in the Dreamcast frame's design (FRAME_*) over the
    N64 frame's extent (its texels that are not palette index 0), in the N64's colours: the rim the N64's light edge
    colour, the band its dark edge colour, the inside its inside colour, each as opaque as the N64's (the game sets the
    frame's translucency when it draws it); outside it see-through like the N64's index 0."""
    used = record.values != 0
    cols = np.nonzero(used.any(0))[0]
    rows = np.nonzero(used.any(1))[0]
    x0, x1, y0, y1 = cols[0], cols[-1] + 1, rows[0], rows[-1] + 1
    bands = colour_runs(record, (y0 + y1) // 2)
    if bands[0][0] == 0:
        bands = bands[1:]
    rim, band, inside = bands[0][0], bands[1][0], bands[2][0]
    s = SCALE
    img = blank(record.h * s, record.w * s)

    def octagon(left, top, right, bottom):
        """The frame's outline moved in by these amounts (N64 texels) from each side; the corner cuts move in along
        their diagonals by the mean of the two sides'."""
        X0, Y0, X1, Y1 = (x0 + left) * s, (y0 + top) * s, (x1 - right) * s, (y1 - bottom) * s

        def inside_fn(x, y):
            ok = (x >= X0) & (x <= X1) & (y >= Y0) & (y <= Y1)
            k = np.sqrt(2) * s
            ok &= (x - x0 * s) + (y - y0 * s) >= FRAME_CUT * s + (left + top) / 2 * k
            ok &= (x1 * s - x) + (y - y0 * s) >= FRAME_CUT * s + (right + top) / 2 * k
            ok &= (x - x0 * s) + (y1 * s - y) >= FRAME_CUT * s + (left + bottom) / 2 * k
            ok &= (x1 * s - x) + (y1 * s - y) >= FRAME_CUT * s + (right + bottom) / 2 * k
            return ok
        return inside_fn

    h, w = img.shape[:2]
    r, g, b, a = record.colour(rim)
    shade = tuple(c * FRAME_OUTER_SHADE for c in (r, g, b))
    layers = [
        (octagon(0, 0, 0, 0), shade, a),
        (octagon(0, FRAME_OUTER_LINE, FRAME_OUTER_LINE, 0), (r, g, b), a),
        (octagon(FRAME_RIM, FRAME_OUTER_LINE + FRAME_RIM, FRAME_OUTER_LINE + FRAME_RIM, FRAME_RIM), record.colour(band)[:3],
         record.colour(band)[3]),
        (octagon(FRAME_RIM + FRAME_BAND, FRAME_OUTER_LINE + FRAME_RIM + FRAME_BAND, FRAME_OUTER_LINE + FRAME_RIM + FRAME_BAND,
                 FRAME_RIM + FRAME_BAND), record.colour(inside)[:3], record.colour(inside)[3]),
    ]
    for shape, rgb, alpha in layers:
        paint(img, coverage(h, w, shape), rgb, alpha)
    return img


# ------------------------------------------------------------------ the odometer strip

ODOMETER_CELL = 8        # N64 rows per digit cell
ODOMETER_WINDOW = (16, 8)


def odometer(record):
    """(strip image, {key: window image}) of the ODOMETER record: two columns of 11 cells (the digits 0-9 and 0 again,
    the record stored upside down), the left column light digits on dark grey, the right dark on light grey.

    The cells' backgrounds are the N64's (each column's colour bands, flat). The numerals are drawn in a rounded sans
    (NUMERALS) in each cell's digit area (rows 1-6, the columns between its edge bands), in the colour of the column's
    brightest (left) or darkest (right) ink. The game loads 16x8 windows at every row offset; each window's key is the
    N64 texels there, its image the strip there."""
    s = SCALE
    h, w = record.h, record.w
    cells = h // ODOMETER_CELL
    img = blank(h * s, w * s)
    background = record.values[0]           # a border row: the column bands without ink
    for x in range(w):
        r, g, b, a = record.colour(background[x])
        img[:, x * s:(x + 1) * s] = (r, g, b, a / 255.0)
    half = w // 2
    for column in range(2):
        cx0 = column * half
        bands = record.values[0, cx0:cx0 + half]
        inner = [i for i in range(half) if bands[i] == bands[half // 2]]
        left, right = cx0 + inner[0], cx0 + inner[-1] + 1        # the digit area between the edge bands
        ink_values = record.values[:, cx0:cx0 + half][record.values[:, cx0:cx0 + half] != bands[half // 2]]
        lum = {v: sum(record.colour(v)[:3]) for v in set(int(i) for i in ink_values)}
        ink = max(lum, key=lum.get) if column == 0 else min(lum, key=lum.get)
        rgb = record.colour(ink)[:3]
        area_h = (ODOMETER_CELL - 2) * s
        num_w = area_h * NUMERAL_BOX[0] / NUMERAL_BOX[1]
        area = (left - 0.5) * s, (right + 0.5) * s
        for cell in range(cells):
            digit = cell % 10
            top = (cell * ODOMETER_CELL + 1) * s
            lft = (area[0] + area[1]) / 2 - num_w / 2
            shape = numeral_inside(digit, lft, top, area_h)
            y0, y1 = cell * ODOMETER_CELL * s, (cell + 1) * ODOMETER_CELL * s
            sub = img[y0:y1]
            cov = coverage(y1 - y0, w * s, lambda x, y: shape(x, y + y0))
            paint(sub, cov, rgb)
    strip = img[::-1].copy()        # drawn upright, stored as the record is: upside down
    windows = {}
    ww, wh = ODOMETER_WINDOW
    for y in range(h - wh + 1):
        key = record.key(record.values[y:y + wh, 0:ww])
        windows.setdefault(key, strip[y * s:(y + wh) * s, 0:ww * s])
    return strip, windows


# ------------------------------------------------------------------ MAPDOT, RADAR_LG, RADARBLIP

def mapdot(record):
    """The minimap's dots: the players' discs (an 8x8 cell each, the disc's colour, a black numeral 1-4) and the other
    cars' squares (flat, as on the N64), stored upside down like the N64's."""
    s = SCALE
    h, w = record.h, record.w
    img = blank(h * s, w * s)
    upright = record.values[::-1]
    for cell in range(w // h):
        v = upright[:, cell * h:(cell + 1) * h]
        x0 = cell * h * s
        counts = np.bincount(v.ravel(), minlength=16)
        counts[0] = 0
        if counts.sum() == 0:
            continue
        fill = int(np.argmax(counts))
        used = v != 0
        rows, cols = np.nonzero(used)
        r0, r1, c0, c1 = rows.min(), rows.max() + 1, cols.min(), cols.max() + 1
        cr, cg, cb, ca = record.colour(fill)
        if used[r0:r1, c0:c1].all():
            # a square: flat, exactly the N64's texels
            shape = polygon_inside([(x0 + c0 * s, r0 * s), (x0 + c1 * s, r0 * s), (x0 + c1 * s, r1 * s), (x0 + c0 * s, r1 * s)])
            paint(img, coverage(h * s, w * s, shape), (cr, cg, cb), ca)
            continue
        cx, cy, radius = x0 + (c0 + c1) / 2 * s, (r0 + r1) / 2 * s, (c1 - c0) / 2 * s
        paint(img, coverage(h * s, w * s, lambda x, y: np.hypot(x - cx, y - cy) <= radius), (cr, cg, cb), ca)
        ink = [i for i in range(1, 16) if counts[i] and i != fill and sum(record.colour(i)[:3]) < sum((cr, cg, cb))]
        numeral_rgb = record.colour(min(ink, key=lambda i: sum(record.colour(i)[:3])) if ink else 1)[:3]
        nh = radius * 1.45
        shape = numeral_inside(cell + 1, cx - nh * NUMERAL_BOX[0] / NUMERAL_BOX[1] / 2, cy - nh / 2, nh, stroke=3.2)
        paint(img, coverage(h * s, w * s, shape), numeral_rgb)
    return img[::-1].copy()


def radar(record):
    """A progress bar record (RADAR_LG; RADAR_MD for four players): a rounded box (the bands of the N64's middle row: its
    edge line, an inner line where it has one, the inside) and the chevron at its end (stored upside down: at the
    record's bottom), redrawn as lines of the N64's widths and colours. The corner radius is where the edge colour
    starts on the top row."""
    s = SCALE
    h, w = record.h, record.w
    v = record.values
    img = blank(h * s, w * s)
    mid = h // 2
    bands = colour_runs(record, mid)
    half = bands[:len(bands) // 2 + 1]                # from the left edge to the inside
    edge, inside = half[0][0], half[-1][0]
    lines = [b[0] for b in half[1:-1]]                # inner lines between the edge and the inside (one texel each)
    first_edge = next(x for x in range(w) if v[0, x] == edge)
    radius = max(first_edge, 1) * s

    def rounded(inset, r):
        X0, Y0, X1, Y1 = inset, inset, w * s - inset, h * s - inset

        def f(x, y):
            dx = np.maximum(np.maximum(X0 + r - x, x - (X1 - r)), 0)
            dy = np.maximum(np.maximum(Y0 + r - y, y - (Y1 - r)), 0)
            return (np.hypot(dx, dy) <= r) & (x >= X0) & (x <= X1) & (y >= Y0) & (y <= Y1)
        return f
    for depth, index in enumerate([edge] + lines + [inside]):
        r, g, b, a = record.colour(index)
        inset = depth * s
        paint(img, coverage(h * s, w * s, rounded(inset, max(radius - inset, 0.5 * s))), (r, g, b), a)
    # the chevron: the colours other than the inside's on the interior columns of the lower half; its brightest colour
    # is the line, its darkest (when another) the line's shadow. The flat top is the line's run on the chevron's first
    # full row, the arms end where the line reaches the box's sides.
    interior = v[mid:h - 2, 2:w - 2]
    chevron = sorted(set(int(i) for i in np.unique(interior)) - {inside, 0})
    if chevron:
        light = max(chevron, key=lambda i: sum(record.colour(i)[:3]))
        dark = min(chevron, key=lambda i: sum(record.colour(i)[:3]))
        rows = [y for y in range(mid, h - 2) if any(v[y, x] in chevron for x in range(2, w - 2))]
        top_row = next(y for y in rows if (v[y, 2:w - 2] == light).any())
        flat_cols = [x for x in range(2, w - 2) if v[top_row, x] == light]
        foot_row = max(y for y in rows if v[y, 1] in chevron or v[y, w - 2] in chevron or v[y, 2] == light)
        path = [(0.5 * s, (foot_row + 0.5) * s), ((flat_cols[0] + 0.5) * s, (top_row + 0.5) * s),
                ((flat_cols[-1] + 0.5) * s, (top_row + 0.5) * s), (w * s - 0.5 * s, (foot_row + 0.5) * s)]
        clip = rounded(0, radius)
        ys, xs = np.mgrid[0:h * s, 0:w * s] + 0.5
        strokes = ([(dark, 1.0 * s)] if dark != light else []) + [(light, 0.5 * s)]
        for colour_index, half_width in strokes:
            r, g, b, a = record.colour(colour_index)
            cov = stroke_coverage(h * s, w * s, list(zip(path[:-1], path[1:])), half_width)
            paint(img, cov * clip(xs, ys), (r, g, b), a)
    return img


def flat(record):
    """A record of flat colour cells (RADARBLIP): each texel a SCALE x SCALE block, exactly."""
    rgba = record.rgba().astype(np.float64)
    big = np.kron(rgba, np.ones((SCALE, SCALE, 1)))
    big[..., 3] /= 255.0
    return big


# ------------------------------------------------------------------ the minimap (game/hud/AnimateTrackMap.c)

ROUTE_FORWARD, ROUTE_BACKWARD = 158, 177   # route resources of tracks 1-6 (race_load.c: 0x9E + track, 0xB1 + track)
TRACKS = 6
ROAD_SECTION_OFFSET = 812
BRANCH_RECORD = 16


def c_div(a, b):
    """C integer division (truncation toward zero), as pp_div_s32."""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


def route_points(resource):
    """(map_net, points (n, 3) s16, eligible for the bounds) of a route resource (game/audio/road_data_load.c: the road
    section at ROAD_SECTION_OFFSET: u16 node count (map_net), ..., u8 branch count at +8, the branch records from +16
    {u8 type, ..., u16 num at +10}, then u16 point count and the points, three s16 each; the branches' runs follow the
    first map_net points). The bounds take the first map_net points and the runs of the branches of type 1
    (game/track/track_bounds_compute.c)."""
    b = read_bytes(resource_path(resource))
    o = ROAD_SECTION_OFFSET
    map_net = struct.unpack_from('>H', b, o)[0]
    count = b[o + 8]
    branches = [(b[o + 16 + BRANCH_RECORD * i], struct.unpack_from('>H', b, o + 16 + BRANCH_RECORD * i + 10)[0])
                for i in range(count)]
    at = o + 16 + BRANCH_RECORD * count
    n = struct.unpack_from('>H', b, at)[0]
    pts = np.array(struct.unpack_from('>%dh' % (3 * n), b, at + 2), np.int64).reshape(n, 3)
    eligible = np.zeros(n, bool)
    eligible[:map_net] = True
    first = map_net
    for kind, num in branches:
        if kind == 1:
            eligible[first:first + num] = True
        first += num
    return map_net, pts, eligible


def map_layout(pts, eligible, size):
    """(w, h, offx, offz, min x, min z, dx, dz): AnimateTrackMap's scaling of the bounds into the size x size texture."""
    e = pts[eligible]
    mn, mx = e.min(0), e.max(0)
    dx, dz = int(mx[0] - mn[0]), int(mx[2] - mn[2])
    t = size - 8
    if dz < dx:
        w, h = t, c_div(dz * t, dx)
    else:
        w, h = c_div(dx * t, dz), t
    return w, h, c_div(size - w - 8, 2) + 4, c_div(size - h - 8, 2) + 4, int(mn[0]), int(mn[2]), dx, dz


def map_values(map_net, pts, eligible, size, mirrored):
    """The texel values AnimateTrackMap writes: a 5x5 block per road point, index 14 inside, 13 on its rim unless 14."""
    w, h, offx, offz, minx, minz, dx, dz = map_layout(pts, eligible, size)
    v = np.zeros((size, size), np.uint8)
    for i in range(map_net):
        px = c_div((int(pts[i, 0]) - minx) * w, dx) + offx
        pz = c_div((int(pts[i, 2]) - minz) * h, dz) + offz
        for y in range(pz - 2, pz + 3):
            for x in range(px - 2, px + 3):
                if 0 <= x < size and 0 <= y < size:
                    col = size - x - 1 if not mirrored else x
                    row = size - y - 1
                    if x <= px - 2 or x >= px + 2 or y <= pz - 2 or y >= pz + 2:
                        if v[row, col] != 14:
                            v[row, col] = 13
                    else:
                        v[row, col] = 14
    return v


MAP_JOIN = 3.5   # N64 texels: road points further apart than this are not joined by the line (the route's own gaps)


def map_image(record, map_net, pts, eligible, mirrored):
    """The minimap at SCALE: the road as a line through the points where the game puts its 5x5 blocks (the light
    inside 3 texels wide, the dark rim around it 5 wide, round ends and joins), on the record's index-0 colour."""
    size = record.w
    s = SCALE
    w, h, offx, offz, minx, minz, dx, dz = map_layout(pts, eligible, size)
    centres = []
    for i in range(map_net):
        fx = (int(pts[i, 0]) - minx) * w / dx + offx
        fz = (int(pts[i, 2]) - minz) * h / dz + offz
        col = size - fx if not mirrored else fx
        row = size - fz
        centres.append((col * s, row * s))
    centres = np.array(centres)
    segs = []
    for i in range(len(centres)):
        j = (i + 1) % len(centres)
        if np.hypot(*(centres[j] - centres[i])) <= MAP_JOIN * s:
            segs.append((centres[i], centres[j]))
    img = blank(size * s, size * s)
    r0, g0, b0, a0 = record.colour(0)
    img[..., :3] = (r0, g0, b0)
    img[..., 3] = a0 / 255.0
    # every point is a segment's end, or a segment of its own (a point joined to nothing)
    pieces = segs + [(c, c) for c in centres]
    for index, half_width in ((13, 2.5 * s), (14, 1.5 * s)):
        cov = stroke_coverage(size * s, size * s, pieces, half_width)
        r, g, b, a = record.colour(index)
        paint(img, cov, (r, g, b), a)
    return img


def stroke_coverage(height, width, pieces, half_width, tile=32):
    """Coverage of the union of round-capped strokes (segments (a, b), half_width wide each side), tile by tile with
    only the segments that reach each tile."""
    out = np.zeros((height, width))
    a = np.array([p[0] for p in pieces])
    b = np.array([p[1] for p in pieces])
    lo, hi = np.minimum(a, b) - half_width, np.maximum(a, b) + half_width
    for ty in range(0, height, tile):
        for tx in range(0, width, tile):
            h, w = min(tile, height - ty), min(tile, width - tx)
            near = (hi[:, 0] >= tx) & (lo[:, 0] <= tx + w) & (hi[:, 1] >= ty) & (lo[:, 1] <= ty + h)
            if not near.any():
                continue
            local = [(pa, pb) for pa, pb, n in zip(a, b, near) if n]

            def inside(x, y):
                d = np.full(np.broadcast(x, y).shape, np.inf)
                for pa, pb in local:
                    d = np.minimum(d, segment_distance(x + tx, y + ty, pa, pb))
                return d <= half_width
            out[ty:ty + h, tx:tx + w] = coverage(h, w, inside)
    return out


def minimaps(record):
    """{key: (image, label, n64 rgba)} for a map texture (MAP_LG: one to three players; MAP_MD: four, the blit renamed
    to it) on every track (1-6), forward and backward routes, mirrored or not."""
    out = {}
    for track in range(1, TRACKS + 1):
        for direction, base in (('forward', ROUTE_FORWARD), ('backward', ROUTE_BACKWARD)):
            map_net, pts, eligible = route_points(base + track - 1)
            for mirrored in (False, True):
                values = map_values(map_net, pts, eligible, record.w, mirrored)
                key = record.key(values)
                if key not in out:
                    label = '%s track %d %s%s' % (record.name, track, direction, ' mirrored' if mirrored else '')
                    out[key] = (map_image(record, map_net, pts, eligible, mirrored), label, record.rgba(values))
    return out


# ------------------------------------------------------------------ digit pages (7-segment)

# (Dreamcast font, N64 font resource, N64 metrics resource): the Dreamcast fonts are the N64 ones at 2x (QUIVER24/32/40)
DIGIT_FONTS = [
    ('DIGITMD', '024_font_quiver12', '040_fontmetrics_quiver12'),
    ('DIGITLG', '023_font_quiver16', '039_fontmetrics_quiver16'),
    ('DIGITXL', '026_font_quiver20', '042_fontmetrics_quiver20'),
]
SEGMENTS = 'abcdefg'      # top, upper right, lower right, bottom, lower left, upper left, middle
GAP = 0.22                # the gap between segments, in segment thicknesses (the Dreamcast's: about 1 texel at 40 point)
CORNER = 0.9              # the cut of an outer corner where two segments meet, in segment thicknesses
LIT = 0.5                 # Dreamcast coverage at a segment's middle that counts as lit


class SegmentDesign:
    """A 7-segment design in the proportions of a Dreamcast digit font: the '8' glyph's ink width W and height H, the
    vertical segments' thickness t, the top, middle and bottom segments' th, tm, tb (all in Dreamcast texels), and which
    segments each glyph lights.

    Segments are trapezoids with 45-degree ends (the outer edge long, the inner edge short), as on the disc: where two meet
    at an outer corner the corner is cut (CORNER) and a GAP runs along their joint; a segment with no neighbour at a
    corner runs into it. The middle segment is pointed at both ends and reaches the outer edges."""

    def __init__(self, W, H, t, th, tm, tb, lit):
        self.W, self.H, self.t, self.th, self.tm, self.tb, self.lit = W, H, t, th, tm, tb, lit

    @classmethod
    def measure(cls, alpha, glyphs):
        """From the Dreamcast font's '8' (proportions) and digits (lit segments)."""
        import fonts
        def ink(code):
            _, x0, y0, x1, y1 = glyphs[code]
            g = alpha[y0:y1 + 1, x0:x1 + 1]
            cols, rows = fonts.ink_extent(g, 0), fonts.ink_extent(g, 1)
            return g[rows[0]:rows[1], cols[0]:cols[1]]
        eight = ink(ord('8'))
        H, W = eight.shape
        upper = eight[int(H * 0.18):int(H * 0.36), :W // 2]
        t = float(upper.sum(1).mean())
        mid = eight[:, int(W * 0.35):int(W * 0.65)].mean(1)
        th = float(mid[:H // 4].sum())
        tm = float(mid[H // 4:3 * H // 4].sum())
        tb = float(mid[3 * H // 4:].sum())
        lit = {}
        for d in '0123456789':
            g = ink(ord(d))
            if d == '1':
                lit[d] = 'bc'
                continue
            gh, gw = g.shape
            probe = {'a': (W / 2, th / 2), 'b': (W - t / 2, H * 0.27), 'c': (W - t / 2, H * 0.73), 'd': (W / 2, H - tb / 2),
                     'e': (t / 2, H * 0.73), 'f': (t / 2, H * 0.27), 'g': (W / 2, H / 2)}
            on = ''
            for seg, (x, y) in probe.items():
                gx, gy = int(x * gw / W), int(y * gh / H)
                if g[min(gy, gh - 1), min(gx, gw - 1)] >= LIT:
                    on += seg
            lit[d] = ''.join(sorted(on))
        return cls(W, H, t, th, tm, tb, lit)

    def inside(self, segments, left, top, k):
        """inside(x, y) of the lit segments, the digit's box at (left, top), k output texels per Dreamcast texel."""
        W, H, t, th, tm, tb = self.W, self.H, self.t, self.th, self.tm, self.tb
        m = H / 2
        gap = GAP * t / 2 * np.sqrt(2)        # half the gap, along x + y
        cut = CORNER * t
        on = set(segments)

        def inside(x, y):
            u, v = (x - left) / k, (y - top) / k
            ok = np.zeros(np.broadcast(u, v).shape, bool)
            ur = W - u                    # distance from the right edge
            vb = H - v                    # from the bottom
            if 'a' in on:
                s = (v >= 0) & (v <= th)
                s &= (u - v >= gap) if 'f' in on else (u >= 0)
                s &= (ur - v >= gap) if 'b' in on else (ur >= 0)
                ok |= s
            if 'd' in on:
                s = (vb >= 0) & (vb <= tb)
                s &= (u - vb >= gap) if 'e' in on else (u >= 0)
                s &= (ur - vb >= gap) if 'c' in on else (ur >= 0)
                ok |= s
            if 'g' in on:
                s = (np.abs(v - m) <= tm / 2) & (u - np.abs(v - m) >= gap) & (ur - np.abs(v - m) >= gap)
                ok |= s
            # the verticals: (segment, distance from its outer edge, the segment across the middle from it)
            for seg, dist, other in (('f', u, 'e'), ('b', ur, 'c'), ('e', u, 'f'), ('c', ur, 'b')):
                if seg not in on:
                    continue
                s = (dist >= 0) & (dist <= t)
                meets_middle = 'g' in on or other in on
                if seg in 'fb':
                    s &= (v - dist >= gap) if 'a' in on else (v >= 0)
                    s &= (m - v - dist >= gap) if meets_middle else (v <= m)
                else:
                    s &= (vb - dist >= gap) if 'd' in on else (vb >= 0)
                    s &= (v - m - dist >= gap) if meets_middle else (v >= m)
                ok |= s
            # outer corners where two segments meet are cut
            for a_seg, b_seg, cu, cv in (('a', 'f', u, v), ('a', 'b', ur, v), ('d', 'e', u, vb), ('d', 'c', ur, vb)):
                if a_seg in on and b_seg in on:
                    ok &= ~((cu + cv < cut) & (cu < t) & (cv < max(th, tb)))
            return ok
        return inside


def dot_rects(alpha, glyphs, code, frame_top):
    """The ink rectangles of a Dreamcast glyph made of solid blocks ('.' ':'), as (x0, y0, x1, y1) in Dreamcast texels
    relative to the glyph's ink left and the font's digit top (frame_top: the '8' ink top in its box)."""
    import fonts
    _, x0, y0, x1, y1 = glyphs[code]
    g = alpha[y0:y1 + 1, x0:x1 + 1]
    cols = fonts.ink_extent(g, 0)
    rows_on = (g >= fonts.INK).any(1)
    rects = []
    y = 0
    while y < len(rows_on):
        if rows_on[y]:
            start = y
            while y < len(rows_on) and rows_on[y]:
                y += 1
            band = g[start:y]
            # fractional edges from the coverage: the rows' mean coverage at the band's ends
            top = start + 1 - band[0].max()
            bottom = y - 1 + band[-1].max()
            rects.append((0.0, top - frame_top, float(g[start:y].max(0).sum()), bottom - frame_top))
        y += 1
    return rects


def digit_pages(dc_files, review=None):
    """{key: (rgba image, notes)} of the three digit pages."""
    import fonts
    out = {}
    for dc_stem, font_res, metrics_res in DIGIT_FONTS:
        dc = dc_files.font(dc_stem)
        if dc is None:
            print('[hud] %s: not on the disc(s), %s stays the N64\'s' % (dc_stem, font_res), flush=True)
            continue
        alpha, dc_glyphs = dc
        design = SegmentDesign.measure(alpha, dc_glyphs)
        pages = fonts.n64_pages(font_res)
        n64_glyphs = fonts.glyph_records(read_bytes(os.path.join(fonts.RES, metrics_res + '.bin')))
        page_alpha = [p.alpha for p in pages]
        s = SCALE
        # the digits' height: the N64 '8' ink height, at SCALE; the width: the Dreamcast '8' aspect, made smaller as a
        # whole where some digit box is too narrow for it (between its gutters)
        b8 = n64_glyphs[ord('8')]
        cols8, rows8 = fonts.ink_box(page_alpha[b8[0]], b8)
        n64_top, n64_bottom = (b8[2] + rows8[0]) * s, (b8[2] + rows8[1]) * s
        k = (n64_bottom - n64_top) / design.H
        for d in '023456789':
            code = ord(d)
            _, x0, y0, x1, y1 = n64_glyphs[code]
            gl, gr, _, _ = fonts.gutters(n64_glyphs, code)
            k = min(k, ((x1 - x0 + 1) * s - gl - gr) / design.W)
        # one height for all, centred on the N64 digits' ink
        digit_h = design.H * k
        top_in_box = (n64_top + n64_bottom) / 2 - digit_h / 2 - b8[2] * s
        _, ex0, ey0, ex1, ey1 = dc_glyphs[ord('8')]
        frame_top_dc = fonts.ink_extent(alpha[ey0:ey1 + 1, ex0:ex1 + 1], 1)[0]
        covs = [np.zeros((p.height * s, p.width * s)) for p in pages]
        notes = {'scale': SCALE, 'dc_digit': [round(design.W, 2), round(design.H, 2)],
                 'segment_thickness': [round(design.t, 2), round(design.th, 2), round(design.tm, 2), round(design.tb, 2)],
                 'texels_per_dc_texel': round(k, 3), 'lit': design.lit, 'drawn': [], 'n64': []}
        for code, (b, x0, y0, x1, y1) in sorted(n64_glyphs.items()):
            if b >= len(pages):
                continue
            ch = chr(code)
            bw, bh = (x1 - x0 + 1) * s, (y1 - y0 + 1) * s
            gl, gr, gt, gb = fonts.gutters(n64_glyphs, code)
            n64_box = page_alpha[b][y0:y1 + 1, x0:x1 + 1]
            n64_ink = fonts.ink_box(page_alpha[b], (b, x0, y0, x1, y1))
            top = top_in_box      # the same place in every glyph box: the font's boxes share their baseline
            shape = None
            if ch.isdigit():
                width = design.W * k
                if ch == '1':
                    right = min(bw - gr, (n64_ink[0][1] if n64_ink else bw / s) * s)
                    left = right - width
                else:
                    left = min(max((bw - width) / 2, gl), bw - gr - width)
                shape = design.inside(design.lit[ch], left, top, k)
            elif ch == '-':
                width = design.W * k
                left = min(max((bw - width) / 2, gl), bw - gr - width)
                shape = design.inside('g', left, top, k)
            elif ch in '.:' and n64_ink:
                rects = dot_rects(alpha, dc_glyphs, code, frame_top_dc)
                rw = max(r[2] for r in rects) * k
                cx = (n64_ink[0][0] + n64_ink[0][1]) / 2 * s
                left = min(max(cx - rw / 2, gl), bw - gr - rw)
                shape = union(*[polygon_inside([(left, top + r[1] * k), (left + rw, top + r[1] * k),
                                                (left + rw, top + r[3] * k), (left, top + r[3] * k)]) for r in rects])
            elif ch == 'X' and n64_ink:
                # a solid block (the game's cursor / blank): the N64's ink box, exactly
                (c0, c1), (r0, r1) = n64_ink
                shape = polygon_inside([(c0 * s, r0 * s), (c1 * s, r0 * s), (c1 * s, r1 * s), (c0 * s, r1 * s)])
            elif ch == '/' and n64_ink:
                shape = slash_inside(alpha, dc_glyphs, code, frame_top_dc, k, top, bw, gl, gr)
            if shape is None:
                covs[b][y0 * s:(y1 + 1) * s, x0 * s:(x1 + 1) * s] = np.kron(n64_box, np.ones((s, s)))
                notes['n64'].append(ch)
                continue
            cov = coverage(bh, bw, shape)
            # nothing in the gutters
            if gl:
                cov[:, :gl] = 0
            if gr:
                cov[:, bw - gr:] = 0
            if gt:
                cov[:gt] = 0
            if gb:
                cov[bh - gb:] = 0
            covs[b][y0 * s:(y1 + 1) * s, x0 * s:(x1 + 1) * s] = cov
            notes['drawn'].append(ch)
        for page, cov in zip(pages, covs):
            out[page.key] = (page_rgba_scaled(page, cov), '%s <- %s' % (font_res, dc_stem))
        notes['keys'] = [p.key for p in pages]
        print('[hud] %s <- %s 7-segment: %s drawn, %s kept, %.3f texels per Dreamcast texel, keys %s' % (
            font_res, dc_stem, ''.join(notes['drawn']), ''.join(notes['n64']) or 'none', k, ' '.join(notes['keys'])),
            flush=True)
        if review:
            review_page(os.path.join(review, 'hud_%s.png' % dc_stem), pages, covs)
        out[('notes', font_res)] = notes
    return out


def slash_inside(alpha, glyphs, code, frame_top, k, top, bw, gl, gr):
    """The Dreamcast '/': two parallelograms (its lower and upper halves) with a gap between, measured from the glyph:
    its ink box, the slant from the bottom-left to the top-right, and its horizontal thickness."""
    import fonts
    _, x0, y0, x1, y1 = glyphs[code]
    g = alpha[y0:y1 + 1, x0:x1 + 1]
    cols, rows = fonts.ink_extent(g, 0), fonts.ink_extent(g, 1)
    ink = g[rows[0]:rows[1], cols[0]:cols[1]]
    H, W = ink.shape
    thick = float(np.median(ink.sum(1)[ink.sum(1) > 1]))
    width = W * k
    left = min(max((bw - width) / 2, gl), bw - gr - width)
    t0 = top + (rows[0] - frame_top) * k
    tt = thick * k
    slope = (W - thick) / H         # x moves this far left per row down
    hgap = GAP * thick * k
    mid = t0 + H * k / 2

    def piece(ya, yb):
        xa = left + (W - thick) * k - (ya - t0) * slope
        xb = left + (W - thick) * k - (yb - t0) * slope
        return polygon_inside([(xa, ya), (xa + tt, ya), (xb + tt, yb), (xb, yb)])
    return union(piece(t0, mid - hgap), piece(mid + hgap, t0 + H * k))


def page_rgba_scaled(page, cov):
    import fonts
    return fonts.page_rgba(page, np.clip(cov, 0, 1))


def review_page(path, pages, covs):
    """N64 page (nearest, SCALE x) above its replacement, light on dark."""
    tiles = []
    for p, c in zip(pages, covs):
        a = np.kron(p.alpha, np.ones((SCALE, SCALE)))
        tiles.append(np.concatenate([a, np.full((8, a.shape[1]), 0.3), c], 0))
    width = max(t.shape[1] for t in tiles)
    sheet = np.concatenate([np.pad(t, ((0, 16), (0, width - t.shape[1]))) for t in tiles], 0)
    img = (24 + sheet[..., None] * np.array([231, 229, 221])).clip(0, 255).astype(np.uint8)
    Image.fromarray(img, 'RGB').save(path)


def review_pair(path, n64_rgba, new_rgba):
    """The N64 texture (nearest) beside its replacement, over a checkerboard."""
    s = new_rgba.shape[0] // n64_rgba.shape[0]
    a = np.kron(n64_rgba, np.ones((s, s, 1), np.uint8))
    both = [a, new_rgba]
    h = max(x.shape[0] for x in both)
    w = sum(x.shape[1] for x in both) + 16
    ys, xs = np.mgrid[0:h, 0:w]
    sheet = np.where(((ys // 16 + xs // 16) % 2)[..., None] == 0, 70, 100).astype(np.float64).repeat(3, -1)
    x = 0
    for im in both:
        al = im[..., 3:4] / 255.0
        sheet[:im.shape[0], x:x + im.shape[1]] = im[..., :3] * al + sheet[:im.shape[0], x:x + im.shape[1]] * (1 - al)
        x += im.shape[1] + 16
    Image.fromarray(sheet.astype(np.uint8), 'RGB').save(path)


# ------------------------------------------------------------------ main

def build(out_dir, dc=None, review=None):
    """Write every HUD replacement into out_dir/textures; returns the report."""
    tex_dir = os.path.join(out_dir, 'textures')
    os.makedirs(tex_dir, exist_ok=True)
    if review:
        os.makedirs(review, exist_ok=True)
    recs = hud_records()
    report = {}

    def save(key, rgba, label):
        Image.fromarray(rgba, 'RGBA').save(os.path.join(tex_dir, key + '.png'))
        report[key] = label

    for name in ('SPEEDBG', 'SPEEDBG2', 'ELAPSEBG', 'ELAPSEBG2'):
        r = recs[name]
        img = to_rgba8(frame(r))
        save(r.key(), img, name)
        if review:
            review_pair(os.path.join(review, 'hud_%s.png' % name), r.rgba(), img)
    r = recs['MAPDOT']
    img = to_rgba8(mapdot(r))
    save(r.key(), img, 'MAPDOT')
    if review:
        review_pair(os.path.join(review, 'hud_MAPDOT.png'), r.rgba(), img)
    for r in (recs['RADAR_LG'], hud_records(HUD_MD_RESOURCE)['RADAR_MD']):
        img = to_rgba8(radar(r))
        save(r.key(), img, r.name)
        if review:
            review_pair(os.path.join(review, 'hud_%s.png' % r.name), r.rgba(), img)
    r = recs['RADARBLIP']
    save(r.key(), to_rgba8(flat(r)), 'RADARBLIP')
    r = recs['ODOMETER']
    strip, windows = odometer(r)
    for y, (key, img) in enumerate(sorted(windows.items())):
        save(key, to_rgba8(img), 'ODOMETER window')
    if review:
        review_pair(os.path.join(review, 'hud_ODOMETER.png'), r.rgba(), to_rgba8(strip))
    print('[hud] ODOMETER: %d roll windows' % len(windows), flush=True)
    maps = {}
    for r in (recs['MAP_LG'], hud_records(HUD_MD_RESOURCE)['MAP_MD']):
        maps.update(minimaps(r))
    for key, (img, label, n64) in sorted(maps.items()):
        rgba = to_rgba8(img)
        save(key, rgba, label)
        if review and 'track 3 forward' in label and 'mirrored' not in label:
            review_pair(os.path.join(review, 'hud_%s.png' % label.replace(' ', '_')), n64, rgba)
    print('[hud] minimap: %d keys (MAP_LG and MAP_MD; tracks 1-%d, forward/backward, mirrored or not)' % (len(maps), TRACKS),
          flush=True)
    if dc:
        import fonts
        pages = digit_pages(fonts.DreamcastFontFiles(dc), review)
        for key, val in pages.items():
            if isinstance(key, tuple):
                report['digits ' + key[1]] = val
            else:
                save(key, val[0], val[1])
    with open(os.path.join(out_dir, 'hud.json'), 'w') as f:
        json.dump(report, f, indent=1, sort_keys=True)
    return report


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', required=True, help='the pack folder (writes textures/<KEY>.png and hud.json)')
    ap.add_argument('--dc', help='Dreamcast GD-ROM folder or a folder of them (the digit pages\' proportions)')
    ap.add_argument('--review', help='folder for review sheets (N64 beside its replacement)')
    args = ap.parse_args()
    build(args.out, args.dc, args.review)


if __name__ == '__main__':
    main()
