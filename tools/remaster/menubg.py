#!/usr/bin/env python3
"""tools/remaster/menubg.py -- the menus' glowing blue background redrawn: vector source and renders at 8x, 4:3 and wide.

  tools/remaster/menubg.py trace            the N64 picture -> remaster-art/menubg/vectors.json (the vector source)
  tools/remaster/menubg.py render [--pack PACK_DIR]
                                            vectors.json -> remaster-art/menu/background.png (2560 x 1760 RGBA: the picture of
                                            BACKGROUND_A / _B, its alpha the traces' holes), remaster-art/menu/pieces/
                                            background_sfx.png (the glow texture, 512 x 512), remaster-art/menu/wide/background.png
                                            + .cover (the picture on a 2.4:1 canvas, its traces continued sideways); with --pack
                                            also installs them (menu_hd.py: the strips and the glow into PACK/local/textures, the
                                            wide picture into PACK/local/wide/<first strip key>.png)

What the background is and how the game draws it: remaster-art/menubg/NOTES.md. In short: four mirrored quads of the scrolling
cloud texture BACKGROUND_SFX, and over them the 320 x 220 picture in 35 strips whose transparent texels are the circuit traces.

trace (needs scikit-image and potracer, as font_vectors.py; run once, its output is committed):
  - the traces: the transparent texels' centre lines (skeleton), each path cut into straight lines (Douglas-Peucker, snapped to
    the eight directions within 8 degrees, moved onto the middle of its texels) and circular arcs (the two rings), a width per
    line from its texels (1.1, 1.45 or 2 texels) and a round pad at each end where the texels widen (the square pads);
  - the emblem (every opaque texel that is not the navy ground or the frame): its outline traced as curves (potrace), and its
    colour as level contours: per channel, the outline of the texels above each threshold halfway between two of the channel's
    values (potrace, corners kept at LEVEL_ALPHAMAX);
  - the frame and the navy: their colours.
render (numpy, Pillow, scipy, pycairo): the shapes drawn antialiased with cairo at 8x. The emblem's colour per channel is the sum
  of its level steps, each softened across the distance to its neighbouring contours: where the palette's bands lie a few texels
  apart the steps become a smooth ramp, where many contours meet (an edge, a one-texel groove) the step stays one pixel wide, and
  a part thinner than a texel (a bevel's light bar) keeps its step sharp. Float intermediates, dithered (triangular, 1 LSB) to 8
  bits. The glow: the 64 x 64 texture's band-limited periodic interpolation (FFT zero padding, its top octave rolled off), so it
  tiles as the original.
The wide picture: the same source on a canvas 2.4 times its height (in screen-square pixels: a texel is 0.917 as wide as high,
as the hosts show the 4:3 frame), the frame's top and bottom rows continued and the traces that leave the frame continued, the
sides filled with new traces in the same style (seeded, so the output is the same each time). See the renderers'
"layers" cover (hle_backdrop.c, RHLEBackdrop.swift): the wide picture covers a wider target with the glow behind its holes.
"""
import argparse
import json
import math
import os
import subprocess
import sys

import numpy as np
from PIL import Image
from scipy import ndimage as ndi

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE)
from title_hd import N64_TEXTURES, picture_strips, screen_rows  # noqa: E402

ART = os.path.join(ROOT, 'remaster-art')
VECTORS = os.path.join(ART, 'menubg', 'vectors.json')
MENU = os.path.join(ART, 'menu')
IMAGES = {'BACKGROUND_A': 0, 'BACKGROUND_B': 256}
SFX_KEY = 'CD7A821D1B4104BD'
PW, PH = 320, 220
SCALE = 8
TEXEL_ASPECT = (4.0 / 3.0) * PH / PW      # a texel's width over its height on screen (0.917)
WIDE_ASPECT = 2.4                        # the widest window the wide picture covers (21:9 is 2.33 .. 2.39)
WIDE_HEIGHT = 1680                       # the wide picture's height (px): 2.4 x 1680 = 4032 wide, under 4096
LEVEL_ALPHAMAX = 0.6                     # potrace corner threshold of the colour contours (thin bars keep their corners)
NAVY = (0, 0, 49)
FRAME = (0, 0, 74)


# ---------------------------------------------------------------------------------------------------------------- the N64 picture

def n64_rgba():
    """the picture as the strips hold it, top row first: 220 x 320 RGBA uint8"""
    pic = np.zeros((PH, PW, 4), np.uint8)
    for key, image, y, w, h in picture_strips(IMAGES):
        t = np.asarray(Image.open(os.path.join(N64_TEXTURES, key + '.png')).convert('RGBA'))
        top, bottom = screen_rows(y, h, 1)
        pic[top:bottom, IMAGES[image]:IMAGES[image] + w] = t[::-1]
    return pic


def layers(pic):
    """the masks of the picture's parts on the texel grid: traces (transparent), frame, ground (navy), emblem (the rest)"""
    rgb = pic[..., :3].astype(np.int32)
    traces = pic[..., 3] == 0
    frame = np.zeros(traces.shape, bool)
    frame[0, :] = frame[-1, :] = frame[:, 0] = frame[:, -1] = True
    frame &= ~traces
    navy = (rgb == NAVY).all(-1) & ~traces & ~frame
    lab, n = ndi.label(navy | traces | frame, np.ones((3, 3)))
    sizes = ndi.sum(np.ones_like(lab), lab, range(n + 1))
    ground = (sizes[lab] >= 40) & navy
    emblem = ~(ground | traces | frame)
    return dict(traces=traces, frame=frame, ground=ground, emblem=emblem)


# ---------------------------------------------------------------------------------------------------------------- trace

def skeleton_paths(mask):
    from skimage.morphology import skeletonize
    S = skeletonize(mask)
    N8 = [(-1, -1), (-1, 0), (-1, 1), (0, -1), (0, 1), (1, -1), (1, 0), (1, 1)]
    pts = set(zip(*np.nonzero(S)))

    def nbrs(q):
        return [(q[0] + dy, q[1] + dx) for dy, dx in N8 if (q[0] + dy, q[1] + dx) in pts]
    deg = {q: len(nbrs(q)) for q in pts}
    nodes = {q for q in pts if deg[q] != 2}
    used, paths = set(), []

    def walk(a, b):
        path = [a, b]
        used.add(frozenset((a, b)))
        prev, cur = a, b
        while cur not in nodes:
            nx = [m for m in nbrs(cur) if m != prev and frozenset((cur, m)) not in used]
            if not nx:
                break
            nx.sort(key=lambda m: abs(m[0] - cur[0]) + abs(m[1] - cur[1]))
            used.add(frozenset((cur, nx[0])))
            path.append(nx[0])
            prev, cur = cur, nx[0]
        return path
    for a in sorted(nodes):
        for b in nbrs(a):
            if frozenset((a, b)) not in used:
                paths.append(walk(a, b))
    for q in sorted(pts):
        for b in nbrs(q):
            if frozenset((q, b)) not in used:
                paths.append(walk(q, b))
    return S, paths, deg


def dp_idx(P, tol, lo, hi):
    a, b = P[lo], P[hi]
    d = b - a
    L = math.hypot(*d)
    best, bi = -1.0, lo
    for i in range(lo + 1, hi):
        q = P[i] - a
        dist = abs(d[0] * q[1] - d[1] * q[0]) / L if L > 0 else math.hypot(*q)
        if dist > best:
            best, bi = dist, i
    if best > tol:
        return dp_idx(P, tol, lo, bi)[:-1] + dp_idx(P, tol, bi, hi)
    return [lo, hi]


def circle_fit(xy):
    x, y = xy[:, 0], xy[:, 1]
    A = np.c_[2 * x, 2 * y, np.ones_like(x)]
    (cx, cy, c), *_ = np.linalg.lstsq(A, x * x + y * y, rcond=None)
    r = math.sqrt(max(c + cx * cx + cy * cy, 1e-9))
    return cx, cy, r, float(np.sqrt(((np.hypot(x - cx, y - cy) - r) ** 2).mean()))


def width_class(w_raw):
    return 1.1 if w_raw < 1.3 else 1.45 if w_raw < 1.8 else 2.0


def trace_traces(T):
    """the traces as [{'items': [{'line': [x0, y0, x1, y1], 'w': w} | {'arc': [cx, cy, r, a0, a1], 'w': w}], 'pads': [[x, y, d]]}]"""
    H, W = T.shape
    S, paths, deg = skeleton_paths(T)
    pid = {}
    for k, P in enumerate(paths):
        for q in P:
            pid.setdefault(q, k)
    _, idx = ndi.distance_transform_edt(~S, return_indices=True)
    mask_pts = np.array(np.nonzero(T)).T
    owner = np.array([pid[(idx[0, y, x], idx[1, y, x])] for y, x in mask_pts])
    E2 = ndi.distance_transform_edt(np.kron(T, np.ones((2, 2), bool))) / 2.0
    out = []
    for k, P in enumerate(paths):
        xy = np.array([(x + 0.5, y + 0.5) for y, x in P], float)
        mine = mask_pts[owner == k][:, ::-1] + 0.5
        n = len(xy)
        best = None
        if n >= 20:      # an arc: the longest window of the path on a circle (radius 4 .. 20) spanning over 200 degrees: the rings
            for i0 in range(0, n - 15, 2):
                j0, last = i0 + 12, None
                while j0 <= n:
                    cx, cy, r, res = circle_fit(xy[i0:j0])
                    if res > 0.42 or not (4 < r < 20):
                        break
                    last = (j0, cx, cy, r)
                    j0 += 1
                if last:
                    j0, cx, cy, r = last
                    a = np.unwrap(np.arctan2(xy[i0:j0, 1] - cy, xy[i0:j0, 0] - cx))
                    if abs(a[-1] - a[0]) > math.radians(200) and (best is None or j0 - i0 > best[1] - best[0]):
                        best = (i0, j0, cx, cy, r, float(a[0]), float(a[-1]))
        items = []

        def line_items(lo, hi):
            if hi - lo < 1:
                return
            ids = dp_idx(xy, 0.75, lo, hi)
            for a_, b_ in zip(ids[:-1], ids[1:]):
                items.append(['line', xy[a_].copy(), xy[b_].copy()])
        if best:
            i0, j0, cx, cy, r, a0, a1 = best
            near = mine[np.abs(np.hypot(mine[:, 0] - cx, mine[:, 1] - cy) - r) < 1.5]
            if len(near) > 10:
                r = float(np.hypot(near[:, 0] - cx, near[:, 1] - cy).mean())
            line_items(0, i0)
            items.append(['arc', cx, cy, r, a0, a1])
            line_items(j0 - 1, n - 1)
        else:
            line_items(0, n - 1)
        # each line centred on its texels and snapped to the eight directions
        for it in items:
            if it[0] != 'line':
                continue
            a, b = it[1], it[2]
            d = b - a
            L = math.hypot(*d)
            if L < 1e-6:
                continue
            u = d / L
            th = math.atan2(u[1], u[0])
            snap = round(th / (math.pi / 4)) * math.pi / 4
            if abs(th - snap) < math.radians(8) and L >= 3:
                m = (a + b) / 2
                u = np.array([math.cos(snap), math.sin(snap)])
                a, b = m - u * L / 2, m + u * L / 2
            nrm = np.array([-u[1], u[0]])
            q = mine - a
            t, dn = q @ u, q @ nrm
            sel = (t > 0.5) & (t < L - 0.5) & (np.abs(dn) < 1.6)
            if sel.sum() >= 2:
                off = dn[sel].mean()
                a, b = a + nrm * off, b + nrm * off
            it[1], it[2] = a, b
        # consecutive lines meet at their intersection
        for m in range(len(items) - 1):
            A, B = items[m], items[m + 1]
            if A[0] == 'line' and B[0] == 'line':
                p1, p2, p3, p4 = A[1], A[2], B[1], B[2]
                d1, d2 = p2 - p1, p4 - p3
                den = d1[0] * d2[1] - d1[1] * d2[0]
                if abs(den) > 1e-3:
                    t = ((p3 - p1)[0] * d2[1] - (p3 - p1)[1] * d2[0]) / den
                    X = p1 + t * d1
                    if math.hypot(*(X - p2)) < 2.5:
                        A[2], B[1] = X.copy(), X.copy()
                        continue
                mid = (p2 + p3) / 2
                A[2], B[1] = mid.copy(), mid.copy()
        # widths, per item: the texels nearest it over its length
        def dist_to(it, pts):
            if it[0] == 'line':
                a, b = it[1], it[2]
                d = b - a
                L2 = max(d @ d, 1e-9)
                t = np.clip(((pts - a) @ d) / L2, 0, 1)
                return np.hypot(*(pts - (a + t[:, None] * d)).T)
            _, cx, cy, r, a0, a1 = it
            ang = np.arctan2(pts[:, 1] - cy, pts[:, 0] - cx)
            lo, hi = min(a0, a1), max(a0, a1)
            ang = np.where(ang < lo - 0.3, ang + 2 * math.pi, ang)
            inside = (ang >= lo - 0.3) & (ang <= hi + 0.3)
            return np.where(inside, np.abs(np.hypot(pts[:, 0] - cx, pts[:, 1] - cy) - r), 99)
        if len(mine):
            D = np.stack([dist_to(it, mine) for it in items]) if items else np.zeros((0, len(mine)))
            nearest = D.argmin(0) if len(items) else np.zeros(0, int)
        js = []
        for m, it in enumerate(items):
            if it[0] == 'line':
                L = math.hypot(*(it[2] - it[1]))
            else:
                L = it[3] * abs(it[5] - it[4])
            cnt = int((nearest == m).sum()) if len(mine) else 0
            w_raw = cnt / max(L, 1.0)
            if L < 2.5:
                w_raw = 1.0
            w = width_class(w_raw)
            if it[0] == 'line':
                js.append({'line': [round(float(v), 3) for v in (*it[1], *it[2])], 'w': w})
            else:
                js.append({'arc': [round(float(v), 4) for v in it[1:6]], 'w': w})
        w_path = len(mine) / max(sum(math.hypot(*(it[2] - it[1])) if it[0] == 'line' else it[3] * abs(it[5] - it[4])
                                     for it in items), 1.0)
        pads = []
        for (y, x) in (P[0], P[-1]):
            if deg[(y, x)] != 1:
                continue
            r = float(E2[max(0, 2 * y - 3):2 * y + 5, max(0, 2 * x - 3):2 * x + 5].max())
            if r >= 0.99 and r > min(w_path, 2.0) / 2 + 0.2:
                y0, x0 = max(0, y - 2), max(0, x - 2)
                win = T[y0:y + 3, x0:x + 3]
                ys, xs = np.nonzero(ndi.binary_opening(np.pad(win, 1), np.ones((2, 2)))[1:-1, 1:-1])
                cx, cy = (xs.mean() + x0 + 0.5, ys.mean() + y0 + 0.5) if len(xs) else (x + 0.5, y + 0.5)
                pads.append([round(float(cx), 3), round(float(cy), 3), round(2 * r + 0.5, 2)])
        out.append({'items': js, 'pads': pads})
    return out


def trace_shapes(mask, turdsize=0, alphamax=1.0):
    """potrace curves of a mask on the texel grid: [[start, [['L', x, y] | ['C', x1, y1, x2, y2, x, y], ...]], ...]"""
    import potrace
    bm = potrace.Bitmap(~mask)            # (potracer inverts a bool array: it traces the False texels)
    out = []
    for curve in bm.trace(turdsize=turdsize, turnpolicy=potrace.POTRACE_TURNPOLICY_MINORITY, alphamax=alphamax,
                          opticurve=True, opttolerance=0.2):
        sp = curve.start_point
        segs = []
        for s in curve.segments:
            if s.is_corner:
                segs.append(['L', round(s.c.x, 3), round(s.c.y, 3)])
                segs.append(['L', round(s.end_point.x, 3), round(s.end_point.y, 3)])
            else:
                segs.append(['C', round(s.c1.x, 3), round(s.c1.y, 3), round(s.c2.x, 3), round(s.c2.y, 3),
                             round(s.end_point.x, 3), round(s.end_point.y, 3)])
        out.append([[round(sp.x, 3), round(sp.y, 3)], segs])
    return out


def trace_levels(pic, emblem):
    """the emblem's colour as level contours per channel: {'r'|'g'|'b': [[threshold, value below, value above, curves], ...]},
    the thresholds halfway between the channel's values in the emblem; outside the emblem each texel takes its nearest emblem
    texel's value (so no contour follows the outline, which is drawn on its own)"""
    _, idx = ndi.distance_transform_edt(~emblem, return_indices=True)
    out = {}
    for k, name in enumerate('rgb'):
        v = pic[..., k].astype(np.int32)[idx[0], idx[1]]
        vals = np.unique(v[emblem])
        levels = []
        for lo, hi in zip(vals[:-1], vals[1:]):
            t = (lo + hi) / 2.0
            levels.append([t, int(lo), int(hi), trace_shapes(v > t, 0, LEVEL_ALPHAMAX)])
        out[name] = [int(vals[0])] + levels
    return out


def cmd_trace(a):
    pic = n64_rgba()
    L = layers(pic)
    src = {
        'about': 'tools/remaster/menubg.py trace: the vector source of the menus\' background (BACKGROUND_A/_B), texel units '
                 '(x 0..320, y 0..220 top down); see remaster-art/menubg/NOTES.md',
        'size': [PW, PH], 'navy': NAVY, 'frame': FRAME,
        'traces': trace_traces(L['traces']),
        'emblem': trace_shapes(L['emblem'], 2),
        'levels': trace_levels(pic, L['emblem']),
    }
    os.makedirs(os.path.dirname(VECTORS), exist_ok=True)
    with open(VECTORS, 'w') as f:
        json.dump(src, f, separators=(',', ':'))
    n = sum(len(t['items']) for t in src['traces'])
    print(f'[menubg] {VECTORS}: {len(src["traces"])} trace paths ({n} lines and arcs, '
          f'{sum(len(t["pads"]) for t in src["traces"])} pads), emblem outline {len(src["emblem"])} curves, its colour '
          + ', '.join(f'{c} {len(v)} level contours' for c, v in src['levels'].items()))


# ---------------------------------------------------------------------------------------------------------------- render

class Canvas:
    """an output grid: px = (x_texel - x0) * sx, py = y_texel * sy"""
    def __init__(self, w, h, x0, sx, sy):
        self.w, self.h, self.x0, self.sx, self.sy = w, h, x0, sx, sy

    def texel_coords(self):
        xs = (np.arange(self.w) + 0.5) / self.sx + self.x0
        ys = (np.arange(self.h) + 0.5) / self.sy
        return xs, ys

    def context(self, surf):
        import cairo
        c = cairo.Context(surf)
        c.scale(self.sx, self.sy)
        c.translate(-self.x0, 0)
        return c


def canvas_43():
    return Canvas(PW * SCALE, PH * SCALE, 0.0, float(SCALE), float(SCALE))


def canvas_wide():
    h = WIDE_HEIGHT
    sy = h / PH
    sx = sy * TEXEL_ASPECT
    w = int(round(WIDE_ASPECT * h))
    w += w % 2
    x0 = PW / 2 - (w / 2) / sx
    return Canvas(w, h, x0, sx, sy)


def mask_of(cv, draw):
    """an antialiased coverage mask (float 0..1) of what draw(ctx) fills / strokes on the canvas"""
    import cairo
    surf = cairo.ImageSurface(cairo.FORMAT_A8, cv.w, cv.h)
    c = cv.context(surf)
    draw(c)
    surf.flush()
    a = np.ndarray((cv.h, cv.w), np.uint8, surf.get_data(), strides=(surf.get_stride(), 1))
    return a.astype(np.float32) / 255.0


def shapes_path(c, curves):
    import cairo
    c.set_fill_rule(cairo.FILL_RULE_EVEN_ODD)
    for start, segs in curves:
        c.move_to(*start)
        for s in segs:
            if s[0] == 'L':
                c.line_to(s[1], s[2])
            else:
                c.curve_to(*s[1:])
        c.close_path()


def traces_draw(c, traces):
    import cairo
    c.set_line_cap(cairo.LINE_CAP_ROUND)
    c.set_line_join(cairo.LINE_JOIN_ROUND)
    for t in traces:
        for it in t['items']:
            c.set_line_width(it['w'])
            if 'line' in it:
                x0, y0, x1, y1 = it['line']
                c.move_to(x0, y0)
                c.line_to(x1, y1)
            else:
                cx, cy, r, a0, a1 = it['arc']
                (c.arc if a1 >= a0 else c.arc_negative)(cx, cy, r, a0, a1)
            c.stroke()
        for x, y, d in t['pads']:
            c.arc(x, y, d / 2, 0, 2 * math.pi)
            c.fill()


def emblem_colour(cv, levels, dmax=6.0, thin_max=1.1):
    """the emblem's colour at the canvas from its level contours, per channel: each contour a step from the value below it to
    the value above it, softened over the distance to the neighbouring contours (the palette's bands become smooth ramps, a
    step where many contours meet (an edge, a groove) stays one pixel wide), at most dmax texels"""
    from scipy.ndimage import distance_transform_edt as edt
    px = 1.0 / math.sqrt(cv.sx * cv.sy)                  # one output pixel in texels
    out = np.zeros((cv.h, cv.w, 3), np.float32)
    for k, name in enumerate('rgb'):
        base, steps = levels[name][0], levels[name][1:]
        if not steps:
            out[..., k] = base
            continue
        sd, thin = [], []
        for t, lo, hi, curves in steps:
            m = mask_of(cv, lambda c: (shapes_path(c, curves), c.fill())) > 0.5
            din = edt(m)
            d = (din - edt(~m)) * px                       # signed distance to the contour, texels (inside positive)
            sd.append(d.astype(np.float32))
            # a part thinner than thin_max texels (a bevel's light bar, a speck) keeps its step sharp: it is a shape, not a band
            lab, n = ndi.label(m)
            if n:
                widest = ndi.maximum(din, lab, np.arange(1, n + 1)) * px
                small = np.zeros(n + 1, bool)
                small[1:] = widest < thin_max
                near = small[lab] | (ndi.grey_dilation(np.where(small[lab], 1, 0).astype(np.uint8),
                                                         size=(int(2 * cv.sy) | 1, int(2 * cv.sx) | 1)) > 0)
            else:
                near = np.zeros(m.shape, bool)
            thin.append(near)
        acc = np.full((cv.h, cv.w), float(base), np.float32)
        for j, (t, lo, hi, _) in enumerate(steps):
            below = sd[j - 1] - sd[j] if j > 0 else np.full_like(sd[j], dmax)
            above = sd[j] - sd[j + 1] if j + 1 < len(sd) else np.full_like(sd[j], dmax)
            w = np.clip(np.minimum(below, above), px, dmax)
            w = np.where(thin[j], px, w)
            acc += (hi - lo) * np.clip(0.5 + sd[j] / w, 0, 1)
        out[..., k] = acc
    return out


def dither8(x, seed):
    rng = np.random.default_rng(seed)
    n = rng.random(x.shape, np.float32) - rng.random(x.shape, np.float32)
    return np.clip(np.round(x + n), 0, 255).astype(np.uint8)


def compose(cv, src, traces, frame_sides):
    """the picture on canvas cv: float RGB 0..255 and the traces' coverage"""
    import cairo
    rgb = np.empty((cv.h, cv.w, 3), np.float32)
    rgb[:] = NAVY
    m_emb = mask_of(cv, lambda c: (shapes_path(c, src['emblem']), c.fill()))
    rgb += (emblem_colour(cv, src['levels']) - rgb) * m_emb[..., None]

    def frame(c):
        c.set_fill_rule(cairo.FILL_RULE_WINDING)
        x0, x1 = (0, PW) if frame_sides else (cv.x0 - 1, cv.x0 + cv.w / cv.sx + 1)
        c.rectangle(x0, 0, x1 - x0, 1)
        c.rectangle(x0, PH - 1, x1 - x0, 1)
        if frame_sides:
            c.rectangle(0, 0, 1, PH)
            c.rectangle(PW - 1, 0, 1, PH)
        c.fill()
    m_fr = mask_of(cv, frame)
    rgb += (np.array(FRAME, np.float32) - rgb) * m_fr[..., None]
    m_tr = mask_of(cv, lambda c: traces_draw(c, traces))
    return rgb, m_tr


def sfx_redraw(scale=SCALE):
    """the glow texture at scale: its band-limited periodic interpolation (the top octave rolled off), RGB float"""
    t = np.asarray(Image.open(os.path.join(N64_TEXTURES, SFX_KEY + '.png')).convert('RGB'), np.float64)
    n = t.shape[0]
    N = n * scale
    f = np.fft.fftfreq(n) * n
    r = np.hypot(*np.meshgrid(f, f, indexing='ij'))
    win = np.where(r <= n / 4, 1.0, np.where(r >= n / 2, 0.0, 0.5 + 0.5 * np.cos(math.pi * (r - n / 4) / (n / 4))))
    out = np.empty((N, N, 3))
    for k in range(3):
        F = np.fft.fft2(t[..., k]) * win
        Fs = np.fft.fftshift(F)
        P = np.zeros((N, N), complex)
        o = (N - n) // 2
        P[o:o + n, o:o + n] = Fs
        out[..., k] = np.real(np.fft.ifft2(np.fft.ifftshift(P))) * (N / n) ** 2
    # texel centres: the interpolant samples the texel at (i + 0.5) / n; the output pixel j at (j + 0.5) / N
    shift = 0.5 / n - 0.5 / N
    out = ndi.shift(out, (shift * N, shift * N, 0), order=3, mode='wrap')
    return np.clip(out, 0, 255).astype(np.float32)


# ---- the wide picture's new traces

def side_traces(src, cv, seed=2049):
    """new traces for the wide picture's sides, in the original's style: horizontal runs with 45-degree doglegs, pads at the
    ends, the odd ring; the traces that leave the frame continued. Seeded: the same each time."""
    rng = np.random.default_rng(seed)
    x_lo, x_hi = cv.x0, cv.x0 + cv.w / cv.sx
    gx0 = math.floor(x_lo) - 4                                  # occupancy grid: one cell per texel
    gw = int(math.ceil(x_hi - gx0)) + 8
    occ = np.zeros((PH, gw), bool)

    def mark(pts, w, clear):
        for (xa, ya), (xb, yb) in zip(pts[:-1], pts[1:]):
            L = max(math.hypot(xb - xa, yb - ya), 1e-6)
            for t in np.linspace(0, 1, int(L * 3) + 2):
                x, y = xa + (xb - xa) * t, ya + (yb - ya) * t
                r = w / 2 + clear
                y0, y1 = int(max(0, y - r)), int(min(PH - 1, y + r))
                xa_, xb_ = int(x - r - gx0), int(x + r - gx0)
                occ[y0:y1 + 1, max(0, xa_):max(0, xb_ + 1)] = True

    def free(pts, w, clear):
        for (xa, ya), (xb, yb) in zip(pts[:-1], pts[1:]):
            L = max(math.hypot(xb - xa, yb - ya), 1e-6)
            for t in np.linspace(0, 1, int(L * 3) + 2):
                x, y = xa + (xb - xa) * t, ya + (yb - ya) * t
                r = w / 2 + clear
                if y - r < 2 or y + r > PH - 2:
                    return False
                y0, y1 = int(y - r), int(y + r)
                xa_, xb_ = int(x - r - gx0), int(x + r - gx0)
                if xa_ < 0 or xb_ >= gw or occ[y0:y1 + 1, xa_:xb_ + 1].any():
                    return False
        return True

    # the original's traces occupy their place (inside the frame they are drawn as they are)
    for t in src['traces']:
        for it in t['items']:
            if 'line' in it:
                x0, y0, x1, y1 = it['line']
                mark([(x0, y0), (x1, y1)], it['w'], 2.0)
            else:
                cx, cy, r, a0, a1 = it['arc']
                ang = np.linspace(a0, a1, 24)
                mark(list(zip(cx + r * np.cos(ang), cy + r * np.sin(ang))), it['w'], 2.0)
    # the frame's inside is the original's
    occ[:, max(0, int(-gx0)):min(gw, int(PW - gx0) + 1)] = True
    out = []

    def add(pts, w, pad_start, pad_end, ring=None):
        items = [{'line': [round(a[0], 3), round(a[1], 3), round(b[0], 3), round(b[1], 3)], 'w': w}
                 for a, b in zip(pts[:-1], pts[1:])]
        pads = []
        if pad_start:
            pads.append([round(pts[0][0], 3), round(pts[0][1], 3), pad_start])
        if ring:
            items.append({'arc': ring, 'w': w})
        elif pad_end:
            pads.append([round(pts[-1][0], 3), round(pts[-1][1], 3), pad_end])
        out.append({'items': items, 'pads': pads})

    # continue the traces that leave the frame through its left or right edge
    for t in src['traces']:
        for it in t['items']:
            if 'line' not in it:
                continue
            x0, y0, x1, y1 = it['line']
            for (xa, ya), (xb, yb) in (((x0, y0), (x1, y1)), ((x1, y1), (x0, y0))):
                if xb <= 2.5 or xb >= PW - 2.5:
                    side = -1 if xb <= 2.5 else 1
                    d = np.array([xb - xa, yb - ya])
                    th = round(math.atan2(d[1], d[0]) / (math.pi / 4)) * (math.pi / 4)   # on in the nearest of the 8 directions
                    d = np.array([math.cos(th), math.sin(th)])
                    if d[0] * side <= 0.3:
                        continue
                    edge = 0.0 if side < 0 else float(PW)
                    start = (xb, yb)
                    for tries in range(40):
                        L1 = rng.uniform(14, 40)
                        p1 = (start[0] + d[0] * L1, start[1] + d[1] * L1)
                        if abs(d[1]) > 0.1:       # a diagonal: turn level
                            L2 = rng.uniform(10, 45)
                            pts = [start, p1, (p1[0] + side * L2, p1[1])]
                        else:
                            dy = rng.choice([-1, 1]) * rng.uniform(4, 14)
                            p2 = (p1[0] + side * abs(dy), p1[1] + dy)
                            pts = [start, p1, p2, (p2[0] + side * rng.uniform(8, 30), p2[1])]
                        probe = [(edge + side * 4.5, pts[0][1])] + pts[1:]   # (clear of its own trace, marked with the original)
                        if free(probe, it['w'], 1.5):
                            mark(pts, it['w'], 2.0)
                            add([(edge - side * 0.5, start[1] - d[1] / max(abs(d[0]), 1e-6) * (start[0] - edge + side * 0.5))]
                                + pts, it['w'], 0, 2.5)
                            break

    # density: the original's trace coverage in its outer bands (x < 100, x > 220)
    pic = n64_rgba()
    tr = pic[..., 3] == 0
    target = 0.8 * (tr[:, :100].mean() + tr[:, 220:].mean()) / 2
    widths = [1.1] * 7 + [1.45] * 2 + [2.0] * 2

    def coverage():
        return out_area[0] / max(side_area, 1)
    side_area = (x_hi - x_lo - PW) * PH
    out_area = [0.0]
    rings = {'left': 0, 'right': 0}
    attempts = 0
    while coverage() < target and attempts < 6000:
        attempts += 1
        side = rng.choice([-1, 1])
        lo, hi = (x_lo, -2.0) if side < 0 else (PW + 2.0, x_hi)
        if hi - lo < 6:
            continue
        x = rng.uniform(lo, hi)
        y = rng.uniform(5, PH - 5)
        w = float(rng.choice(widths))
        hd = rng.choice([-1, 1])                                 # heading of the first run
        kind = rng.random()
        pts = [(x, y)]
        if kind < 0.40:                                          # run, dogleg, run
            L1 = rng.uniform(15, 60)
            p1 = (x + hd * L1, y)
            dy = rng.choice([-1, 1]) * rng.uniform(5, 24)
            p2 = (p1[0] + hd * abs(dy), p1[1] + dy)
            pts += [p1, p2, (p2[0] + hd * rng.uniform(10, 50), p2[1])]
        elif kind < 0.70:                                        # a long diagonal, then a run
            dy = rng.choice([-1, 1]) * rng.uniform(12, 40)
            p1 = (x + hd * abs(dy), y + dy)
            pts += [p1, (p1[0] + hd * rng.uniform(12, 55), p1[1])]
        elif kind < 0.85:                                        # vertical, dogleg, run
            vd = rng.choice([-1, 1])
            L1 = rng.uniform(10, 45)
            p1 = (x, y + vd * L1)
            dx = hd * rng.uniform(5, 18)
            p2 = (p1[0] + dx, p1[1] + vd * abs(dx))
            pts += [p1, p2, (p2[0] + hd * rng.uniform(10, 45), p2[1])]
        elif kind < 0.95:                                        # run, dogleg, run, dogleg back, run
            L1 = rng.uniform(10, 35)
            dy = rng.choice([-1, 1]) * rng.uniform(5, 14)
            p1 = (x + hd * L1, y)
            p2 = (p1[0] + hd * abs(dy), p1[1] + dy)
            p3 = (p2[0] + hd * rng.uniform(10, 35), p2[1])
            p4 = (p3[0] + hd * abs(dy), p3[1] - dy)
            pts += [p1, p2, p3, p4, (p4[0] + hd * rng.uniform(8, 30), p4[1])]
        else:                                                    # a straight run
            pts += [(x + hd * rng.uniform(25, 80), y)]
        ring = None
        key = 'left' if side < 0 else 'right'
        if rings[key] < 1 and rng.random() < 0.15 and abs(pts[-1][1] - pts[-2][1]) < 1e-6:
            r = rng.uniform(5.5, 7.0)
            ex, ey = pts[-1]
            dirx = 1 if pts[-1][0] > pts[-2][0] else -1
            cx, cy = ex + dirx * r, ey
            a_in = math.pi if dirx > 0 else 0.0
            ring = [round(cx, 3), round(cy, 3), round(r, 3), round(a_in, 4), round(a_in + 2 * math.pi * 0.86 * dirx, 4)]
            ring_pts = [(cx + (r + 1) * math.cos(a), cy + (r + 1) * math.sin(a)) for a in np.linspace(0, 2 * math.pi, 16)]
        if all(lo - 30 < p[0] < hi + 30 for p in pts) and free(pts, w, 3.0) and (ring is None or free(ring_pts, w, 1.5)):
            mark(pts, w, 3.0)
            if ring:
                mark(ring_pts, w, 1.5)
                rings[key] += 1
            pad = 2.5 if w < 1.5 else 3.5
            add(pts, w, pad if rng.random() < 0.8 else 0, pad, ring)
            L = sum(math.hypot(b[0] - a[0], b[1] - a[1]) for a, b in zip(pts[:-1], pts[1:]))
            out_area[0] += L * w + (2 * math.pi * ring[2] * w if ring else 0) + 2 * pad * pad * 0.785
    return out


def write_rgba(path, rgb, alpha, seed):
    a = np.clip(np.round(alpha * 255), 0, 255).astype(np.uint8)
    img = np.dstack([dither8(rgb, seed), a])
    os.makedirs(os.path.dirname(path), exist_ok=True)
    Image.fromarray(img, 'RGBA').save(path, compress_level=9)


def cmd_render(a):
    src = json.load(open(VECTORS))
    # 4:3, the strips' picture
    cv = canvas_43()
    rgb, m_tr = compose(cv, src, src['traces'], True)
    bg = os.path.join(MENU, 'background.png')
    write_rgba(bg, rgb, 1.0 - m_tr, 1)
    print(f'[menubg] {bg} {cv.w}x{cv.h}')
    # the glow
    sfx = sfx_redraw()
    sp = os.path.join(MENU, 'pieces', 'background_sfx.png')
    os.makedirs(os.path.dirname(sp), exist_ok=True)
    Image.fromarray(dither8(sfx, 2), 'RGB').save(sp, compress_level=9)
    print(f'[menubg] {sp} {sfx.shape[1]}x{sfx.shape[0]}')
    # wide
    cw = canvas_wide()
    extra = side_traces(src, cw)
    rgb, m_tr = compose(cw, src, src['traces'] + extra, False)
    wp = os.path.join(MENU, 'wide', 'background.png')
    write_rgba(wp, rgb, 1.0 - m_tr, 3)
    px0 = (0 - cw.x0) * cw.sx
    with open(os.path.join(MENU, 'wide', 'background.cover'), 'w') as f:
        f.write(f'picture {px0:.3f} 0 {PW * cw.sx:.3f} {cw.h} rows 1 look 0 layers 1\n')
    with open(os.path.join(ART, 'menubg', 'side_traces.json'), 'w') as f:
        json.dump(extra, f, separators=(',', ':'))
    print(f'[menubg] {wp} {cw.w}x{cw.h}: the picture at x {px0:.1f} .. {px0 + PW * cw.sx:.1f}, {len(extra)} new traces')
    if a.pack:
        install(a.pack)


def install(pack):
    subprocess.run([sys.executable, os.path.join(HERE, 'menu_hd.py'), '--out', pack, '--background',
                    os.path.join(MENU, 'background.png'), '--pieces', os.path.join(MENU, 'pieces'), '--own-palette-only',
                    '--wide', os.path.join(MENU, 'wide', 'background.png')], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('trace', help='the N64 picture -> remaster-art/menubg/vectors.json')
    r = sub.add_parser('render', help='vectors.json -> remaster-art/menu/ (and a pack with --pack)')
    r.add_argument('--pack', help='also install into this pack folder (menu_hd.py)')
    a = ap.parse_args()
    {'trace': cmd_trace, 'render': cmd_render}[a.cmd](a)


if __name__ == '__main__':
    main()
