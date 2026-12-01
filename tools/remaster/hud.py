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
    2x): each glyph the Dreamcast outline of the same glyph, traced from the disc's texels (trace; needs --dc), scaled
    by one factor per font so the digits keep the Dreamcast proportions and every segment end its Dreamcast shape. The
    game draws each speedometer digit over a dim '8' at the same position, so every digit and '-' is lit segments of one
    frame, placed so that it lands on the '8''s wherever the game puts the two glyphs (draw_offset); a digit wider than
    its N64 box overhangs it, never drawn narrower (digit_pages).
  - ODOMETER (resource 64, 16x88, two columns of rolling digit cells): the game draws 16x8 windows of it at every row
    offset as the digits roll, each window its own key; the strip is redrawn whole and every window cut from it (odometer).
  - SPEEDBG, SPEEDBG2, ELAPSEBG, ELAPSEBG2 (the frames), RADAR_LG and RADAR_MD (the progress bars, one to three and four
    players): geometry measured from their texels (box): straight edges, the corner staircase a 45-degree chamfer, each
    band as wide as the N64's on every side, the bars' chevron a line; the magenta key fringe at the bars' corners left
    out. RADARBLIP (the bars' markers, flat colour cells) is its texels enlarged exactly.
  - MAPDOT (the minimap's player dots): round discs centred in their cells, a numeral centred in each (mapdot).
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


# ------------------------------------------------------------------ texel designs (frames, progress bars, markers)

def key_fringe(rgb):
    """A colour that is the magenta transparency key mixed into an edge (red and blue high, green low): the N64 art was
    reduced from key-coloured masters, and its progress bars' corner texels came out opaque magenta (RADAR_LG palette
    entry 5, 181,66,181) where the Dreamcast art has see-through texels (its key, 255,0,255, alpha 0)."""
    r, g, b = (int(c) for c in rgb[:3])
    return r >= 150 and b >= 150 and g <= 0.55 * min(r, b)


def texels(record):
    """A record of flat colour cells (RADARBLIP): every texel a SCALE x SCALE block of its own colour and alpha, exactly
    (axis-aligned rectangles: nothing to smooth)."""
    rgba = record.rgba().astype(np.float64)
    big = np.kron(rgba, np.ones((SCALE, SCALE, 1)))
    big[..., 3] /= 255.0
    return big


def box(record):
    """A frame or progress bar record (SPEEDBG/2, ELAPSEBG/2, RADAR_LG/MD) as geometry measured from its texels: the box's
    extent (texels neither see-through nor key fringe), its corners cut at 45 degrees as far as the top row's run before
    the edge colour (the N64's three-texel staircase becomes a straight chamfer), and its bands (the middle row's runs
    from the left: the light rim, a dark line where there is one, the inside), each band as wide as on the N64 and the
    same on all four sides and along the chamfers. A progress bar's chevron is redrawn as its line (chevron)."""
    v = record.values
    see = np.array([[record.colour(int(i))[3] == 0 or key_fringe(record.colour(int(i))) for i in row] for row in v])
    used = ~see
    cols, rows = np.nonzero(used.any(0))[0], np.nonzero(used.any(1))[0]
    x0, x1, y0, y1 = cols[0], cols[-1] + 1, rows[0], rows[-1] + 1
    mid = (y0 + y1) // 2
    runs = []
    for x in range(x0, x1):
        i = int(v[mid, x])
        if runs and runs[-1][0] == i:
            runs[-1][1] += 1
        else:
            runs.append([i, 1])
    inside = max(runs, key=lambda r: r[1])[0]
    bands = []
    for i, width in runs:
        if i == inside:
            break
        bands.append((i, width))
    edge = bands[0][0] if bands else inside
    cut = next(x for x in range(x0, x1) if v[y0, x] == edge) - x0
    s = SCALE
    img = blank(record.h * s, record.w * s)
    h, w = img.shape[:2]

    def octagon(d):
        X0, Y0, X1, Y1 = (x0 + d) * s, (y0 + d) * s, (x1 - d) * s, (y1 - d) * s
        c = (cut + d * np.sqrt(2)) * s

        def inside_fn(x, y):
            ok = (x >= X0) & (x <= X1) & (y >= Y0) & (y <= Y1)
            ok &= (x - x0 * s) + (y - y0 * s) >= c
            ok &= (x1 * s - x) + (y - y0 * s) >= c
            ok &= (x - x0 * s) + (y1 * s - y) >= c
            ok &= (x1 * s - x) + (y1 * s - y) >= c
            return ok
        return inside_fn

    depth = 0
    for index, width in bands + [(inside, None)]:
        r, g, b, a = record.colour(index)
        paint(img, coverage(h, w, octagon(depth)), (r, g, b), a)
        if width is not None:
            depth += width
    chevron(record, img, inside, octagon(0), x0, x1, y0, y1, depth)
    return img


def chevron(record, img, inside, clip, x0, x1, y0, y1, depth):
    """A progress bar's chevron (stored at the record's bottom: the colours other than the inside's on the lower half's
    interior columns), redrawn as its line: a flat top (the brightest colour's run on its first row) and two arms down to
    the box's sides, the brightest colour one texel wide over the darkest (its shadow) two texels wide; clipped to the box."""
    v = record.values
    s = SCALE
    h, w = img.shape[:2]
    mid = (y0 + y1) // 2
    # inside the bands only, clear of their chamfers (a frame's band colour there is no chevron)
    m = depth + 1
    interior = v[mid:y1 - m - 1, x0 + m + 2:x1 - m - 2]
    colours = sorted(set(int(i) for i in np.unique(interior)) - {inside, 0})
    colours = [c for c in colours if not key_fringe(record.colour(c))]
    if not colours:
        return
    light = max(colours, key=lambda i: sum(record.colour(i)[:3]))
    dark = min(colours, key=lambda i: sum(record.colour(i)[:3]))
    rows = [y for y in range(mid, y1 - 2) if (v[y, x0 + 2:x1 - 2] == light).any()]
    if not rows:
        return
    top_row = rows[0]
    flat = [x for x in range(x0 + 2, x1 - 2) if v[top_row, x] == light]
    foot_row = max(y for y in range(mid, y1 - 1) if v[y, x0 + 1] == light or v[y, x0 + 2] == light or v[y, x0] == light)
    path = [(x0 * s + 0.5 * s, (foot_row + 0.5) * s), ((flat[0] + 0.5) * s, (top_row + 0.5) * s),
            ((flat[-1] + 0.5) * s, (top_row + 0.5) * s), (x1 * s - 0.5 * s, (foot_row + 0.5) * s)]
    ys, xs = np.mgrid[0:h, 0:w] + 0.5
    inner = clip(xs, ys)
    pieces = list(zip(path[:-1], path[1:]))
    for colour_index, half_width in ([(dark, 1.0 * s)] if dark != light else []) + [(light, 0.5 * s)]:
        r, g, b, a = record.colour(colour_index)
        paint(img, stroke_coverage(h, w, pieces, half_width) * inner, (r, g, b), a)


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


# ------------------------------------------------------------------ digit pages (traced from the Dreamcast glyphs)

# (Dreamcast font, N64 font resource, N64 metrics resource): the Dreamcast fonts are the N64 ones at 2x (QUIVER24/32/40)
DIGIT_FONTS = [
    ('DIGITMD', '024_font_quiver12', '040_fontmetrics_quiver12'),
    ('DIGITLG', '023_font_quiver16', '039_fontmetrics_quiver16'),
    ('DIGITXL', '026_font_quiver20', '042_fontmetrics_quiver20'),
]
HEADER_FIXED_WIDTH = 6  # font metrics header bytes (native/loaders/nl_gen.h NlFontHdr): the monospace advance
HEADER_MONOSPACE = 9
TRACE_UP = 16          # the Dreamcast glyph's coverage is followed at 1/16 texel
TRACE_LEVEL = 0.5      # the outline: where the (bilinear) coverage crosses one half
MIN_EDGE = 0.8         # Dreamcast texels: the shortest edge a traced outline keeps (square_up)
TRACE_TOLERANCE = 0.3  # Dreamcast texels an outline's straight runs may stray from the texels' edge positions


def draw_offset(header, box_width):
    """N64 texels from the game's draw position to the left of a glyph box box_width texels wide: a monospace font
    centres each box in its fixed advance, (fixed_width - box_width) / 2 rounded down (game/frontend/text_glyphs_emit.c);
    a proportional one starts every box at the draw position."""
    if header[HEADER_MONOSPACE]:
        return (header[HEADER_FIXED_WIDTH] - box_width) // 2
    return 0


def trace(glyph):
    """The outline of a Dreamcast glyph as polygons, in its box's texel coordinates: the glyph's coverage read
    bilinearly at 1/TRACE_UP texel, cut where it crosses TRACE_LEVEL, each outline reduced to its corners (straight runs
    within TRACE_TOLERANCE), then every edge set to the nearest of 0, 45, 90 and 135 degrees through its own middle and
    the corners put back where those lines meet (the Dreamcast glyphs are drawn with those directions only)."""
    import cv2
    g = np.pad(np.asarray(glyph, np.float32), 1)
    big = cv2.resize(g, None, fx=TRACE_UP, fy=TRACE_UP, interpolation=cv2.INTER_LINEAR)
    mask = (big >= TRACE_LEVEL).astype(np.uint8)
    contours, _ = cv2.findContours(mask, cv2.RETR_CCOMP, cv2.CHAIN_APPROX_NONE)
    polys = []
    for c in contours:
        p = cv2.approxPolyDP(c, TRACE_TOLERANCE * TRACE_UP, True)[:, 0, :].astype(np.float64)
        p = (p + 0.5) / TRACE_UP - 1
        p = square_up(p)
        if len(p) >= 3:
            polys.append(p)
    return polys


def square_up(p):
    """A polygon whose edges run at 0, 45, 90 or 135 degrees: each edge's direction snapped, the edge kept through its
    middle, runs of one direction merged, and each corner where two neighbouring edge lines cross."""
    n = len(p)
    lines = []
    for i in range(n):
        a, b = p[i], p[(i + 1) % n]
        d = b - a
        if np.hypot(*d) < 1e-6:
            continue
        ang = np.round(np.degrees(np.arctan2(d[1], d[0])) / 45) * 45
        direction = np.array([np.cos(np.radians(ang)), np.sin(np.radians(ang))])
        mid = (a + b) / 2
        length = np.hypot(*d)
        if lines and np.allclose(lines[-1][1], direction):
            # same direction as the last edge: one line through the length-weighted middle
            pm, pd, pl = lines[-1]
            lines[-1] = ((pm * pl + mid * length) / (pl + length), pd, pl + length)
        else:
            lines.append((mid, direction, length))
    if len(lines) > 1 and np.allclose(lines[0][1], lines[-1][1]):
        pm, pd, pl = lines.pop()
        m0, d0, l0 = lines[0]
        lines[0] = ((m0 * l0 + pm * pl) / (l0 + pl), d0, l0 + pl)
    # edges shorter than MIN_EDGE are the coverage's wobble near a narrow gap, not the design: dropped (their neighbours
    # meet), and neighbours left running the same way merged
    while len(lines) > 3:
        shortest = min(range(len(lines)), key=lambda i: lines[i][2])
        if lines[shortest][2] >= MIN_EDGE:
            break
        lines.pop(shortest)
        i = shortest % len(lines)
        if np.allclose(lines[i - 1][1], lines[i][1]):
            (m1, d1, l1), (m2, _, l2) = lines[i - 1], lines[i]
            lines[i - 1] = ((m1 * l1 + m2 * l2) / (l1 + l2), d1, l1 + l2)
            lines.pop(i)
    corners = []
    for i in range(len(lines)):
        (m1, d1, _), (m2, d2, _) = lines[i - 1], lines[i]
        cross = d1[0] * d2[1] - d1[1] * d2[0]
        if abs(cross) < 1e-9:
            continue
        t = ((m2[0] - m1[0]) * d2[1] - (m2[1] - m1[1]) * d2[0]) / cross
        corners.append(m1 + t * d1)
    return np.array(corners)


def fill_polygons(height, width, polys):
    """Coverage of polygons (output texel coordinates; outlines with holes fill even-odd), SUPERSAMPLE x SUPERSAMPLE
    samples per texel."""
    import cv2
    ss, shift = SUPERSAMPLE, 4
    canvas = np.zeros((height * ss, width * ss), np.uint8)
    pts = [np.round(p * ss * (1 << shift)).astype(np.int32) for p in polys if len(p) >= 3]
    if pts:
        cv2.fillPoly(canvas, pts, 1, lineType=cv2.LINE_8, shift=shift)
    return canvas.reshape(height, ss, width, ss).mean((1, 3))


SEGMENTS = 'abcdefg'      # top, upper right, lower right, bottom, lower left, upper left, middle
GAP = 0.22                # the gap between two segment ends, in segment thicknesses (the Dreamcast's: about 1 texel at 40 point)
LIT = 0.5                 # Dreamcast coverage at a segment's middle that counts as lit


class SegmentDesign:
    """A 7-segment design in the proportions of a Dreamcast digit font: the '8' glyph's ink width W and height H, the
    vertical segments' thickness t, the top, middle and bottom segments' th, tm, tb (Dreamcast texels), and each digit's
    lit segments (read from the Dreamcast digit).

    Every segment is the same shape: a bar on its centre line, both ends pointed at 45 degrees, a GAP between the points of
    two segments that meet. The centre lines are the outer bars' middles (t/2 from the sides, th/2 and tb/2 from the top and
    bottom) and the middle row."""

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
        t = float(eight[int(H * 0.18):int(H * 0.36), :W // 2].sum(1).mean())
        mid = eight[:, int(W * 0.35):int(W * 0.65)].mean(1)
        th, tm, tb = float(mid[:H // 4].sum()), float(mid[H // 4:3 * H // 4].sum()), float(mid[3 * H // 4:].sum())
        lit = {}
        for d in '0123456789':
            if d == '1':
                lit[d] = 'bc'
                continue
            g = ink(ord(d))
            gh, gw = g.shape
            probe = {'a': (W / 2, th / 2), 'b': (W - t / 2, H * 0.27), 'c': (W - t / 2, H * 0.73), 'd': (W / 2, H - tb / 2),
                     'e': (t / 2, H * 0.73), 'f': (t / 2, H * 0.27), 'g': (W / 2, H / 2)}
            lit[d] = ''.join(sorted(seg for seg, (x, y) in probe.items()
                                    if g[min(int(y * gh / H), gh - 1), min(int(x * gw / W), gw - 1)] >= LIT))
        return cls(W, H, t, th, tm, tb, lit)

    def inside(self, segments, left, top, k):
        """inside(x, y) of the lit segments, the digit's box at (left, top), k output texels per Dreamcast texel."""
        W, H, t, th, tm, tb = self.W, self.H, self.t, self.th, self.tm, self.tb
        g = GAP * t / np.sqrt(2)          # each point stops this far short of the other segment's centre line
        xl, xr = t / 2, W - t / 2         # the verticals' centre lines
        yt, ym, yb = th / 2, H / 2, H - tb / 2
        bars = {'a': ('h', yt, th, xl, xr), 'g': ('h', ym, tm, xl, xr), 'd': ('h', yb, tb, xl, xr),
                'f': ('v', xl, t, yt, ym), 'e': ('v', xl, t, ym, yb), 'b': ('v', xr, t, yt, ym), 'c': ('v', xr, t, ym, yb)}
        lit = [bars[seg] for seg in segments]

        def inside(x, y):
            u, v = (x - left) / k, (y - top) / k
            ok = np.zeros(np.broadcast(u, v).shape, bool)
            for kind, c, thick, a, b in lit:
                along, across = (u, v) if kind == 'h' else (v, u)
                d = np.abs(across - c)
                ok |= (d <= thick / 2) & (along - (a + g) >= d) & ((b - g) - along >= d)
            return ok
        return inside


class DigitFont:
    """A Dreamcast digit font: its glyphs' outlines (trace) and the '8' ink box that frames the digits."""

    def __init__(self, alpha, glyphs):
        import fonts
        self.alpha, self.glyphs = alpha, glyphs
        self.ink = {}
        for code, (_, x0, y0, x1, y1) in glyphs.items():
            g = alpha[y0:y1 + 1, x0:x1 + 1]
            cols, rows = fonts.ink_extent(g, 0), fonts.ink_extent(g, 1)
            if cols and rows:
                self.ink[code] = (cols, rows)
        (c0, c1), (r0, r1) = self.ink[ord('8')]
        self.W, self.H, self.top = c1 - c0, r1 - r0, r0

    def box(self, code):
        _, x0, y0, x1, y1 = self.glyphs[code]
        return self.alpha[y0:y1 + 1, x0:x1 + 1]

    def outline(self, code):
        """The glyph's outline: '.' and ':' are solid blocks on the disc, so their rectangles (dot_rects); the others
        traced."""
        if chr(code) in '.:':
            return [np.array([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], np.float64)
                    for x0, y0, x1, y1 in dot_rects(self.box(code))]
        return trace(self.box(code))


def dot_rects(glyph):
    """The solid blocks of a glyph ('.', ':') as rectangles (x0, y0, x1, y1) in its box's texels: one per run of inked
    rows, its edges placed by the coverage of its outer rows and columns (a half-covered last row ends halfway)."""
    rows_on = glyph.max(1) >= 0.25
    rects = []
    y = 0
    while y < len(rows_on):
        if not rows_on[y]:
            y += 1
            continue
        start = y
        while y < len(rows_on) and rows_on[y]:
            y += 1
        band = glyph[start:y]
        cols = band.max(0)
        inked = np.nonzero(cols >= 0.25)[0]
        c0, c1 = inked[0], inked[-1]
        x0 = c0 + 1 - cols[c0] if cols[c0] < 1 else c0
        x1 = c1 + cols[c1]
        prof = band.max(1)
        y0 = start + 1 - prof[0]
        y1 = y - 1 + prof[-1]
        # faint rows just outside the band (coverage under the run threshold) extend it by their coverage
        if start > 0:
            y0 -= glyph[start - 1].max()
        if y < len(rows_on):
            y1 += glyph[y].max()
        rects.append((float(x0), float(y0), float(x1), float(y1)))
    return rects


def digit_pages(dc_files, review=None):
    """{key: (rgba image, label)} of the three digit pages, {('notes', font): notes} and {('boxes', key): glyph cell
    records} (the renderers' glyph cells, textures/glyph_boxes.json; fonts.glyph_atlas's format).

    Every glyph is drawn at one scale per font, the digits as tall as the N64's '8' ink: digits and '-' from the segment
    design (SegmentDesign, its ends fitted to each Dreamcast digit), '.' and ':' the disc's blocks, '/' the disc outline,
    'X' (a solid block) the N64's ink box; a glyph the Dreamcast font lacks keeps the N64's. The digits and '-' share one
    frame (the Dreamcast '8' ink box): centred in the '8''s N64 box, and in every other digit's box at the place that the
    game's draw position puts it (draw_offset), so a digit drawn where the dim '8' is lights exactly that '8''s segments,
    whatever its N64 box's width; '.', ':' and '/' are centred on the N64 glyph's ink; all stand on the same rows.

    Each glyph is drawn twice: clipped into the page layout (scale x the N64 page, its gutters empty: any rectangle that is
    not a glyph box samples it), and whole in a cell of its own packed below the layout, the N64 box grown as far as the
    ink runs past it: the renderer draws a glyph box from its cell, so a digit wider than its box keeps the Dreamcast size
    and overhangs the box instead of being drawn smaller."""
    import fonts
    out = {}
    for dc_stem, font_res, metrics_res in DIGIT_FONTS:
        dc = dc_files.font(dc_stem)
        if dc is None:
            print('[hud] %s: not on the disc(s), %s stays the N64\'s' % (dc_stem, font_res), flush=True)
            continue
        font = DigitFont(*dc)
        design = SegmentDesign.measure(*dc)
        pages = fonts.n64_pages(font_res)
        metrics = read_bytes(os.path.join(fonts.RES, metrics_res + '.bin'))
        n64_glyphs = fonts.glyph_records(metrics)
        page_alpha = [p.alpha for p in pages]
        s = SCALE
        b8 = n64_glyphs[ord('8')]
        _, rows8 = fonts.ink_box(page_alpha[b8[0]], b8)
        n64_top, n64_bottom = rows8[0] * s, rows8[1] * s           # in the '8' box
        k = (n64_bottom - n64_top) / font.H
        top = (n64_top + n64_bottom) / 2 - font.H * k / 2           # the '8' ink top in its box, centred on the N64's
        # the digits' frame left, from the game's draw position (output texels): centred in the '8''s box
        eight_width = b8[3] - b8[1] + 1
        frame_left = draw_offset(metrics, eight_width) * s + (eight_width * s - font.W * k) / 2
        covs = [np.zeros((p.height * s, p.width * s)) for p in pages]
        cells = [[] for _ in pages]
        notes = {'scale': SCALE, 'dc_digit': [font.W, font.H], 'texels_per_dc_texel': round(k, 3), 'drawn': [], 'n64': [],
                 'overhang': {}, 'segments': {d: design.lit[d] for d in design.lit},
                 'segment_thickness': [round(design.t, 2), round(design.th, 2), round(design.tm, 2), round(design.tb, 2)]}
        for code, (b, x0, y0, x1, y1) in sorted(n64_glyphs.items()):
            if b >= len(pages):
                continue
            ch = chr(code)
            bw, bh = (x1 - x0 + 1) * s, (y1 - y0 + 1) * s
            gl, gr, gt, gb = fonts.gutters(n64_glyphs, code)
            n64_box = page_alpha[b][y0:y1 + 1, x0:x1 + 1]
            n64_ink = fonts.ink_box(page_alpha[b], (b, x0, y0, x1, y1))
            draw = glyph_drawing(ch, code, font, design, k, top, frame_left - draw_offset(metrics, x1 - x0 + 1) * s, n64_ink)
            if draw is None:
                big = np.kron(n64_box, np.ones((s, s)))
                covs[b][y0 * s:(y1 + 1) * s, x0 * s:(x1 + 1) * s] = big
                cells[b].append(((x0, y0, x1, y1), big, (0, 0, 0, 0)))
                notes['n64'].append(ch)
                continue
            cov = draw(bh, bw, 0, 0)
            if gl:
                cov[:, :gl] = 0
            if gr:
                cov[:, bw - gr:] = 0
            if gt:
                cov[:gt] = 0
            if gb:
                cov[bh - gb:] = 0
            covs[b][y0 * s:(y1 + 1) * s, x0 * s:(x1 + 1) * s] = cov
            # the whole glyph: drawn with room around the box, cut to the box grown to the ink (and the filter's margin)
            room = 4 * s
            wide = draw(bh + 2 * room, bw + 2 * room, room, room)
            cols, rows = np.nonzero(wide.max(0) > 0)[0], np.nonzero(wide.max(1) > 0)[0]
            m = fonts.CELL_MARGIN
            cx0 = min(room, cols[0] - m) if len(cols) else room
            cy0 = min(room, rows[0] - m) if len(rows) else room
            cx1 = max(room + bw, cols[-1] + 1 + m) if len(cols) else room + bw
            cy1 = max(room + bh, rows[-1] + 1 + m) if len(rows) else room + bh
            grow = (room - cx0, room - cy0, cx1 - room - bw, cy1 - room - bh)
            if any(grow):
                notes['overhang'][ch] = [v / s for v in grow]
            cells[b].append(((x0, y0, x1, y1), wide[cy0:cy1, cx0:cx1], grow))
            notes['drawn'].append(ch)
        images = []
        for page, cov, page_cells in zip(pages, covs, cells):
            image, records = pack_cells(page, cov, page_cells)
            images.append(image)
            out[page.key] = (page_rgba_scaled(page, image), '%s <- %s' % (font_res, dc_stem))
            out[('boxes', page.key)] = {'scale': s, 'glyphs': records}
        notes['keys'] = [p.key for p in pages]
        notes['check'] = glyph_check(font, design)
        print('[hud] %s <- %s: %s drawn, %s kept, %.3f texels per Dreamcast texel, %d glyph cell(s) past their box (by at '
              'most %.2f N64 texel), keys %s; against the disc glyphs, worst mean difference %.3f (%s)' % (
                  font_res, dc_stem, ''.join(notes['drawn']), ''.join(notes['n64']) or 'none', k, len(notes['overhang']),
                  max((max(v) for v in notes['overhang'].values()), default=0), ' '.join(notes['keys']),
                  max(notes['check'].values()), max(notes['check'], key=notes['check'].get)), flush=True)
        if review:
            review_page(os.path.join(review, 'hud_%s.png' % dc_stem), pages, images)
            glyph_sheet(os.path.join(review, 'hud_%s_glyphs.png' % dc_stem), font, pages, covs, n64_glyphs)
        out[('notes', font_res)] = notes
    return out


def glyph_drawing(ch, code, font, design, k, top, frame_left, n64_ink):
    """draw(height, width, dx, dy) -> coverage of the glyph with its N64 box's top-left at (dx, dy), or None (no
    Dreamcast glyph: the N64's stays). frame_left: the digits' frame left in this glyph's box (output texels)."""
    s = SCALE
    if not n64_ink:
        return None
    if ch == 'X':
        (c0, c1), (r0, r1) = n64_ink
        return lambda h, w, dx, dy: coverage(h, w, polygon_inside([(c0 * s + dx, r0 * s + dy), (c1 * s + dx, r0 * s + dy),
                                                                   (c1 * s + dx, r1 * s + dy), (c0 * s + dx, r1 * s + dy)]))
    if ch.isdigit() or ch == '-':
        # the segment design (traced outlines of even the 40-point digits lose their one-texel gaps at the middle joints
        # to the texels: spurs and merged segments)
        lit = design.lit[ch] if ch.isdigit() else 'g'
        return lambda h, w, dx, dy: coverage(h, w, design.inside(lit, frame_left + dx, top + dy, k))
    if code in font.ink:
        (dc0, dc1), _ = font.ink[code]
        width = (dc1 - dc0) * k
        left = (n64_ink[0][0] + n64_ink[0][1]) / 2 * s - width / 2
        ox, oy = left - dc0 * k, top - font.top * k
        polys = font.outline(code)
        return lambda h, w, dx, dy: fill_polygons(h, w, [p * k + (ox + dx, oy + dy) for p in polys])
    return None


def pack_cells(page, layout, page_cells):
    """(image, records): the page layout with the glyph cells packed in rows below it, and per glyph the record
    [x0, y0, x1, y1, u0, v0, u1, v1, left, top, right, bottom] (fonts.glyph_atlas: the N64 box, its cell in N64 texel
    units of the image, end exclusive, and how far the cell runs past the box)."""
    import fonts
    s, spacing = SCALE, fonts.CELL_SPACING
    width = page.width * s
    placed, x, y, row_height = [], spacing, page.height * s + spacing, 0
    for box, cell, grow in page_cells:
        h, w = cell.shape
        if w + 2 * spacing > width:
            raise ValueError('%s: a glyph cell %d texels wide does not fit the page' % (page.name, w))
        if x + w + spacing > width:
            x, y, row_height = spacing, y + row_height + spacing, 0
        placed.append((box, cell, grow, x, y))
        x += w + spacing
        row_height = max(row_height, h)
    height = -(-(y + row_height + spacing) // s) * s
    image = np.zeros((height, width))
    image[:layout.shape[0], :layout.shape[1]] = layout
    records = []
    for (x0, y0, x1, y1), cell, (gl, gt, gr, gb), cx, cy in placed:
        h, w = cell.shape
        image[cy:cy + h, cx:cx + w] = cell
        records.append([x0, y0, x1, y1, cx / s, cy / s, (cx + w) / s, (cy + h) / s, gl / s, gt / s, gr / s, gb / s])
    return image, records


def glyph_as_drawn(image_alpha, record, metrics, scale=SCALE):
    """(coverage, left, top): a glyph's cell cut from a replacement page image, as the renderer draws it when the game
    draws the glyph at a position: left and top in replacement texels from that position (the box at draw_offset, the
    cell past it by the record's overhang). record: a glyph_boxes.json record."""
    x0, y0, x1, y1, u0, v0, u1, v1, gl, gt, gr, gb = record
    cell = image_alpha[int(round(v0 * scale)):int(round(v1 * scale)), int(round(u0 * scale)):int(round(u1 * scale))]
    return cell, int(round((draw_offset(metrics, x1 - x0 + 1) - gl) * scale)), int(round(-gt * scale))


def ghost_misses(image_alpha, records, metrics, scale=SCALE):
    """{digit: replacement texels} of each digit drawn where the game draws it over the dim '8' (the speedometer) that
    are lit where the '8' is not: 0 when every lit segment lies on the '8''s. records: {code: glyph_boxes.json record}."""
    out = {}
    eight, ex, ey = glyph_as_drawn(image_alpha, records[ord('8')], metrics, scale)
    for d in '0123456789':
        if ord(d) not in records:
            continue
        cov, x, y = glyph_as_drawn(image_alpha, records[ord(d)], metrics, scale)
        left, top = min(x, ex), min(y, ey)
        width = max(x + cov.shape[1], ex + eight.shape[1]) - left
        height = max(y + cov.shape[0], ey + eight.shape[0]) - top
        ghost, lit = np.zeros((height, width)), np.zeros((height, width))
        ghost[ey - top:ey - top + eight.shape[0], ex - left:ex - left + eight.shape[1]] = eight
        lit[y - top:y - top + cov.shape[0], x - left:x - left + cov.shape[1]] = cov
        out[d] = int((lit - ghost > 0.25).sum())
    return out


def glyph_check(font, design):
    """{glyph: mean |coverage difference|} of each glyph as drawn at the disc's own size and place against the disc
    glyph's coverage, texel by texel."""
    out = {}
    for code in sorted(font.ink):
        ch = chr(code)
        g = font.box(code)
        (c0, c1), _ = font.ink[code]
        if ch.isdigit() or ch == '-':
            left = c1 - design.W if ch == '1' else c0
            lit = design.lit[ch] if ch.isdigit() else 'g'
            back = coverage(g.shape[0], g.shape[1], design.inside(lit, left, font.top, 1.0))
        else:
            back = fill_polygons(g.shape[0], g.shape[1], font.outline(code))
        out[ch] = round(float(np.abs(back - g).mean()), 4)
    return out


def glyph_sheet(path, font, pages, covs, n64_glyphs):
    """Per glyph: the disc glyph (16 x per Dreamcast texel, nearest) beside its traced replacement cut from the page
    (scaled to the same size), light on dark."""
    import cv2
    up = 16
    tiles = []
    for code in sorted(font.ink):
        if code not in n64_glyphs:
            continue
        g = np.kron(font.box(code), np.ones((up, up)))
        b, x0, y0, x1, y1 = n64_glyphs[code]
        rep = covs[b][y0 * SCALE:(y1 + 1) * SCALE, x0 * SCALE:(x1 + 1) * SCALE]
        f = up * 2 / SCALE                       # the page is 8 x the N64, the disc 2 x: the same size at 16 x the disc
        rep = cv2.resize(rep.astype(np.float32), None, fx=f, fy=f, interpolation=cv2.INTER_NEAREST)
        h = max(g.shape[0], rep.shape[0])
        tile = np.zeros((h + 8, g.shape[1] + rep.shape[1] + 24))
        tile[:g.shape[0], :g.shape[1]] = g
        tile[:rep.shape[0], g.shape[1] + 16:g.shape[1] + 16 + rep.shape[1]] = rep
        tile[:, g.shape[1] + 6:g.shape[1] + 10] = 0.35
        tiles.append(tile)
    width = max(t.shape[1] for t in tiles)
    per_row = max(1, 2400 // width)
    rows = []
    for i in range(0, len(tiles), per_row):
        row = [np.pad(t, ((0, max(x.shape[0] for x in tiles[i:i + per_row]) - t.shape[0]), (0, width - t.shape[1])))
               for t in tiles[i:i + per_row]]
        rows.append(np.concatenate(row, 1))
    w = max(r.shape[1] for r in rows)
    sheet = np.concatenate([np.pad(r, ((0, 0), (0, w - r.shape[1]))) for r in rows], 0)
    Image.fromarray((24 + sheet * 220).clip(0, 255).astype(np.uint8), 'L').save(path)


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
        img = to_rgba8(box(r))
        save(r.key(), img, name)
        if review:
            review_pair(os.path.join(review, 'hud_%s.png' % name), r.rgba(), img)
    r = recs['MAPDOT']
    img = to_rgba8(mapdot(r))
    save(r.key(), img, 'MAPDOT')
    if review:
        review_pair(os.path.join(review, 'hud_MAPDOT.png'), r.rgba(), img)
    for r in (recs['RADAR_LG'], hud_records(HUD_MD_RESOURCE)['RADAR_MD']):
        img = to_rgba8(box(r))
        save(r.key(), img, r.name)
        if review:
            review_pair(os.path.join(review, 'hud_%s.png' % r.name), r.rgba(), img)
    r = recs['RADARBLIP']
    save(r.key(), to_rgba8(texels(r)), 'RADARBLIP')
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
        boxes_path = os.path.join(tex_dir, 'glyph_boxes.json')
        boxes = {}
        if os.path.exists(boxes_path):          # fonts.py's pages: this adds the digit pages' cells to them
            with open(boxes_path) as f:
                boxes = json.load(f)
        for key, val in pages.items():
            if isinstance(key, tuple) and key[0] == 'boxes':
                boxes[key[1]] = val
            elif isinstance(key, tuple):
                report['digits ' + key[1]] = val
            else:
                save(key, val[0], val[1])
        with open(boxes_path, 'w') as f:
            json.dump(boxes, f, sort_keys=True, separators=(',', ':'))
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
