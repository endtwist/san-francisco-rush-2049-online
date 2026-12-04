"""tools/rebuild/gen_art.py -- the rebuilt stretch's generated art: the businesses' signs, the window and shop interiors, the skyline's
window grids and the feature building's screen. Original designs: invented names, lettered in OFL fonts (tools/rebuild/manifest.json),
no brand, logo or real sign copied.

  python3 -I tools/rebuild/gen_art.py OUT_DIR [--fonts DIR] [--src DOWNLOADS]

Also the tiling materials at their in-game size (prepare_textures) and the street trees' leaf clusters.

Writes OUT_DIR/<name>.png (sRGB, straight alpha) and OUT_DIR/signs.json (each sign's name, kind, size in metres, glow colour).
Signs are lit boxes and letters: a dark painted metal face, the lettering lit (its colour carries the glow; the runtime's emissive
material takes it), a thin lit border where the sign is a neon one; neon only as part of the lettering of a sign.
"""
import json
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

LANE = os.environ.get('REBUILD_ROOT') or os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'rebuild-assets')   # (common.LANE)
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(LANE, 'art')
FONTS = sys.argv[sys.argv.index('--fonts') + 1] if '--fonts' in sys.argv else os.path.join(LANE, 'assets', 'download', 'fonts')
os.makedirs(OUT, exist_ok=True)
RNG = np.random.default_rng(2049)

PINK, CYAN, AMBER, VIOLET, RED, TEAL, GREEN, WHITE = ((255, 60, 170), (60, 220, 255), (255, 170, 60), (170, 90, 255), (255, 60, 50),
                                                       (40, 230, 190), (90, 255, 120), (255, 240, 220))

# the stretch's businesses: name, kind (what the storefront is), lettering font, glow colour, sign style
BUSINESSES = [
    ('KUMO RAMEN', 'noodle bar', 'Righteous-Regular.ttf', PINK, 'neon'),
    ('HOTEL ORBIT', 'hotel', 'Audiowide-Regular.ttf', CYAN, 'blade'),
    ('VOLT  ARCADE', 'arcade', 'Monoton-Regular.ttf', VIOLET, 'neon'),
    ('MIDNIGHT DINER', 'diner', 'Pacifico-Regular.ttf', RED, 'neon'),
    ('ECHO RECORDS', 'record shop', 'BebasNeue-Regular.ttf', AMBER, 'box'),
    ('NOVA PHARMACY', 'pharmacy', 'Anton-Regular.ttf', GREEN, 'box'),
    ('LUNA KARAOKE', 'karaoke bar', 'Pacifico-Regular.ttf', VIOLET, 'blade'),
    ('SUSHI 24', 'sushi bar', 'Righteous-Regular.ttf', TEAL, 'neon'),
    ('CIRCUIT CAFE', 'all-night cafe', 'Audiowide-Regular.ttf', AMBER, 'neon'),
    ('PIXEL BAR', 'bar', 'Monoton-Regular.ttf', CYAN, 'neon'),
    ('HOTPOT HOUSE', 'hotpot restaurant', 'BebasNeue-Regular.ttf', RED, 'box'),
    ('LAUNDROMAT', 'laundromat', 'Anton-Regular.ttf', WHITE, 'box'),
    ('STARLITE', 'cocktail lounge', 'Pacifico-Regular.ttf', PINK, 'blade'),
    ('GRID GARAGE', 'parking garage', 'Anton-Regular.ttf', GREEN, 'blade'),
    ('BAO BAO', 'dumpling shop', 'Righteous-Regular.ttf', AMBER, 'neon'),
    ('OPEN 24H', 'convenience store', 'BebasNeue-Regular.ttf', CYAN, 'box'),
    ('COBALT NOODLE', 'noodle shop', 'BebasNeue-Regular.ttf', CYAN, 'neon'),
    ('BLUE HOUR', 'jazz bar', 'Pacifico-Regular.ttf', VIOLET, 'neon'),
    ('ION REPAIR', 'phone repair', 'Audiowide-Regular.ttf', TEAL, 'box'),
    ('VELVET TEA', 'tea house', 'Righteous-Regular.ttf', PINK, 'neon'),
    ('GYOZA 9', 'dumpling bar', 'Anton-Regular.ttf', AMBER, 'neon'),
    ('CHROME CUTS', 'barber', 'Monoton-Regular.ttf', CYAN, 'blade'),
    ('MOTH BOOKS', 'bookshop', 'BebasNeue-Regular.ttf', AMBER, 'box'),
    ('RAINCHECK', 'bar', 'Pacifico-Regular.ttf', PINK, 'blade'),
    ('TOFU STAND', 'tofu shop', 'Righteous-Regular.ttf', GREEN, 'box'),
    ('LOTUS PHO', 'pho restaurant', 'Righteous-Regular.ttf', RED, 'neon'),
    ('HALO WASH', 'coin laundry', 'Audiowide-Regular.ttf', CYAN, 'box'),
    ('KILN BAKERY', 'bakery', 'BebasNeue-Regular.ttf', AMBER, 'box'),
    ('SIGNAL ARCADE', 'arcade', 'Audiowide-Regular.ttf', PINK, 'blade'),
    ('MAGENTA FLORIST', 'florist', 'Pacifico-Regular.ttf', PINK, 'box'),
]
# a shop's interior light by its sign colour: the shops atlas row (0 warm amber, 1 cool fluorescent, 2 magenta / violet, 3 red-orange)
SHOP_ROW = {PINK: 2, VIOLET: 2, CYAN: 1, TEAL: 1, GREEN: 1, WHITE: 1, AMBER: 0, RED: 3}


def font(name, size):
    return ImageFont.truetype(os.path.join(FONTS, name), size)


def glow(img, colour, radius, strength):
    """a soft halo of the lit pixels (the lettering's light on the sign's own face)"""
    a = np.asarray(img.split()[-1], dtype=np.float32) / 255
    halo = Image.fromarray((a * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(radius))
    h = np.asarray(halo, dtype=np.float32)[..., None] / 255 * strength
    return h * np.array(colour, dtype=np.float32)[None, None, :]


def lettering(text, fnt, colour, w, h, pad=0.12, vertical=False):
    """the lit letters (RGBA, alpha = letter), fitted into w x h"""
    im = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    if vertical:
        chars = [c for c in text if c != ' ']
        n = len(chars)
        cell = h * (1 - 2 * pad) / n
        size = int(min(cell * 0.95, w * (1 - 2 * pad)))
        f = font(fnt, max(size, 8))
        for i, c in enumerate(chars):
            bb = d.textbbox((0, 0), c, font=f)
            x = (w - (bb[2] - bb[0])) / 2 - bb[0]
            y = h * pad + cell * i + (cell - (bb[3] - bb[1])) / 2 - bb[1]
            d.text((x, y), c, font=f, fill=colour + (255,))
        return im
    size = int(h * (1 - 2 * pad))
    f = font(fnt, size)
    while True:
        bb = d.textbbox((0, 0), text, font=f)
        if bb[2] - bb[0] <= w * (1 - 2 * pad) or size < 10:
            break
        size = int(size * 0.92)
        f = font(fnt, size)
    x = (w - (bb[2] - bb[0])) / 2 - bb[0]
    y = (h - (bb[3] - bb[1])) / 2 - bb[1]
    d.text((x, y), text, font=f, fill=colour + (255,))
    return im


def sign(name, text, fnt, colour, style, w_m, h_m, ppm=256, vertical=False):
    """a sign's face: painted dark metal, lit lettering, a neon frame for a neon sign; size in metres"""
    w, h = int(w_m * ppm), int(h_m * ppm)
    base = np.zeros((h, w, 3), np.float32)
    # the face: dark painted metal with a faint vertical grain and an edge bevel
    base[:] = np.array([16, 15, 18], np.float32)
    base += RNG.normal(0, 2.0, (h, w, 1))
    yy, xx = np.mgrid[0:h, 0:w]
    edge = np.minimum(np.minimum(xx, w - 1 - xx), np.minimum(yy, h - 1 - yy))
    base[edge < max(3, ppm // 24)] = np.array([46, 46, 50], np.float32)
    if style == 'box':   # a backlit box: the whole face glows faintly in its colour, letters dark on it, then lit
        base[edge >= max(3, ppm // 24)] = np.array(colour, np.float32) * 0.22 + 18
    lt = lettering(text, fnt, colour, w, h, vertical=vertical)
    halo = glow(lt, colour, max(2, ppm // 10), 0.9)
    a = np.asarray(lt, np.float32)[..., 3:4] / 255
    core = np.minimum(np.array(colour, np.float32) * 0.55 + 140, 255)   # a lit tube / letter is near white at its core
    rgb = base * (1 - a) + (np.asarray(lt, np.float32)[..., :3] * 0.4 + core * 0.6) * a
    rgb = np.minimum(rgb + halo * (1 - a), 255)
    if style == 'neon':   # the tube outline of the sign, inset from the edge
        o = Image.new('RGBA', (w, h), (0, 0, 0, 0))
        d = ImageDraw.Draw(o)
        m = max(6, ppm // 8)
        d.rounded_rectangle([m, m, w - 1 - m, h - 1 - m], radius=m * 1.5, outline=colour + (255,), width=max(2, ppm // 32))
        ao = np.asarray(o, np.float32)[..., 3:4] / 255
        rgb = np.minimum(rgb * (1 - ao) + core * ao + glow(o, colour, max(2, ppm // 12), 0.7) * (1 - ao), 255)
    out = Image.fromarray(rgb.astype(np.uint8), 'RGB')
    out.save(os.path.join(OUT, name + '.png'))
    return {'name': name, 'text': text, 'style': style, 'size': [w_m, h_m], 'glow': [c / 255 for c in colour], 'vertical': vertical}


def interiors(name, kinds, cell=512, n=4, shop=False):
    """an atlas of n x n room / shop interiors seen through a window: back wall, floor, ceiling light, furniture silhouettes, blinds or
    curtains; each cell its own light level (the alpha: 0 a dark room, 1 a lit one)"""
    W = cell * n
    atlas = np.zeros((W, W, 4), np.float32)
    for k in range(n * n):
        cx, cy = (k % n) * cell, (k // n) * cell
        kind = kinds[k % len(kinds)]
        warm = RNG.uniform(0, 1)
        lit = kind != 'dark'
        tint = np.array([255, 190, 120]) if warm > 0.5 else (np.array([150, 190, 255]) if warm > 0.18 else np.array([110, 140, 255]))
        if shop:   # each row its light: warm amber, cool fluorescent, magenta / violet, red-orange
            tint = np.array([[255, 176, 90], [170, 235, 255], [235, 110, 255], [255, 105, 60]][k // n])
        img = Image.new('RGB', (cell, cell))
        d = ImageDraw.Draw(img)
        lvl = RNG.uniform(0.55, 1.0) if lit else RNG.uniform(0.03, 0.08)
        back = tuple(int(c * lvl * 0.55) for c in tint)
        d.rectangle([0, 0, cell, cell], fill=back)
        # floor and ceiling in perspective: the room's box seen from outside, its back wall in the middle
        m = int(cell * 0.18)
        fl = tuple(int(c * lvl * 0.3) for c in tint)
        ce = tuple(int(c * lvl * 0.75) for c in tint)
        d.polygon([(0, cell), (cell, cell), (cell - m, cell - m), (m, cell - m)], fill=fl)
        d.polygon([(0, 0), (cell, 0), (cell - m, m), (m, m)], fill=ce)
        d.polygon([(0, 0), (m, m), (m, cell - m), (0, cell)], fill=tuple(int(c * lvl * 0.45) for c in tint))
        d.polygon([(cell, 0), (cell - m, m), (cell - m, cell - m), (cell, cell)], fill=tuple(int(c * lvl * 0.4) for c in tint))
        if lit:   # the ceiling light
            lx = RNG.uniform(0.3, 0.7) * cell
            d.rectangle([lx - cell * 0.12, m - 4, lx + cell * 0.12, m + 2], fill=tuple(min(255, int(c * 1.0 + 40)) for c in tint))
        if shop:   # shelves / counter / menu boards
            for r in range(3):
                y = int(cell * (0.35 + 0.17 * r))
                d.rectangle([m + 6, y, cell - m - 6, y + 8], fill=tuple(int(c * lvl * 0.2) for c in tint))
                x = m + 10
                while x < cell - m - 20:   # goods on the shelf, packed, each with a label band
                    wv, hv = RNG.uniform(8, 20), RNG.uniform(14, 44)
                    col = tuple(int(v) for v in RNG.integers(40, 230, 3) * lvl)
                    d.rectangle([x, y - hv, x + wv, y], fill=col)
                    d.rectangle([x, y - hv * 0.6, x + wv, y - hv * 0.45], fill=tuple(min(255, int(v * 1.4 + 30)) for v in col))
                    x += wv + RNG.uniform(1, 4)
            d.rectangle([cell * 0.2, cell * 0.78, cell * 0.8, cell], fill=tuple(int(c * lvl * 0.18) for c in tint))
            if k % n in (1, 3):   # a lit menu board / display over the counter
                mx = RNG.uniform(0.2, 0.45) * cell
                d.rectangle([mx, m + 14, mx + cell * 0.35, m + 14 + cell * 0.12], fill=tuple(min(255, int(c * 0.9 + 60)) for c in tint))
                for r in range(4):
                    yy0 = m + 20 + r * cell * 0.025
                    d.line([(mx + 8, yy0), (mx + cell * 0.25, yy0)], fill=tuple(int(c * 0.25) for c in tint), width=3)
            if k % n == 2:   # a person at the counter
                x = RNG.uniform(cell * 0.3, cell * 0.6)
                d.ellipse([x, cell * 0.5, x + cell * 0.06, cell * 0.57], fill=(14, 10, 12))
                d.rectangle([x - cell * 0.012, cell * 0.57, x + cell * 0.072, cell * 0.8], fill=(14, 10, 12))
        else:   # furniture silhouettes, a figure now and then
            for j in range(int(RNG.integers(1, 4))):
                x = RNG.uniform(0, cell * 0.8)
                d.rectangle([x, cell * RNG.uniform(0.55, 0.7), x + RNG.uniform(cell * 0.1, cell * 0.3), cell], fill=tuple(int(c * lvl * 0.12) for c in tint))
            if lit and RNG.uniform() < 0.25:
                x = RNG.uniform(cell * 0.2, cell * 0.7)
                d.ellipse([x, cell * 0.42, x + cell * 0.07, cell * 0.5], fill=(10, 8, 8))
                d.rectangle([x - cell * 0.01, cell * 0.5, x + cell * 0.08, cell * 0.85], fill=(10, 8, 8))
            if kind == 'blinds':
                for y in range(0, cell, 9):
                    d.line([(0, y), (cell, y)], fill=tuple(int(c * lvl * 0.8) for c in tint), width=4)
            if kind == 'curtain':
                for x in range(0, cell, 14):
                    d.line([(x, 0), (x + 4, cell)], fill=tuple(int(c * lvl * 0.9) for c in tint), width=8)
        a = np.asarray(img, np.float32)
        atlas[cy:cy + cell, cx:cx + cell, :3] = a
        atlas[cy:cy + cell, cx:cx + cell, 3] = 255 * (lvl if lit else 0)
    Image.fromarray(atlas.clip(0, 255).astype(np.uint8), 'RGBA').save(os.path.join(OUT, name + '.png'))


def start_check(name, w=512):
    """the start line's chequer: 2 x 2 squares (the material repeats it), white road paint worn by tyres on dark asphalt"""
    yy, xx = np.mgrid[0:w, 0:w]
    sq = ((xx // (w // 2)) + (yy // (w // 2))) % 2 == 0
    grain = RNG.normal(0, 1, (w, w))
    im = np.zeros((w, w, 3), np.float32) + np.array([26, 26, 28]) + grain[..., None] * 3
    wear = RNG.uniform(0, 1, (w, w)) * 0.5 + np.repeat(RNG.uniform(0, 1, (1, w)), w, 0) * 0.5   # flecks and scuffs along the road
    paint = sq & (wear > 0.22)
    im[paint] = (np.array([218, 216, 208]) * (0.85 + 0.15 * RNG.uniform(0, 1, (w, w))[..., None]))[paint]
    Image.fromarray(im.clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, name + '.png'))


def vending(name, w=256, h=512):
    """a drinks vending machine's lit front: rows of cans and bottles behind glass, their buttons, a dark coin panel (no brand)"""
    img = Image.new('RGB', (w, h), (205, 225, 240))
    d = ImageDraw.Draw(img)
    for r in range(4):
        y = int(h * (0.08 + r * 0.13))
        d.rectangle([10, y + 40, w - 10, y + 46], fill=(120, 130, 140))
        x = 16
        while x < w - 28:
            col = tuple(int(v) for v in RNG.integers(30, 255, 3))
            d.rounded_rectangle([x, y + 6, x + 18, y + 40], radius=5, fill=col)
            d.rectangle([x + 2, y + 18, x + 16, y + 26], fill=tuple(min(255, int(v * 0.4 + 150)) for v in col))
            d.rectangle([x + 4, y + 50, x + 14, y + 55], fill=(255, 60, 40) if RNG.uniform() < 0.2 else (60, 255, 120))
            x += 26
    d.rectangle([0, int(h * 0.62), w, h], fill=(22, 24, 30))
    d.rectangle([w * 0.62, h * 0.66, w * 0.9, h * 0.8], fill=(40, 44, 52))
    d.rectangle([w * 0.1, h * 0.84, w * 0.9, h * 0.94], fill=(8, 8, 10))
    img.save(os.path.join(OUT, name + '.png'))


def window_neon(name, text, fnt, colour, w=512, h=192):
    """a small neon in a shop window (OPEN, hours): the tube lettering on black (the glass behind it)"""
    lt = lettering(text, fnt, colour, w, h, pad=0.16)
    a = np.asarray(lt, np.float32)[..., 3:4] / 255
    core = np.minimum(np.array(colour, np.float32) * 0.55 + 140, 255)
    rgb = core * a + glow(lt, colour, 10, 1.0) * (1 - a)
    Image.fromarray(rgb.clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, name + '.png'))


def leaf_fronds(name, src):
    """the street trees' leaf cards: Poly Haven's jacaranda fronds (CC0; scanned on black), the black keyed out to the alpha, darkened
    a little toward the stems; FRONDS (below) are their rectangles, stem end first"""
    a = np.asarray(Image.open(os.path.join(src, 'jacaranda_tree', 'textures', 'jacaranda_tree_leaves_diff_1k.jpg')).convert('RGB'), np.float32)
    alpha = (a.max(2) > 34).astype(np.float32)
    rgb = a * np.array([0.82, 0.95, 0.85])   # a deeper, cooler green under a night sky
    p = np.concatenate([rgb, alpha[..., None] * 255], 2)
    Image.fromarray(p.clip(0, 255).astype(np.uint8), 'RGBA').save(os.path.join(OUT, name + '.png'))


def grime(src):
    """the facades' wear, as cut-out decals: dirt splashed up the foot of a wall (dense at the bottom, thinning up) and rain streaks
    running down from the sills"""
    h, w = 256, 1024
    yy = np.mgrid[0:h, 0:w][0] / h   # 0 at the top of the band
    n = np.zeros((h, w))
    for sc in (4, 16, 64):
        n += np.asarray(Image.fromarray((RNG.uniform(0, 255, (h // sc + 1, w // sc + 1))).astype(np.uint8)).resize((w, h), Image.BICUBIC), np.float32) / 255 / 3
    a = (n + yy ** 1.6 * 0.75 > 0.95).astype(np.uint8) * 255
    p = np.zeros((h, w, 4), np.uint8); p[..., :3] = (20, 18, 17); p[..., 3] = a
    Image.fromarray(p, 'RGBA').save(os.path.join(OUT, 'grime_base.png'))
    h, w = 512, 256
    p = np.zeros((h, w, 4), np.uint8); p[..., :3] = (24, 22, 21)
    for k in range(26):
        x = int(RNG.uniform(4, w - 8)); L = int(RNG.uniform(0.25, 1.0) * h); wd = int(RNG.integers(2, 7))
        fade = (RNG.uniform(0, 1, L) > np.linspace(0.05, 0.9, L))
        p[:L, x:x + wd, 3] = np.where(fade[:, None], 255, 0)
    Image.fromarray(p, 'RGBA').save(os.path.join(OUT, 'streaks.png'))


def banner(name, text, sub, w=2048, h=512):
    """the district's banner on a gantry over the road (printed fabric, lit by the gantry's own lamps): no business, the place's name"""
    yy, xx = np.mgrid[0:h, 0:w] / np.array([h, w])[:, None, None]
    im = np.array([12, 22, 70]) * (1 - yy[..., None]) + np.array([30, 10, 60]) * yy[..., None]
    img = Image.fromarray(im.clip(0, 255).astype(np.uint8))
    d = ImageDraw.Draw(img)
    d.rectangle([14, 14, w - 15, h - 15], outline=(235, 180, 80), width=6)
    f = font('BebasNeue-Regular.ttf', int(h * 0.5))
    bb = d.textbbox((0, 0), text, font=f)
    d.text(((w - (bb[2] - bb[0])) / 2 - bb[0], h * 0.1), text, font=f, fill=(250, 240, 225))
    f2 = font('Righteous-Regular.ttf', int(h * 0.13))
    bb = d.textbbox((0, 0), sub, font=f2)
    d.text(((w - (bb[2] - bb[0])) / 2 - bb[0], h * 0.68), sub, font=f2, fill=(235, 180, 80))
    img.save(os.path.join(OUT, name + '.png'))


def skyline_facades(src):
    """the distant towers' facades, one repeating tile each (8 bays of 1.5 m by 8 floors of 3.5 m: 12 x 28 m, 1024 px square, so a
    texel is ~1.2 x 2.7 cm): skyline_<kind>_albedo.png (the wall, the frames, the glass with the sky's gradient in it, the rooms'
    dim interiors seen through it) and skyline_<kind>_emit.png (only the lit rooms: clustered floors, mostly off; warm 2700 K,
    cool 4000 K, a few TV-blue; blinds, curtains, a back wall and a ceiling light in each, so they read as rooms, not squares).
    kinds: glass (curtain wall), concrete (punched), brick (punched), apartment (balconied)"""
    W = 1024
    bays, floors = 8, 8
    bw, fh = W // bays, W // floors
    kinds = {'glass': ((22, 26, 34), 0.9, 0.08), 'concrete': ((70, 70, 74), 0.55, 0.16), 'brick': ((72, 44, 38), 0.5, 0.18),
             'apartment': ((60, 58, 62), 0.6, 0.14)}
    temps = [np.array([255, 178, 100]), np.array([255, 205, 150]), np.array([215, 230, 255]), np.array([120, 150, 255])]
    for kind, (wall, win_w, frame) in kinds.items():
        alb = np.zeros((W, W, 3), np.float32) + np.array(wall, np.float32)
        emi = np.zeros((W, W, 3), np.float32)
        alb += RNG.normal(0, 4, (W, W, 1))
        lit_floor = RNG.uniform(0, 1, floors) < 0.4          # whole floors on or off (offices) ...
        for f in range(floors):
            run_lit = lit_floor[f]
            for b in range(bays):
                if RNG.uniform() < 0.25:
                    run_lit = not run_lit                         # ... in clusters along them
                x0 = b * bw + int(bw * (1 - win_w) / 2)
                x1 = (b + 1) * bw - int(bw * (1 - win_w) / 2)
                y0 = f * fh + int(fh * frame)
                y1 = (f + 1) * fh - int(fh * 0.12)
                if kind == 'glass':
                    y0 = f * fh + int(fh * 0.22)                  # spandrel band
                h, w = y1 - y0, x1 - x0
                yy = np.linspace(0, 1, h)[:, None, None]
                glass = np.array([30, 40, 62]) * (1 - yy) + np.array([14, 16, 26]) * yy   # the night sky in the glass, darker down
                room = glass.copy() + 0
                if run_lit and RNG.uniform() < 0.85:
                    tint = temps[min(3, int(RNG.choice(4, p=[0.45, 0.25, 0.22, 0.08])))]
                    lvl = RNG.uniform(0.35, 1.0)
                    back = tint * lvl * 0.55
                    rm = np.zeros((h, w, 3)) + back
                    rm[: max(2, h // 10)] = np.minimum(tint * lvl * 1.1, 255)            # the ceiling light
                    rm[int(h * 0.7):] *= 0.5                                              # the floor and desks, darker
                    if RNG.uniform() < 0.4:                                               # blinds
                        rm[::4] *= 0.45
                    if RNG.uniform() < 0.3:                                               # a curtain half drawn
                        rm[:, : int(w * RNG.uniform(0.2, 0.6))] *= 0.35
                    if RNG.uniform() < 0.35:                                              # someone / a plant / a shelf
                        cx = int(RNG.uniform(0.2, 0.8) * w)
                        rm[int(h * 0.45):, max(0, cx - w // 10): cx + w // 10] *= 0.3
                    emi[y0:y1, x0:x1] = rm
                    alb[y0:y1, x0:x1] = rm * 0.35 + glass * 0.65
                else:
                    alb[y0:y1, x0:x1] = glass + RNG.normal(0, 2, (h, w, 1))
                # the frame and a mullion
                alb[y0:y1, x0:x0 + 3] = alb[y0:y1, x1 - 3:x1] = np.array(wall) * 1.3
                alb[y0:y0 + 3, x0:x1] = np.array(wall) * 1.3
                alb[y0:y1, (x0 + x1) // 2 - 1:(x0 + x1) // 2 + 1] = np.array(wall) * 1.2
                if kind == 'apartment':                                                   # balcony rail across the bay
                    alb[y1 - int(h * 0.3):y1 - int(h * 0.3) + 3, x0:x1] = (90, 90, 96)
                    emi[y1 - int(h * 0.3):y1 - int(h * 0.3) + 3, x0:x1] *= 0.2
        Image.fromarray(alb[::-1].clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, f'skyline_{kind}_albedo.png'))
        Image.fromarray(emi[::-1].clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, f'skyline_{kind}_emit.png'))


def skyline_windows(name, w=512, h=1024):
    """a distant tower's face: a dark curtain wall with a grid of lit and dark windows, floor bands"""
    im = np.zeros((h, w, 3), np.float32) + np.array([10, 12, 18])
    fh, cw = 16, 12
    for y in range(0, h, fh):
        for x in range(0, w, cw):
            r = RNG.uniform()
            if r < 0.38:
                c = np.array([255, 200, 130]) if RNG.uniform() < 0.6 else np.array([190, 220, 255])
                im[y + 3:y + fh - 3, x + 2:x + cw - 2] = c * RNG.uniform(0.35, 0.9)
            else:
                im[y + 3:y + fh - 3, x + 2:x + cw - 2] = np.array([18, 22, 32])
        im[y:y + 2] = np.array([26, 26, 30])
    Image.fromarray(im.clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, name + '.png'))


def screen(name, w=2048, h=1152):
    """the feature building's big screen: an original abstract advert (a gradient field, rings, lettering)"""
    yy, xx = np.mgrid[0:h, 0:w] / np.array([h, w])[:, None, None]
    c0, c1 = np.array([255, 40, 150]), np.array([40, 80, 255])
    t = (xx * 0.7 + yy * 0.3)[..., None]
    im = c0 * (1 - t) + c1 * t
    for k in range(6):
        cx, cy, r = RNG.uniform(0.4, 0.9), RNG.uniform(0.2, 0.8), RNG.uniform(0.08, 0.3)
        dd = np.sqrt(((xx - cx) * w / h) ** 2 + (yy - cy) ** 2)
        im += (np.exp(-((dd - r) / 0.01) ** 2))[..., None] * 160
    img = Image.fromarray(im.clip(0, 255).astype(np.uint8))
    d = ImageDraw.Draw(img)
    f = font('Audiowide-Regular.ttf', int(h * 0.2))
    d.text((w * 0.06, h * 0.22), 'NIGHTFALL', font=f, fill=(255, 255, 255))
    f2 = font('BebasNeue-Regular.ttf', int(h * 0.11))
    d.text((w * 0.065, h * 0.5), 'RACE THE CITY  /  2049', font=f2, fill=(255, 230, 250))
    img.save(os.path.join(OUT, name + '.png'))


def billboard(name, w=2048, h=768):
    """a rooftop billboard's print: an original drink advert, lit from below by its lamps"""
    yy, xx = np.mgrid[0:h, 0:w] / np.array([h, w])[:, None, None]
    im = np.array([20, 160, 190]) * (1 - yy[..., None]) + np.array([10, 40, 90]) * yy[..., None]
    img = Image.fromarray(im.clip(0, 255).astype(np.uint8))
    d = ImageDraw.Draw(img)
    d.ellipse([w * 0.66, h * 0.1, w * 0.66 + h * 0.8, h * 0.9], fill=(255, 210, 60))
    d.ellipse([w * 0.70, h * 0.18, w * 0.66 + h * 0.72, h * 0.82], fill=(255, 150, 30))
    f = font('Anton-Regular.ttf', int(h * 0.36))
    d.text((w * 0.05, h * 0.12), 'SOLAR FIZZ', font=f, fill=(255, 255, 255))
    f2 = font('BebasNeue-Regular.ttf', int(h * 0.16))
    d.text((w * 0.055, h * 0.6), 'ICE COLD AFTER DARK', font=f2, fill=(220, 250, 255))
    img.save(os.path.join(OUT, name + '.png'))


TEXTURES = {   # source id -> (published name, size): albedo (the AO multiplied in), normal (OpenGL), roughness
    'asphalt_02': 1024, 'concrete_pavement': 1024, 'brushed_concrete': 1024, 'brick_wall_10': 1024, 'painted_plaster_wall': 1024,
    'concrete_tile_facade': 1024, 'rectangular_facade_tiles': 1024, 'painted_metal_shutter': 512, 'corrugated_iron_02': 512,
    'metal_plate': 512, 'leafy_grass': 512, 'bark_platanus': 512, 'herringbone_pavement_02': 1024, 'pavement_03': 1024,
    # the facades' large surfaces at twice the density (they stand next to the road at eye level): brick, stucco, dirty concrete
    'dark_brick_wall': 2048, 'blue_plaster_weathered': 2048, 'beige_wall_001': 2048, 'concrete_wall_003': 2048,
    'distressed_painted_planks': 1024, 'black_painted_planks': 1024,
}
TEXTURES.update({'brick_wall_10': 2048, 'painted_plaster_wall': 2048})


def prepare_textures(src):
    """the tiling materials at their in-game size (one texel density for the stretch: 1024 texels over the material's tile),
    PNG (the runtime's decoder): <id>_albedo.png, <id>_normal.png, <id>_rough.png"""
    for tid, size in TEXTURES.items():
        d = os.path.join(src, tid)
        dst = os.path.join(OUT, tid + '_albedo.png')
        if os.path.exists(dst):
            continue
        a = Image.open(os.path.join(d, f'{tid}_diff_2k.jpg')).convert('RGB').resize((size, size), Image.LANCZOS)
        aop = os.path.join(d, f'{tid}_ao_2k.jpg')
        if os.path.exists(aop):
            ao = np.asarray(Image.open(aop).convert('L').resize((size, size), Image.LANCZOS), np.float32) / 255
            a = Image.fromarray((np.asarray(a, np.float32) * (0.35 + 0.65 * ao)[..., None]).clip(0, 255).astype(np.uint8))
        a.save(dst)
        Image.open(os.path.join(d, f'{tid}_nor_gl_2k.jpg')).convert('RGB').resize((size, size), Image.LANCZOS).save(os.path.join(OUT, tid + '_normal.png'))
        Image.open(os.path.join(d, f'{tid}_rough_2k.jpg')).convert('L').resize((size // 2, size // 2), Image.LANCZOS).save(os.path.join(OUT, tid + '_rough.png'))


def leaves(name, w=1024):
    """a street tree's leaf clusters (2 x 2 cells, alpha cut out): overlapping leaves, darker toward each cluster's middle"""
    im = Image.new('RGBA', (w, w), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    c = w // 2
    for k in range(4):
        ox, oy = (k % 2) * c, (k // 2) * c
        for j in range(170):
            r = RNG.uniform(0, 0.42) * c
            t = RNG.uniform(0, 2 * math.pi)
            x, y = ox + c / 2 + math.cos(t) * r, oy + c / 2 + math.sin(t) * r * 0.85
            L = RNG.uniform(20, 44)
            ang = RNG.uniform(0, math.pi)
            dx, dy = math.cos(ang) * L / 2, math.sin(ang) * L / 2
            shade = 1 - 0.5 * (1 - r / (0.42 * c))
            g = RNG.uniform(0.75, 1.1) * shade
            col = (int(52 * g), int(88 * g), int(34 * g), 255)
            d.polygon([(x - dx, y - dy), (x - dy * 0.35, y + dx * 0.35), (x + dx, y + dy), (x + dy * 0.35, y - dx * 0.35)], fill=col)
    im.save(os.path.join(OUT, name + '.png'))


def decals():
    """the road's and pavements' decals (RGBA, alpha cut out): crack networks, puddles, a manhole cover, a utility plate, a tree pit
    grate, stains, worn lane paint"""
    W = 1024
    # cracks: random walks branching
    im = Image.new('RGBA', (W, W), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    for k in range(9):
        x, y, a = RNG.uniform(0, W), RNG.uniform(0, W), RNG.uniform(0, 2 * math.pi)
        stack = [(x, y, a, 60)]
        while stack:
            x, y, a, n = stack.pop()
            for j in range(n):
                a += RNG.normal(0, 0.35)
                nx, ny = x + math.cos(a) * 7, y + math.sin(a) * 7
                d.line([(x, y), (nx, ny)], fill=(14, 13, 12, 255), width=int(RNG.integers(2, 4)))
                x, y = nx, ny
                if RNG.uniform() < 0.05 and n > 10:
                    stack.append((x, y, a + RNG.choice([-1, 1]) * RNG.uniform(0.6, 1.2), n // 2))
    im.save(os.path.join(OUT, 'cracks.png'))
    # puddles: soft blobs, thresholded (the cut-out edge irregular)
    yy, xx = np.mgrid[0:512, 0:512] / 512.0
    f = np.zeros((512, 512))
    for k in range(14):
        cx, cy, r = RNG.uniform(0.2, 0.8), RNG.uniform(0.2, 0.8), RNG.uniform(0.05, 0.18)
        f += np.exp(-(((xx - cx) / r) ** 2 + ((yy - cy) / (r * 0.6)) ** 2))
    f += RNG.normal(0, 0.06, f.shape)
    a = (f > 0.55).astype(np.uint8) * 255
    p = np.zeros((512, 512, 4), np.uint8); p[..., :3] = (18, 18, 20); p[..., 3] = a
    Image.fromarray(p, 'RGBA').save(os.path.join(OUT, 'puddle.png'))
    # a manhole cover: a cast disc with a grid and a rim
    m = Image.new('RGBA', (512, 512), (0, 0, 0, 0)); d = ImageDraw.Draw(m)
    d.ellipse([8, 8, 504, 504], fill=(52, 50, 48, 255)); d.ellipse([40, 40, 472, 472], fill=(38, 37, 36, 255))
    for k in range(-200, 220, 28):
        d.line([(256 + k, 50), (256 + k, 462)], fill=(62, 60, 57, 255), width=8)
        d.line([(50, 256 + k), (462, 256 + k)], fill=(62, 60, 57, 255), width=8)
    d.ellipse([40, 40, 472, 472], outline=(70, 68, 64, 255), width=10)
    m.save(os.path.join(OUT, 'manhole.png'))
    # a utility plate and a tree pit grate (square, slotted)
    for name, slots, base in (('plate', 0, (60, 58, 55)), ('grate', 1, (34, 33, 32))):
        g = Image.new('RGBA', (256, 256), base + (255,)); d = ImageDraw.Draw(g)
        d.rectangle([4, 4, 251, 251], outline=(78, 76, 72, 255), width=8)
        if slots:
            for k in range(24, 236, 16):
                d.rectangle([24, k, 232, k + 7], fill=(6, 6, 6, 255))
            d.ellipse([88, 88, 168, 168], fill=(20, 16, 12, 255))
        else:
            for k in range(20, 240, 12):
                for j in range(20, 240, 12):
                    d.point((k, j), fill=(84, 82, 78, 255))
        g.save(os.path.join(OUT, name + '.png'))
    # stains: dark irregular splotches
    f = np.zeros((512, 512))
    for k in range(10):
        cx, cy, r = RNG.uniform(0.15, 0.85), RNG.uniform(0.15, 0.85), RNG.uniform(0.04, 0.14)
        f += np.exp(-(((xx - cx) / r) ** 2 + ((yy - cy) / r) ** 2))
    f += RNG.normal(0, 0.08, f.shape)
    p = np.zeros((512, 512, 4), np.uint8); p[..., :3] = (22, 20, 18); p[..., 3] = (f > 0.5).astype(np.uint8) * 255
    Image.fromarray(p, 'RGBA').save(os.path.join(OUT, 'stain.png'))
    # worn lane paint: the paint's colour, its alpha eaten away in flecks and lengthwise scuffs
    for name, col in (('paint_yellow_worn', (216, 156, 22)), ('paint_white_worn', (205, 205, 198))):
        n = RNG.uniform(0, 1, (256, 64)) * 0.6 + np.repeat(RNG.uniform(0, 1, (256, 1)), 64, 1) * 0.4
        p = np.zeros((256, 64, 4), np.uint8); p[..., :3] = col; p[..., 3] = (n > 0.32).astype(np.uint8) * 255
        Image.fromarray(p, 'RGBA').save(os.path.join(OUT, name + '.png'))


def main():
    decals()
    prepare_textures(sys.argv[sys.argv.index('--src') + 1] if '--src' in sys.argv else os.path.join(LANE, 'assets', 'download'))
    leaves('leaves')
    # the trees' foliage clumps: the leaf clusters on a dark leafy ground, tiling (with a flat normal and a rough map, as the materials)
    lv = Image.open(os.path.join(OUT, 'leaves.png'))
    fol = Image.new('RGB', (512, 512), (18, 34, 14))
    for k in range(9):
        fol.paste(lv.resize((256, 256)), ((k % 3) * 160 - 40, (k // 3) * 160 - 40), lv.resize((256, 256)))
    fol.save(os.path.join(OUT, 'foliage_albedo.png'))
    Image.new('RGB', (64, 64), (128, 128, 255)).save(os.path.join(OUT, 'foliage_normal.png'))
    Image.new('L', (64, 64), 220).save(os.path.join(OUT, 'foliage_rough.png'))
    for name, col in (('sig_red', (255, 40, 30)), ('sig_green', (40, 255, 140)), ('sig_amber', (90, 60, 10)), ('walk', (255, 255, 255))):
        im = np.zeros((32, 32, 3), np.float32) + np.array(col)
        yy, xx = np.mgrid[0:32, 0:32]
        im *= (np.hypot(xx - 15.5, yy - 15.5) < 14)[..., None] * 1.0 + 0.04
        Image.fromarray(im.clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, name + '.png'))
    lens = np.zeros((64, 64, 3), np.float32) + np.array([255, 178, 96])
    yy, xx = np.mgrid[0:64, 0:64]
    lens *= (0.75 + 0.25 * np.exp(-(((xx - 32) / 20.0) ** 2 + ((yy - 32) / 14.0) ** 2)))[..., None]
    Image.fromarray(lens.clip(0, 255).astype(np.uint8)).save(os.path.join(OUT, 'lamp_lens.png'))
    signs = []
    for i, (text, kind, fnt, col, style) in enumerate(BUSINESSES):
        key = 'sign_%02d' % i
        if style == 'blade':
            s = sign(key, text, fnt, col, 'neon', 1.1, 5.2, vertical=True)
            s['style'] = 'blade'
        else:
            s = sign(key, text, fnt, col, style, 5.6, 1.1)
        s['business'] = kind
        signs.append(s)
    for s in signs:
        s['shop_row'] = SHOP_ROW[tuple(int(round(c * 255)) for c in s['glow'])]
    start_check('start_check')
    src = sys.argv[sys.argv.index('--src') + 1] if '--src' in sys.argv else os.path.join(LANE, 'assets', 'download')
    leaf_fronds('leaf_fronds', src)
    grime(src)
    banner('banner_lantern_hill', 'LANTERN HILL', 'NIGHT MARKET  -  EST. 1998')
    vending('vending_a')
    vending('vending_b')
    window_neon('neon_open', 'OPEN', 'Pacifico-Regular.ttf', RED)
    window_neon('neon_open_late', 'OPEN LATE', 'Righteous-Regular.ttf', CYAN)
    window_neon('neon_hours', '24 HRS', 'Audiowide-Regular.ttf', PINK)
    interiors('rooms', ['lit', 'blinds', 'curtain', 'dark', 'lit', 'dark', 'blinds', 'dark'])
    interiors('shops', ['lit'], shop=True)
    skyline_windows('skyline_windows')
    skyline_facades(None)
    screen('screen_nightfall')
    billboard('billboard_solar')
    json.dump({'signs': signs}, open(os.path.join(OUT, 'signs.json'), 'w'), indent=1)
    # JPEGs of the opaque images (what the GLB embeds: tools/rebuild/build_bake.py takes <name>.jpg beside <name>.png)
    import glob
    for pth in glob.glob(os.path.join(OUT, '*.png')):
        if pth.endswith(('_normal.png', '_rough.png')):
            continue
        im = Image.open(pth)
        if im.mode in ('RGBA', 'LA') and np.asarray(im.split()[-1]).min() < 250:
            continue
        im.convert('RGB').save(pth[:-4] + '.jpg', quality=88, optimize=True)
    print(len(signs), 'signs ->', OUT)


main()
