"""tools/rebuild/oneframe_facade.py -- a building face remastered from the original's facade at that spot (for oneframe.py).

The original's facade texture is read for its structure and colours only, never put in a material:
  - the wall colour (its commonest colour), the windows (texels clearly brighter than the wall, or bluer: connected groups, each
    a rectangle, lit if bright, with its colour), the ledges and bands (rows across most of the tile that differ from the wall);
  - laid on each face of the piece exactly as the game lays the texture (the face's uv, the texture repeated, mirrored every
    other tile as the game draws it), so the storeys, the bay rhythm and the window grid are the original's.
Rebuilt with real depth: the wall with the windows cut out of it; each window recessed 0.22 m with its reveals, the glass, a
frame and mullions where wide or tall, a sill; the ledges and a cornice standing out of the wall. The wall in a CC0 Poly Haven
material tinted to the original's colour; the glass dark or lit in the original's window colours.
"""
import math
import random

import bmesh
import bpy
import numpy as np
from mathutils import Vector

DEPTH = 0.22      # window recess, m
PROJ = 0.28       # the most anything stands out of the wall (bays, cornices, ledges); each face is set back by it, so that nothing
                  # stands in front of the original's wall plane (where the game's own wall is: tools/parity's keep-out and edges)
FRAME = 0.06      # frame width, m
LEDGE_OUT = 0.12  # ledges stand out of the wall, m


# ------------------------------------------------------------------ reading the original's facade (structure and colour only)
def spec(tex):
    """tex: (h, w, 4) float texels. -> {'wall': rgb, 'windows': [(x0, y0, x1, y1, lit, rgb)], 'bands': [(y0, y1, rgb)],
    'w', 'h'} (texel rows from the top)"""
    h, w = tex.shape[:2]
    rgb = tex[..., :3]
    lum = rgb @ np.array([0.3, 0.59, 0.11])
    # the wall: the commonest colour (a coarse histogram), its mean
    q = np.clip((rgb * 6).astype(int), 0, 5)
    code = q[..., 0] * 36 + q[..., 1] * 6 + q[..., 2]
    common = np.bincount(code.ravel()).argmax()
    wall = rgb[code == common].mean(0)
    wl = float(wall @ np.array([0.3, 0.59, 0.11]))
    blue = rgb[..., 2] - rgb[..., 0]
    win = (lum > wl + max(0.09, wl * 0.45)) | ((blue > (wall[2] - wall[0]) + 0.12) & (lum > wl + 0.03))
    # the bands: rows that are mostly not window and differ from the wall across the tile
    bands = []
    rowd = np.array([np.abs(rgb[r][~win[r]] - wall).mean() if (~win[r]).sum() > 0.75 * w else 0 for r in range(h)])
    r = 0
    while r < h:
        if rowd[r] > 0.07:
            r1 = r
            while r1 + 1 < h and rowd[r1 + 1] > 0.07:
                r1 += 1
            if r1 - r + 1 <= max(2, h // 8):
                bands.append((r, r1 + 1, rgb[r:r1 + 1][~win[r:r1 + 1]].mean(0)))
            r = r1 + 1
        else:
            r += 1
    # the windows: connected groups of window texels, each its bounding rectangle
    seen = np.zeros_like(win)
    windows = []
    for y in range(h):
        for x in range(w):
            if win[y, x] and not seen[y, x]:
                st, pts = [(y, x)], []
                seen[y, x] = True
                while st:
                    cy, cx = st.pop()
                    pts.append((cy, cx))
                    for ny, nx in ((cy + 1, cx), (cy - 1, cx), (cy, cx + 1), (cy, cx - 1)):
                        if 0 <= ny < h and 0 <= nx < w and win[ny, nx] and not seen[ny, nx]:
                            seen[ny, nx] = True
                            st.append((ny, nx))
                if len(pts) < 2:
                    continue
                ys, xs = [p[0] for p in pts], [p[1] for p in pts]
                x0, x1, y0, y1 = min(xs), max(xs) + 1, min(ys), max(ys) + 1
                c = rgb[y0:y1, x0:x1].reshape(-1, 3)
                m = win[y0:y1, x0:x1].ravel()
                col = c[m].mean(0)
                lit = float(col @ np.array([0.3, 0.59, 0.11])) > max(0.42, wl + 0.25)
                windows.append((x0, y0, x1, y1, lit, col))
    return {'wall': wall, 'windows': windows, 'bands': bands, 'w': w, 'h': h}


# ------------------------------------------------------------------ geometry
def clip(poly, rect):
    """Sutherland-Hodgman: the convex polygon poly (uv points) clipped to the rectangle (u0, v0, u1, v1)"""
    u0, v0, u1, v1 = rect
    out = poly
    for axis, val, keep_ge in ((0, u0, True), (0, u1, False), (1, v0, True), (1, v1, False)):
        inp, out = out, []
        if not inp:
            break
        for i in range(len(inp)):
            a, b = inp[i - 1], inp[i]
            ina = (a[axis] >= val) if keep_ge else (a[axis] <= val)
            inb = (b[axis] >= val) if keep_ge else (b[axis] <= val)
            if inb:
                if not ina:
                    t = (val - a[axis]) / (b[axis] - a[axis])
                    out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
                out.append(b)
            elif ina:
                t = (val - a[axis]) / (b[axis] - a[axis])
                out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
    return out


def convex_hull(pts):
    pts = sorted(set((round(p[0], 6), round(p[1], 6)) for p in pts))
    if len(pts) < 3:
        return pts
    cross = lambda o, a, b: (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lo, hi = [], []
    for p in pts:
        while len(lo) >= 2 and cross(lo[-2], lo[-1], p) <= 0:
            lo.pop()
        lo.append(p)
    for p in reversed(pts):
        while len(hi) >= 2 and cross(hi[-2], hi[-1], p) <= 0:
            hi.pop()
        hi.append(p)
    return lo[:-1] + hi[:-1]


def inside(poly, p, eps=1e-4):
    n = len(poly)
    s = None
    for i in range(n):
        a, b = poly[i], poly[(i + 1) % n]
        c = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])
        if abs(c) < eps:
            continue
        if s is None:
            s = c > 0
        elif (c > 0) != s:
            return False
    return True


def face_groups(ob):
    """the piece's triangles grouped by plane and uv mapping: [(world points, uv points, affine (O, T, B), normal)]"""
    me = ob.data
    mw = ob.matrix_world
    ul = me.uv_layers[0].data
    groups = []
    for p in me.polygons:
        li = list(p.loop_indices)
        P = [mw @ me.vertices[me.loops[i].vertex_index].co for i in li]
        U = [Vector(ul[i].uv) for i in li]
        e1, e2, d1, d2 = P[1] - P[0], P[2] - P[0], U[1] - U[0], U[2] - U[0]
        det = d1.x * d2.y - d1.y * d2.x
        if abs(det) < 1e-9:
            continue
        T, B = (e1 * d2.y - e2 * d1.y) / det, (e2 * d1.x - e1 * d2.x) / det
        O = P[0] - T * U[0].x - B * U[0].y
        n = e1.cross(e2)
        if n.length < 1e-9:
            continue
        n.normalize()
        for g in groups:
            if (g['T'] - T).length < 1e-3 and (g['B'] - B).length < 1e-3 and (g['O'] - O).length < 1e-2:
                g['uv'] += [tuple(u) for u in U]
                break
        else:
            groups.append({'O': O, 'T': T, 'B': B, 'n': n, 'uv': [tuple(u) for u in U]})
    return groups


class Mesh:
    def __init__(self):
        self.v, self.f, self.m, self.uv = [], [], [], []

    def poly(self, pts, mi, uv=None):
        """a face; uv: its corners' texture coordinates (the wall: the original's own uv; a window's glass: 0..1 across it)"""
        k = len(self.v)
        self.v += [tuple(p) for p in pts]
        self.f.append(tuple(range(k, k + len(pts))))
        self.m.append(mi)
        self.uv.append(list(uv) if uv is not None else None)

    def to_mesh(self, name, mats):
        me = bpy.data.meshes.new(name)
        me.from_pydata(self.v, [], self.f)
        for m in mats:
            me.materials.append(m)
        ul = me.uv_layers.new(name='UVMap')
        for poly, mi, uv in zip(me.polygons, self.m, self.uv):
            poly.material_index = mi
            if uv is not None:
                for li, q in zip(poly.loop_indices, uv):
                    ul.data[li].uv = q
        me.validate()
        me.update()
        return me

    def box(self, c, ax, ay, az, sx, sy, sz, mi):
        """an oriented box: centre c, unit axes, full sizes"""
        X, Y, Z = ax * (sx / 2), ay * (sy / 2), az * (sz / 2)
        p = lambda a, b, d: c + X * a + Y * b + Z * d
        for q in ([(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)], [(1, 1, -1), (-1, 1, -1), (-1, 1, 1), (1, 1, 1)],
                  [(-1, 1, -1), (-1, -1, -1), (-1, -1, 1), (-1, 1, 1)], [(1, -1, -1), (1, 1, -1), (1, 1, 1), (1, -1, 1)],
                  [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)], [(-1, 1, -1), (1, 1, -1), (1, -1, -1), (-1, -1, -1)]):
            self.poly([p(*t) for t in q], mi)


def street_sides(ob):
    """per face of a piece, test points on either side of it (Blender), for the caller to ask the game which side has drivable ground:
    [(points on the +normal side, points on the -normal side, the face's normal)] in face_groups order"""
    out = []
    for g in face_groups(ob):
        hull = convex_hull(g['uv'])
        if len(hull) < 3:
            out.append(None)
            continue
        O, T, B, n = g['O'], g['T'], g['B'], g['n']
        pts = [O + T * u + B * v for u, v in hull]
        c = sum(pts, Vector()) / len(pts)
        foot = min(p.z for p in pts)
        h = Vector((n.x, n.y, 0))
        if h.length < 1e-6:
            out.append(None)
            continue
        h.normalize()
        # along the face (its middle and towards each end), 0.6, 1.5 and 3 m out, at its foot and 1 m and 2 m up: either side's set
        ends = sorted(pts, key=lambda p: (p - c).dot(Vector((-h.y, h.x, 0))))
        along = [c, c.lerp(ends[0], 0.8), c.lerp(ends[-1], 0.8)]
        probe = lambda sgn: [Vector((q.x, q.y, foot + up)) + h * (sgn * d) for q in along for d in (0.6, 1.5, 3.0) for up in (0.0, 1.0, 2.0)]
        out.append((probe(1), probe(-1), n.copy()))
    return out


def street_side(street, gi, n):
    """the face's outward normal: toward the side where the game has drivable ground at its foot (street: per face (+n drivable,
    -n drivable, the face's own normal) from the caller); where both or neither side has it, the camera's side as before"""
    if not street or gi >= len(street) or street[gi] is None:
        return n
    plus, minus, n0 = street[gi]
    if plus == minus:
        return n
    out = n0 if plus else -n0
    return out


def both_sides(street, gi):
    """the game's course on both sides of the face (the cars drive behind the original's facade line too)"""
    return bool(street and gi < len(street) and street[gi] is not None and street[gi][0] and street[gi][1])


def set_back(M, spans):
    """each face's new geometry moved PROJ back along its outward normal: its bays' fronts and cornices end at the original's plane. A
    face with the game's course on both sides keeps all of it in the original's plane (its windows and bands drawn, no depth): any depth
    either way would stand in the cars' way"""
    for k, (v0, n, at, flat) in enumerate(spans):
        v1 = spans[k + 1][0] if k + 1 < len(spans) else len(M.v)
        if abs(n.z) > 0.5:   # (a roof, a canopy, a step: not a wall; it stays where the original's is)
            continue
        for i in range(v0, v1):
            v = Vector(M.v[i])
            M.v[i] = tuple(v - n * (v - at).dot(n)) if flat else tuple(v - n * PROJ)


def shopfronts(hull, world, T, B, umin, umax, vmin, vmax, rnd):
    """the street storey of a face whose uv runs up the wall (B near vertical) and that is a storey wide or more: shop bays 2.4-3.2 m
    wide between 0.45 m piers, 0.5 m stall riser to 3.3 m, a door in every third bay, a fascia 3.4-4.0 m over them all; in uv
    [(u0, v0, u1, v1, 'shop'|'door'|'fascia')], only where the bay lies inside the face"""
    tv, tu = B.length, T.length
    if tv < 1e-6 or tu < 1e-6 or abs(B.normalized().z) < 0.9 or (vmax - vmin) * tv < 7.0 or (umax - umin) * tu < 3.0:
        return []
    up = 1 if B.z > 0 else -1
    # the face's foot can slope (a street on a hill): the storey from its highest foot point
    foot = max(p[1] for p in hull if abs(p[1] - (vmin if up > 0 else vmax)) * tv < 4.0) if up > 0 else min(p[1] for p in hull if abs(p[1] - vmax) * tv < 4.0)
    va = lambda m: foot + up * m / tv
    out = []
    span = (umax - umin) * tu
    nb = max(1, int(round((span - 0.45) / 3.2)))
    bw = (span - 0.45 * (nb + 1)) / nb
    if bw < 1.6:
        return []
    for k in range(nb):
        a = umin + (0.45 + k * (bw + 0.45)) / tu
        b = a + bw / tu
        kind = 'door' if k % 3 == 1 else 'shop'
        v0, v1 = sorted((va(0.15 if kind == 'door' else 0.55), va(3.3)))
        if all(inside(hull, p) for p in ((a, v0), (b, v0), (b, v1), (a, v1))):
            if kind == 'door':
                c_ = (a + b) / 2
                a, b = c_ - 0.65 / tu, c_ + 0.65 / tu
            out.append((a, v0, b, v1, kind))
    if out:
        f0, f1 = sorted((va(3.4), va(4.0)))
        out.append((umin + 0.1 / tu, f0, umax - 0.1 / tu, f1, 'fascia'))
    return out


def build(name, ob, sp, eye, mats, seed=0, mirror=True, street=None, shopfront=True):
    """the new face(s) for the piece ob from its facade spec sp: one mesh, material slots per mats (wall, glass, lit_a, lit_b,
    lit_c, frame, ledge)"""
    W, H = sp['w'], sp['h']
    rnd = random.Random(seed)
    M = Mesh()
    WALL, GLASS, LIT0, FRAMEM, LEDGE = 0, 1, 2, 5, 6
    spans = []   # (first vertex, outward normal) per face: each face set back after (set_back)
    for gi, g in enumerate(face_groups(ob)):
        v_start = len(M.v)
        O, T, B, n = g['O'], g['T'], g['B'], g['n']
        hull = convex_hull(g['uv'])
        if len(hull) < 3:
            continue
        c_uv = (sum(p[0] for p in hull) / len(hull), sum(p[1] for p in hull) / len(hull))
        world = lambda u, v: O + T * u + B * v
        cw = world(*c_uv)
        if n.dot(eye - cw) < 0:
            n = -n                                   # out: toward the street (the camera's side)
        n = street_side(street, gi, n)
        spans.append((v_start, n.copy(), cw.copy(), both_sides(street, gi)))
        umin, umax = min(p[0] for p in hull), max(p[0] for p in hull)
        vmin, vmax = min(p[1] for p in hull), max(p[1] for p in hull)
        # the windows in this face's uv: the texture's rectangles in every tile (mirrored every other tile across), joined
        # where two meet across a tile edge
        rects = []
        for i in range(math.floor(umin) - 1, math.ceil(umax) + 1):
            for j in range(math.floor(vmin) - 1, math.ceil(vmax) + 1):
                mx = mirror and (i % 2 == 1)
                my = mirror and (j % 2 == 1)
                for (x0, y0, x1, y1, lit, col) in sp['windows']:
                    if mx:
                        x0, x1 = W - x1, W - x0
                    # texel rows from the top; the base's v = 1 - row / H (mirrored tiles: v = row / H)
                    if my:
                        va, vb = y0 / H, y1 / H
                    else:
                        va, vb = 1 - y1 / H, 1 - y0 / H
                    rects.append([i + x0 / W, j + va, i + x1 / W, j + vb, lit, col])
        # (rows of rectangles: sorted along u, neighbours that touch joined)
        rows = {}
        for r in rects:
            rows.setdefault((round(r[1], 6), round(r[3], 6)), []).append(r)
        rects = []
        for row in rows.values():
            row.sort(key=lambda r: r[0])
            cur = row[0]
            for r in row[1:]:
                if r[0] <= cur[2] + 1e-6:
                    cur[2] = max(cur[2], r[2])
                else:
                    rects.append(cur)
                    cur = r
            rects.append(cur)
        # only the tiles that touch the face
        rects = [r for r in rects if r[2] > umin and r[0] < umax and r[3] > vmin and r[1] < vmax]
        inner = [r for r in rects if all(inside(hull, p) for p in ((r[0], r[1]), (r[2], r[1]), (r[2], r[3]), (r[0], r[3])))]
        shops = shopfronts(hull, world, T, B, umin, umax, vmin, vmax, rnd) if shopfront else []
        if shops:   # (the storey the shops take: its original windows go)
            lo, hi = min(s_[1] for s_ in shops), max(s_[3] for s_ in shops)
            inner = [r for r in inner if r[1] >= hi or r[3] <= lo]
        holes = inner + [s_[:4] for s_ in shops if s_[4] != 'fascia']
        # the wall: the face minus the windows (a grid of cells on the window edges, each clipped to the face)
        xs = sorted(set([umin, umax] + [r[0] for r in holes] + [r[2] for r in holes]))
        ys = sorted(set([vmin, vmax] + [r[1] for r in holes] + [r[3] for r in holes]))
        xi = {x: i for i, x in enumerate(xs)}
        yi = {y: i for i, y in enumerate(ys)}
        win = set()
        for r in holes:
            for ia in range(xi[r[0]], xi[r[2]]):
                for ib in range(yi[r[1]], yi[r[3]]):
                    win.add((ia, ib))
        # per band of rows between two window edges, the runs of wall cells joined into one quad each (clipped to the face)
        for ib in range(len(ys) - 1):
            ia = 0
            while ia < len(xs) - 1:
                if (ia, ib) in win:
                    ia += 1
                    continue
                ja = ia
                while ja + 1 < len(xs) - 1 and (ja + 1, ib) not in win:
                    ja += 1
                pc = clip(hull, (xs[ia], ys[ib], xs[ja + 1], ys[ib + 1]))
                if len(pc) >= 3:
                    pts = [world(*p) for p in pc]
                    uvs = [(p[0] / 2, p[1] / 2) for p in pc]
                    if (pts[1] - pts[0]).cross(pts[2] - pts[0]).dot(n) < 0:
                        pts.reverse()
                        uvs.reverse()
                    M.poly(pts, WALL, uvs)
                ia = ja + 1
        # the shopfronts: recessed glass with piers, a door in every third, a fascia over them
        for (u0, v0, u1, v1, kind) in shops:
            p00, p10, p11, p01 = world(u0, v0), world(u1, v0), world(u1, v1), world(u0, v1)
            if kind == 'fascia':
                ex = (p10 - p00).normalized()
                up = (p01 - p00)
                M.box((p00 + p11) / 2 + n * 0.09, ex, up.normalized(), n, (p10 - p00).length + 0.2, up.length, 0.18, LEDGE)
                continue
            d = -n * 0.3
            for qa, qb in ((p00, p10), (p10, p11), (p11, p01), (p01, p00)):
                quad = [qa, qb, qb + d, qa + d]
                if (quad[1] - quad[0]).cross(quad[2] - quad[0]).dot((p00 + p11) / 2 - (qa + qb) / 2) < 0:
                    quad.reverse()
                M.poly(quad, FRAMEM)
            wu, wv = (p10 - p00).length, (p01 - p00).length
            ex, ey = (p10 - p00).normalized(), (p01 - p00).normalized()
            c = (p00 + p11) / 2 + d * 0.85
            if kind == 'door':
                split, split1 = p00 + (p01 - p00) * 0.78, p10 + (p11 - p10) * 0.78
                gl = [split + d, split1 + d, p11 + d, p01 + d]
                M.poly(gl if (gl[1] - gl[0]).cross(gl[2] - gl[0]).dot(n) > 0 else gl[::-1], GLASS, [(0, 0), (1, 0), (1, 1), (0, 1)] if (gl[1] - gl[0]).cross(gl[2] - gl[0]).dot(n) > 0 else [(0, 1), (1, 1), (1, 0), (0, 0)])
                dr = [p00 + d, p10 + d, split1 + d, split + d]
                M.poly(dr if (dr[1] - dr[0]).cross(dr[2] - dr[0]).dot(n) > 0 else dr[::-1], FRAMEM)
                M.box(c + ey * (wv * 0.28), ex, ey, n, wu, FRAME, 0.08, FRAMEM)
                continue
            gl = [p00 + d, p10 + d, p11 + d, p01 + d]
            uvq = [(0, 0), (1, 0), (1, 1), (0, 1)]
            if (gl[1] - gl[0]).cross(gl[2] - gl[0]).dot(n) < 0:
                gl.reverse()
                uvq.reverse()
            M.poly(gl, (LIT0 + rnd.randrange(3)) if rnd.random() < 0.55 else GLASS, uvq)
            fd = 0.09
            M.box(c - ey * (wv / 2 - 0.05), ex, ey, n, wu, 0.1, fd, FRAMEM)            # the stall riser's top
            M.box(c + ey * (wv / 2 - 0.04), ex, ey, n, wu, 0.08, fd, FRAMEM)
            M.box(c - ex * (wu / 2 - 0.04), ex, ey, n, 0.08, wv, fd, FRAMEM)
            M.box(c + ex * (wu / 2 - 0.04), ex, ey, n, 0.08, wv, fd, FRAMEM)
            M.box(c + ey * (wv * 0.3), ex, ey, n, wu, 0.05, fd, FRAMEM)                # the transom
            for k in range(1, int(wu / 1.2) + 1):
                M.box(c + ex * (wu * (k / (int(wu / 1.2) + 1) - 0.5)), ex, ey, n, 0.05, wv, fd, FRAMEM)
            M.box((p00 + p10) / 2 - ey * 0.25 + n * 0.02, ex, ey, n, wu, 0.5, 0.06, LEDGE)   # the stall riser
        # the windows: reveals, glass, frame, mullions, sill
        tu, tv = T.length, B.length
        au = T.normalized() * (1 if T.length else 1)
        av = B.normalized()
        if au.cross(av).dot(n) < 0:
            pass
        for (u0, v0, u1, v1, lit, col) in inner:
            p00, p10, p11, p01 = world(u0, v0), world(u1, v0), world(u1, v1), world(u0, v1)
            d = -n * DEPTH
            for qa, qb in ((p00, p10), (p10, p11), (p11, p01), (p01, p00)):
                quad = [qa, qb, qb + d, qa + d]
                if (quad[1] - quad[0]).cross(quad[2] - quad[0]).dot((p00 + p11) / 2 - (qa + qb) / 2) < 0:
                    quad.reverse()
                M.poly(quad, FRAMEM)
            gl = [p00 + d, p10 + d, p11 + d, p01 + d]
            uvq = [(0, 0), (1, 0), (1, 1), (0, 1)]
            if (gl[1] - gl[0]).cross(gl[2] - gl[0]).dot(n) < 0:
                gl.reverse()
                uvq.reverse()
            M.poly(gl, (LIT0 + rnd.randrange(3)) if lit else GLASS, uvq)
            wu, wv = (p10 - p00).length, (p01 - p00).length
            ex, ey = (p10 - p00).normalized(), (p01 - p00).normalized()
            c = (p00 + p11) / 2 + d * 0.85
            fd = DEPTH * 0.3
            # frame: four bars round the glass
            M.box(c - ey * (wv / 2 - FRAME / 2), ex, ey, n, wu, FRAME, fd, FRAMEM)
            M.box(c + ey * (wv / 2 - FRAME / 2), ex, ey, n, wu, FRAME, fd, FRAMEM)
            M.box(c - ex * (wu / 2 - FRAME / 2), ex, ey, n, FRAME, wv, fd, FRAMEM)
            M.box(c + ex * (wu / 2 - FRAME / 2), ex, ey, n, FRAME, wv, fd, FRAMEM)
            nm = int(wu / 1.1)
            for k in range(nm):
                M.box(c + ex * (wu * ((k + 1) / (nm + 1) - 0.5)), ex, ey, n, FRAME * 0.8, wv, fd, FRAMEM)
            if wv > 1.7:
                M.box(c + ey * (wv * 0.18), ex, ey, n, wu, FRAME * 0.8, fd, FRAMEM)
            # the sill
            M.box((p00 + p10) / 2 - ey * 0.04 + n * 0.03, ex, ey, n, wu + 0.12, 0.07, DEPTH * 0.3 + 0.06, LEDGE)
        # the ledges and bands of the original, standing out of the wall, across the face at their height in every storey tile
        for j in range(math.floor(vmin) - 1, math.ceil(vmax) + 1):
            my = mirror and (j % 2 == 1)
            for (y0, y1, colr) in sp['bands']:
                va, vb = ((y0 / H, y1 / H) if my else (1 - y1 / H, 1 - y0 / H))
                va, vb = j + va, j + vb
                if vb <= vmin + 1e-4 or va >= vmax - 1e-4:
                    continue
                pc = clip(hull, (umin, va, umax, vb))
                if len(pc) < 3:
                    continue
                us = [p[0] for p in pc]
                pa, pb = world(min(us), (va + vb) / 2), world(max(us), (va + vb) / 2)
                hgt = (world(0, vb) - world(0, va)).length
                ex = (pb - pa).normalized()
                M.box((pa + pb) / 2 + n * (LEDGE_OUT / 2), ex, n.cross(ex).normalized(), n, (pb - pa).length + 0.1, max(0.06, hgt), LEDGE_OUT, LEDGE)
        # the cornice along the face's top edge
        top = [p for p in hull if p[1] > vmax - 1e-4]
        if len(top) >= 2:
            pa, pb = world(min(p[0] for p in top), vmax), world(max(p[0] for p in top), vmax)
            if (pb - pa).length > 1.0:
                ex = (pb - pa).normalized()
                up = n.cross(ex).normalized()
                if up.z < 0:
                    up = -up
                M.box((pa + pb) / 2 + n * 0.14 - up * 0.2, ex, up, n, (pb - pa).length + 0.3, 0.4, 0.28, LEDGE)
    set_back(M, spans)
    me = M.to_mesh(name, mats)
    return me, len([1 for x in M.m if x in (1, 2, 3, 4)])


# ------------------------------------------------------------------ materials
WALLS = {   # by the wall's character: Poly Haven CC0 sets (tools/rebuild/manifest.json)
    'dark': ('concrete_tile_facade', 3.0), 'plaster': ('painted_plaster_wall', 2.5), 'brick': ('brick_wall_10', 2.0),
    'metal': ('metal_plate', 2.0), 'warm': ('beige_wall_001', 2.5),
}
_MEAN = {}


def tex_mean(path):
    if path not in _MEAN:
        im = bpy.data.images.load(path, check_existing=True)
        a = np.empty(len(im.pixels), np.float32)
        im.pixels.foreach_get(a)
        _MEAN[path] = a.reshape(-1, 4)[::97, :3].mean(0)
    return _MEAN[path]


def wall_kind(sp):
    r, g, b = sp['wall']
    lum = 0.3 * r + 0.59 * g + 0.11 * b
    if r > b + 0.06 and r > g + 0.02:
        return 'brick' if lum < 0.45 else 'warm'
    if lum < 0.22:
        return 'dark'
    return 'plaster'


def _image_rgb(path):
    """an image file's texels, (h, w, 3) floats as stored (sRGB), row 0 the top"""
    im = bpy.data.images.load(path, check_existing=True)
    w, h = im.size
    a = np.empty(w * h * 4, np.float32)
    im.pixels.foreach_get(a)
    return a.reshape(h, w, 4)[::-1, :, :3].copy()


def _cubic_periodic(a, n, axis):
    """a resampled to n along axis (Catmull-Rom, the period wrapping: the mirrored composite is seamless)"""
    m = a.shape[axis]
    x = (np.arange(n) + 0.5) * m / n - 0.5
    i = np.floor(x).astype(int)
    t = (x - i)[:, None] if axis == 1 else (x - i)[:, None, None]
    w = [((-t + 2) * t - 1) * t / 2, ((3 * t - 5) * t * t + 2) / 2, ((-3 * t + 4) * t + 1) * t / 2, (t - 1) * t * t / 2]
    out = 0
    for k, wk in zip(range(-1, 3), w):
        idx = (i + k) % m
        tk = np.take(a, idx, axis=axis)
        out = out + (tk * (wk.reshape(1, -1, 1) if axis == 1 else wk))
    return out


def _save(name, rgb, tex_dir, colour=True):
    h, w = rgb.shape[:2]
    im = bpy.data.images.new(name, w, h, alpha=True)
    px = np.ones((h, w, 4), np.float32)
    px[..., :3] = np.clip(rgb, 0, 1)
    im.pixels.foreach_set(px[::-1].ravel())
    im.filepath_raw = f'{tex_dir}/{name}.png'
    im.file_format = 'PNG'
    im.save()
    if not colour:
        im.colorspace_settings.name = 'Non-Color'
    return im


def wall_composite(key, src, tile_m, kind, art, tex_dir):
    """the facade's own texture as its wall's colour, at real scale: the original's (or the remaster pack's) texels laid out over the
    mirrored period the game draws (2 x 2 tiles: the composite repeats where the game mirrors), upsampled (Catmull-Rom) to about
    PXM texels a metre, times the grain of a CC0 wall of the same character at its real size (its luminance about its mean: the
    original's colours and painted detail kept, the surface a material's); and that wall's normal map at the same scale.
    src: (h, w, 3) sRGB, row 0 the top; tile_m: metres per uv unit along u and v. -> (albedo image, normal image)"""
    row = np.concatenate([src, src[:, ::-1]], 1)
    per = np.concatenate([row[::-1], row], 0)          # top half: the tiles above (mirrored in v), bottom half: the first row of tiles
    tw, th = max(tile_m[0], 0.5), max(tile_m[1], 0.5)
    pxm = min(PXM, 2048.0 / (2 * max(tw, th)))
    W = int(np.clip(round(2 * tw * pxm / 4) * 4, 64, 2048))
    H = int(np.clip(round(2 * th * pxm / 4) * 4, 64, 2048))
    lin = srgb2lin(per)
    up = _cubic_periodic(_cubic_periodic(lin, H, 0), W, 1)
    tid, tile = WALLS[kind]
    det = srgb2lin(_image_rgb(f'{art}/{tid}_albedo.png'))
    nrm = _image_rgb(f'{art}/{tid}_normal.png')
    dh, dw = det.shape[:2]
    ys = ((np.arange(H) + 0.5) / (H / (2 * th)) / tile * dh).astype(int) % dh
    xs = ((np.arange(W) + 0.5) / (W / (2 * tw)) / tile * dw).astype(int) % dw
    d = det[ys][:, xs]
    dl = d @ np.array([0.2126, 0.7152, 0.0722])
    grain = (dl / max(float(dl.mean()), 1e-4))[..., None] ** 0.75
    alb = np.clip(up, 0, 1) * grain
    lin2srgb = lambda c: np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(np.maximum(c, 0), 1 / 2.4) - 0.055)
    return (_save(f'of_facwall_{key}', lin2srgb(np.clip(alb, 0, 1)), tex_dir),
            _save(f'of_facwall_{key}_n', nrm[ys][:, xs], tex_dir, colour=False))


PXM = 48.0   # the wall composite's texels per metre (at most 2048 across its period)


def _interiors(tex_dir):
    """three lit rooms behind the glass (ours, drawn here): a ceiling light's warm fall-off, blinds half down, curtains drawn to the
    sides, the dark shapes of furniture at the sill; 0..1 across the glass. -> three images"""
    if 'of_room_0' in bpy.data.images:
        return [bpy.data.images[f'of_room_{k}'] for k in range(3)]
    N = 128
    yy, xx = (np.mgrid[0:N, 0:N] + 0.5) / N          # row 0 the top
    out = []
    rng = np.random.default_rng(7)
    for k in range(3):
        g = 0.55 + 0.45 * np.exp(-((xx - 0.5 - 0.2 * (k - 1)) ** 2 / 0.08 + (yy - 0.05) ** 2 / 0.12))
        g *= 1.0 - 0.45 * yy
        room = g[..., None] * np.array([1.0, 0.78, 0.5])
        if k == 0:   # blinds half down: slats
            bl = (yy < 0.45)
            sl = 0.75 + 0.25 * ((yy * 40) % 1.0 > 0.25)
            room[bl] = (np.array([0.95, 0.85, 0.66]) * 0.8 * sl[..., None])[bl]
        elif k == 1:   # curtains drawn to the sides
            cu = (xx < 0.18) | (xx > 0.82)
            fold = 0.7 + 0.3 * np.sin(xx * 90) ** 2
            room[cu] = (np.array([0.55, 0.22, 0.12]) * fold[..., None])[cu]
        # furniture's dark shapes at the sill, a shelf
        for _ in range(3):
            x0, x1 = sorted(rng.uniform(0.05, 0.95, 2))
            y0 = rng.uniform(0.62, 0.85)
            m = (xx > x0) & (xx < x1) & (yy > y0)
            room[m] *= 0.18
        out.append(_save(f'of_room_{k}', room, tex_dir))
    return out


def materials(key, sp, pbr, art, src=None, tile_m=None, tex_dir=None):
    """wall, glass, lit a/b/c, frame, ledge for one original facade. With src (the facade's texels: the remaster pack's where it has
    them, else the original's), tile_m and tex_dir: the wall is its own texture at real scale (wall_composite) on the original's uv"""
    kind = wall_kind(sp)
    tid, tile = WALLS[kind]
    mean = tex_mean(f'{art}/{tid}_albedo.png')
    srgb2lin = lambda c: np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    target = srgb2lin(np.array(sp['wall']))
    tint = tuple(float(x) for x in np.clip(target / np.maximum(mean, 1e-3), 0, 4))
    if src is not None:
        ai, ni = wall_composite(key, src, tile_m, kind, art, tex_dir)
        wall = bpy.data.materials.new(f'of_fac_{key}_wall')
        wall.use_nodes = True
        nt = wall.node_tree
        bw = nt.nodes['Principled BSDF']
        uvn = nt.nodes.new('ShaderNodeUVMap'); uvn.uv_map = 'UVMap'
        ta = nt.nodes.new('ShaderNodeTexImage'); ta.image = ai
        tn = nt.nodes.new('ShaderNodeTexImage'); tn.image = ni
        nm_ = nt.nodes.new('ShaderNodeNormalMap')
        for t_ in (ta, tn):
            nt.links.new(uvn.outputs['UV'], t_.inputs['Vector'])
        nt.links.new(ta.outputs['Color'], bw.inputs['Base Color'])
        nt.links.new(tn.outputs['Color'], nm_.inputs['Color'])
        nt.links.new(nm_.outputs['Normal'], bw.inputs['Normal'])
        bw.inputs['Roughness'].default_value = 0.85
    else:
        wall = pbr(f'of_fac_{key}_wall', tid, tile, tint, 0.8)
    glass = bpy.data.materials.new(f'of_fac_{key}_glass')
    glass.use_nodes = True
    b = glass.node_tree.nodes['Principled BSDF']
    wc = sp['windows'][0][5] if sp['windows'] else np.array([0.2, 0.25, 0.3])
    dark = [w[5] for w in sp['windows'] if not w[4]]
    gc = srgb2lin(np.mean(dark, 0)) if dark else srgb2lin(np.array(wc)) * 0.3
    b.inputs['Base Color'].default_value = (*[float(x) * 0.5 for x in gc], 1)
    b.inputs['Roughness'].default_value = 0.05
    b.inputs['Metallic'].default_value = 0.4
    lits = [w[5] for w in sp['windows'] if w[4]]
    lc = srgb2lin(np.mean(lits, 0)) if lits else np.array([1.0, 0.8, 0.55])
    out = [wall, glass]
    for k_, (mul, warm, s) in enumerate(((1.0, 0.0, 3.0), (0.85, 0.15, 2.2), (0.7, -0.05, 1.4))):
        m = bpy.data.materials.new(f'of_fac_{key}_lit{k_}')
        m.use_nodes = True
        nt = m.node_tree
        bb = nt.nodes['Principled BSDF']
        c = np.clip(lc / max(lc.max(), 1e-3) * mul + np.array([warm, warm * 0.3, -warm]), 0, 1)
        bb.inputs['Base Color'].default_value = (*[float(x) * 0.3 for x in c], 1)
        bb.inputs['Emission Color'].default_value = (*[float(x) for x in c], 1)
        if tex_dir is not None:   # a room behind the glass (_interiors), its light the room's colour
            rooms = _interiors(tex_dir)
            uvn = nt.nodes.new('ShaderNodeUVMap'); uvn.uv_map = 'UVMap'
            tr = nt.nodes.new('ShaderNodeTexImage'); tr.image = rooms[k_]
            nt.links.new(uvn.outputs['UV'], tr.inputs['Vector'])
            nt.links.new(tr.outputs['Color'], bb.inputs['Emission Color'])
            bb.inputs['Emission Strength'].default_value = s * 0.8
            bb.inputs['Roughness'].default_value = 0.05
            out.append(m)
            continue
        # a room behind the glass: brighter toward the ceiling light, a little uneven
        tc = nt.nodes.new('ShaderNodeTexCoord')
        nz = nt.nodes.new('ShaderNodeTexNoise')
        nz.inputs['Scale'].default_value = 0.9
        nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
        mr = nt.nodes.new('ShaderNodeMapRange')
        mr.inputs['To Min'].default_value, mr.inputs['To Max'].default_value = s * 0.45, s * 1.2
        nt.links.new(nz.outputs['Fac'], mr.inputs['Value'])
        nt.links.new(mr.outputs['Result'], bb.inputs['Emission Strength'])
        bb.inputs['Roughness'].default_value = 0.05
        out.append(m)
    fl = float(np.mean(sp['wall']))
    frame = pbr(f'of_fac_{key}_frame', None, 1, tuple([0.04 if fl > 0.3 else 0.5] * 3), 0.4, 0.7)
    lcol = srgb2lin(np.mean([bd[2] for bd in sp['bands']], 0)) if sp['bands'] else target * 1.4
    ledge = pbr(f'of_fac_{key}_ledge', 'concrete_wall_003', 2.0,
                tuple(float(x) for x in np.clip(lcol / np.maximum(tex_mean(f'{art}/concrete_wall_003_albedo.png'), 1e-3), 0, 4)), 0.8)
    out += [frame, ledge]
    return out, kind


# ================================================================== the facades with a structural spec (read off the original's
# texture: where its storeys, bays, windows, doors, cornices and bands are, in its texels; the colours sampled from it)
# Coordinates: x in texels across the texture's mirrored period (0..2W: the game draws u 0..2 mirrored at W); rows as the dump
# stores them, row 0 at the foot of the wall (0..H). An element whose x range lies within 0..W stands twice (x and its mirror
# 2W - x); one past W, once.
#   ('cornice', r0, r1, depth)        a moulded cornice across the face, brackets under it
#   ('band', r0, r1, depth)           a trim band (belt course, plinth) across the face
#   ('bay', x0, xf0, xf1, x1, r0, r1, depth, storeys, bands)
#                                     a three-sided bay window projecting depth m: its back on x0..x1, its front on xf0..xf1;
#                                     one window per face in each storey (rows), trim bands between; its foot a corbel
#   ('win'|'door'|'garage'|'shop', x0, x1, r0, r1)   an opening in the wall, recessed, with its unit
#   ('box', x0, x1, r0, r1, depth)    a projecting panel      ('pilaster', x0, x1, r0, r1, depth)   a projecting pier
#   'ribbons': True                   a glass tower: its glass rows (blue or green texels across the tile) as ribbon windows, its
#                                     light rows as ledges
#   ('louvre', x0, x1, r0, r1)        a recessed panel of horizontal slats (an attic's siding, a vent)
#   ('frame', x0, x1, r0, r1, depth)  a raised surround (architrave) around a group of openings, not cut
#   ('column', x0, x1, r0, r1, depth) a round column standing out of the wall
#   an opening may carry a dict last: {'surround': m (a raised architrave that wide), 'hood': m (a moulded hood over it, that
#   deep), 'depth': m (its recess), 'mull': False (no mullions), 'room': False (no room behind)}
#   'ashlar': True                    a stone wall: its courses and the joints in each course read off the texture, every block its
#                                     own stone standing out of the joints
#   wall_px / trim_px: (x0, x1, row0, row1) the texels the wall's and the trim's colours are sampled from
# Each building below is read off its own N64 texture (rebuild-assets/oneframe/phase1/specs/<key>_texels.png; the reading sheets (tools/rebuild/phase1_spec_sheets.py) in
# rebuild-assets/oneframe/phase1/specs/, drawn as the game draws them: row 0 at the foot).
S_ = {'surround': 0.1, 'hood': 0.16}
NM = {'mull': False}
# The San Francisco canted-bay house (24bf olive, 68a1 teal: one house type in two colourways, as the original has it): a garage
# at the foot, a belt over it, a bay window on a corbel through three storeys (its front light lit in the upper two, its side lights
# lit at the top, as the original), belts between the storeys, a bracketed cornice at the top.
BAY_HOUSE = [('garage', 6, 26, 2, 24), ('band', 24, 30, 0.12),
             ('bay', 4, 9, 23, 28, 32, 115, 0.75, [(46, 64), (72, 88), (97, 113)], [(65, 71), (89, 96)]),
             ('band', 113, 117, 0.14), ('cornice', 117, 128, 0.5)]
STRUCT = {
    0x24bf94243e9083f5: {'wall_px': (0, 3, 44, 110), 'trim_px': (3, 14, 1, 15), 'wall_tex': ('distressed_painted_planks', 1.6), 'trim_tex': ('painted_plaster_wall', 2.0), 'elements': BAY_HOUSE},
    0x68a115d02371b4ec: {'wall_px': (0, 3, 44, 110), 'trim_px': (3, 14, 1, 15), 'wall_tex': ('distressed_painted_planks', 1.6), 'trim_tex': ('painted_plaster_wall', 2.0), 'elements': BAY_HOUSE},
    # blue house: a double entry door in a raised surround at the foot, a shallow canted bay through two storeys (its front and
    # side lights lit in the upper one), a tall top-storey light in an architrave, a cornice
    0x8b8345bfae5d6daa: {
        'wall_px': (0, 6, 40, 90), 'trim_px': (8, 10, 36, 62), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('band', 0, 2, 0.12), ('frame', 8, 24, 0, 32, 0.1), ('door', 10.5, 15.5, 2, 29, {'hood': 0.12}), ('band', 32, 35, 0.14),
                     ('bay', 7, 9.5, 22.5, 25, 35, 94, 0.5, [(37, 60), (72, 90)], [(62, 70)]),
                     ('band', 94, 97, 0.12), ('win', 10, 22, 99, 122, {'surround': 0.12}), ('cornice', 123, 128, 0.4)]},
    # teal Italianate front, flat: two garages and a narrow glazed door between them at the foot, a belt; three storeys of tall
    # lights in architraves with hoods; a narrow light on the centre line in the middle two storeys, narrow lights beside the top
    # storey's; a deep bracketed cornice
    0x50c6bc2ae14c4b7e: {
        'wall_px': (3, 5, 36, 94), 'trim_px': (0, 16, 116, 126), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('garage', 3, 13, 2, 20), ('door', 15, 17, 2, 26), ('band', 21, 29, 0.14),
                     ('win', 6, 10, 40, 58, S_), ('win', 15, 17, 42, 56, {'surround': 0.06}), ('band', 62, 65, 0.1),
                     ('win', 6, 10, 68, 88, S_), ('win', 15, 17, 72, 84, {'surround': 0.06}), ('band', 91, 94, 0.1),
                     ('win', 6, 10, 98, 114, S_), ('win', 2, 3.5, 98, 114, {'surround': 0.05}), ('win', 12, 13.5, 98, 114, {'surround': 0.05}),
                     ('cornice', 117, 128, 0.45)]},
    # maroon Italianate front (the same house type, its own openings): two garages and a glazed door at the foot, a belt; three
    # storeys of tall lights in architraves with hoods, narrow lights at the edges, centre lights, a narrow light by the top one;
    # a deep cornice
    0x7e8693591d8c0e69: {
        'wall_px': (3, 5, 36, 94), 'trim_px': (0, 16, 116, 126), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('garage', 3, 12.5, 2, 20), ('door', 14.5, 17.5, 2, 28), ('band', 21, 30, 0.14),
                     ('win', 6, 10, 40, 60, S_), ('win', 1, 2, 46, 58), ('win', 15, 17, 44, 58, {'surround': 0.06}), ('band', 63, 66, 0.1),
                     ('win', 6, 10, 70, 90, S_), ('win', 1, 2, 72, 86), ('win', 15, 17, 72, 84, {'surround': 0.06}), ('band', 93, 96, 0.1),
                     ('win', 6, 10, 100, 114, S_), ('win', 11.5, 13, 100, 112, {'surround': 0.05}), ('win', 1, 2.5, 98, 114),
                     ('cornice', 117, 128, 0.45)]},
    # navy modern block: a door at each end and a garage in the middle of the ground floor, a belt, two storeys of three-light
    # groups (lit) each in a raised frame, a narrow top-storey light at each end, a cornice
    0xb171acf1d4ecd7ed: {
        'wall_px': (0, 16, 32, 44), 'trim_px': (11, 16, 4, 20), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('door', 2.5, 6.5, 2, 26, {'surround': 0.08}), ('garage', 11, 21, 2, 24), ('band', 27, 32, 0.15),
                     ('frame', 7, 25, 44, 62, 0.08), ('win', 8, 10.5, 46, 60, NM), ('win', 11, 13.5, 46, 60, NM), ('win', 14, 15.6, 46, 60, NM),
                     ('frame', 7, 25, 72, 92, 0.08), ('win', 8, 10.5, 74, 90, NM), ('win', 11, 13.5, 74, 90, NM), ('win', 14, 15.6, 74, 90, NM),
                     ('win', 3, 6, 100, 116, {'surround': 0.08}), ('cornice', 120, 128, 0.35)]},
    # brown narrow row house: a garage at the foot, a brown surround through the two storeys over it, a window in each (the upper
    # lit) with narrow lights beside, a cornice
    0x616cae9c6cfa6c27: {
        'wall_px': (0, 3, 40, 90), 'trim_px': (8, 10, 40, 90), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('painted_plaster_wall', 2.0),
        'elements': [('garage', 4, 28, 2, 24), ('band', 24, 28, 0.12), ('frame', 8, 24, 28, 118, 0.1),
                     ('win', 11, 21, 50, 66, {'hood': 0.12}), ('win', 3, 4.5, 56, 70, {'surround': 0.05}), ('band', 76, 80, 0.1),
                     ('win', 12.5, 19.5, 94, 114, {'hood': 0.12}), ('win', 2.5, 5.5, 92, 114, {'surround': 0.05}),
                     ('cornice', 118, 128, 0.35)]},
    # steel and glass bay (W 32: x 0..64): two round silver columns, between them a curtain wall of 2 x 4 dark panes in a metal grid,
    # metal bands at its head and foot
    0xcaff2b85daa39150: {
        'wall_px': (16, 48, 10, 54), 'trim_px': (4, 12, 10, 54), 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('metal_plate', 1.0), 'trim_metal': 0.85,
        'elements': [('column', 2, 14, 0, 64, 0.28), ('box', 15, 49, 59, 63, 0.12), ('box', 15, 49, 1, 5, 0.12),
                     ('win', 17, 31, 48, 58, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}), ('win', 33, 47, 48, 58, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}),
                     ('win', 17, 31, 34, 46, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}), ('win', 33, 47, 34, 46, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}),
                     ('win', 17, 31, 20, 32, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}), ('win', 33, 47, 20, 32, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}),
                     ('win', 17, 31, 6, 18, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}), ('win', 33, 47, 6, 18, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5})]},
    0x1699839b604819b7: {'ribbons': True, 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('concrete_wall_003', 2.0)},
    0xc8a00e26dcd6c4ae: {'ribbons': True, 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('concrete_wall_003', 2.0)},
    0xb1989bd7fa0a3478: {'ribbons': True, 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('concrete_wall_003', 2.0)},
    # a riveted steel warehouse door (W 32): the frame's piers, the door recessed in it, its rivet rails, a lamp's housing over it
    0xca5a7d5f82036f7f: {
        'wall_px': (8, 24, 8, 56), 'trim_px': (0, 3, 0, 64), 'wall_tex': ('metal_plate', 1.5), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('pilaster', 0, 5, 0, 64, 0.22), ('box', 5, 59, 59, 64, 0.22), ('garage', 7, 57, 3, 57), ('box', 7, 57, 19, 21, 0.04),
                     ('box', 7, 57, 40, 42, 0.04), ('box', 24, 40, 57, 59, 0.12),
                     ('studs', 8, 56, 20.5, 21.5, 0.05), ('studs', 8, 56, 41, 42, 0.05), ('studs', 8, 56, 55, 56, 0.05), ('studs', 8, 56, 5, 6, 0.05)]},
    # grey ashlar wall: every course and joint as the texture lays them
    0xef430f485292ece9: {'ashlar': True, 'wall_px': (0, 32, 0, 32), 'trim_px': (0, 32, 0, 32), 'wall_tex': ('concrete_wall_003', 1.5), 'trim_tex': ('concrete_wall_003', 1.5)},
}
WALL, GLASS, LIT0, FRAMEM, TRIM, GARAGE, DOOR = 0, 1, 2, 5, 6, 7, 8
ROOM0, ROOMSIDE, ROOMDARK, PANE = 9, 12, 13, 14   # the rooms behind the windows (three lit, their walls, a dark one) and the clear glass
LIT_MORE = 0.3   # of the original's dark windows, this share lit
GLOW = 1.8       # the lit rooms' brightness (v2b: the facades read at night)
LUM = np.array([0.3, 0.59, 0.11])


def srgb2lin(c):
    c = np.asarray(c, np.float64)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def region(tex, x0, x1, r0, r1):
    """the texels of a rectangle given in the mirrored period (x past W read mirrored)"""
    h, w = tex.shape[:2]
    xs = [x if x < w else 2 * w - 1 - x for x in range(int(x0), int(math.ceil(x1)))]
    xs = [min(max(x, 0), w - 1) for x in xs]
    return tex[int(r0):int(math.ceil(r1)), :, :3][:, xs].reshape(-1, 3)


def ribbon_elements(tex):
    """a glass tower's rows: glass (blue or green across most of the tile) -> ribbon windows; light rows -> ledges"""
    h, w = tex.shape[:2]
    rgb = tex[..., :3]
    lum = rgb @ LUM
    glass = ((rgb[..., 2] - rgb[..., 0] > 0.08) | (rgb[..., 1] - rgb[..., 0] > 0.12)) & (lum > 0.1)
    light = (lum > 0.45) & (np.ptp(rgb, -1) < 0.25)
    els = []
    for mask, kind in ((glass.mean(1) > 0.5, 'ribbon'), (light.mean(1) > 0.5, 'ledge')):
        r = 0
        while r < h:
            if mask[r]:
                r1 = r
                while r1 + 1 < h and mask[r1 + 1]:
                    r1 += 1
                els.append(('ribbon', 0, 2 * w, r, r1 + 1) if kind == 'ribbon' else ('band', r, r1 + 1, 0.12))
                r = r1 + 1
            else:
                r += 1
    return els


def struct_materials(key, tex, st, pbr, art, tex_dir=None):
    h, w = tex.shape[:2]
    med = lambda px: np.median(region(tex, *px), 0) if px else None
    if st.get('ribbons'):
        rgb = tex[..., :3].reshape(-1, 3)
        lum = rgb @ LUM
        wall_c = np.median(rgb[lum < np.percentile(lum, 40)], 0)
        trim_c = np.median(rgb[lum > np.percentile(lum, 85)], 0)
    else:
        wall_c, trim_c = med(st['wall_px']), med(st['trim_px'])
        if st.get('ashlar'):
            wall_c = trim_c * 0.55   # (the mortar in the joints: darker than the stone)
    wall_l, trim_l = srgb2lin(wall_c), srgb2lin(trim_c)
    tid, tile = st['wall_tex']
    wall = pbr(f'of_fac_{key}_wall', tid, tile, tuple(float(x) for x in np.clip(wall_l / np.maximum(tex_mean(f'{art}/{tid}_albedo.png'), 1e-3), 0, 4)), 0.75)
    tid2, tile2 = st['trim_tex']
    trim = pbr(f'of_fac_{key}_trim', tid2, tile2, tuple(float(x) for x in np.clip(trim_l / np.maximum(tex_mean(f'{art}/{tid2}_albedo.png'), 1e-3), 0, 4)), 0.6, st.get('trim_metal', 0.0))
    glass = bpy.data.materials.new(f'of_fac_{key}_glass')
    glass.use_nodes = True
    b = glass.node_tree.nodes['Principled BSDF']
    gl = srgb2lin(np.median(tex[..., :3].reshape(-1, 3)[(tex[..., :3].reshape(-1, 3) @ LUM) < 0.12], 0)) if ((tex[..., :3] @ LUM) < 0.12).any() else np.array([0.01, 0.012, 0.02])
    b.inputs['Base Color'].default_value = (*[float(x) * 0.6 + 0.004 for x in gl], 1)
    b.inputs['Roughness'].default_value = 0.04
    b.inputs['Metallic'].default_value = 0.6
    out = [wall, glass]
    lum = tex[..., :3] @ LUM
    lits = tex[..., :3][lum > 0.45]
    if st.get('ribbons'):
        g_ = tex[..., :3][((tex[..., 2] - tex[..., 0] > 0.08) | (tex[..., 1] - tex[..., 0] > 0.12)) & (lum > 0.25)]
        lits = g_ if len(g_) else lits
    lc = srgb2lin(lits.mean(0)) if len(lits) else np.array([1.0, 0.8, 0.55])
    for k_, (mul, warm, s) in enumerate(((1.0, 0.0, 3.0 * GLOW), (0.9, 0.2, 2.2 * GLOW), (0.75, -0.05, 1.5 * GLOW))):
        m = bpy.data.materials.new(f'of_fac_{key}_lit{k_}')
        m.use_nodes = True
        nt = m.node_tree
        bb = nt.nodes['Principled BSDF']
        c = np.clip(lc / max(lc.max(), 1e-3) * mul + np.array([warm, warm * 0.4, -warm]), 0, 1)
        bb.inputs['Base Color'].default_value = (*[float(x) * 0.3 for x in c], 1)
        bb.inputs['Emission Color'].default_value = (*[float(x) for x in c], 1)
        tc = nt.nodes.new('ShaderNodeTexCoord')
        nz = nt.nodes.new('ShaderNodeTexNoise')
        nz.inputs['Scale'].default_value = 0.9
        nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
        mr = nt.nodes.new('ShaderNodeMapRange')
        mr.inputs['To Min'].default_value, mr.inputs['To Max'].default_value = s * 0.45, s * 1.2
        nt.links.new(nz.outputs['Fac'], mr.inputs['Value'])
        nt.links.new(mr.outputs['Result'], bb.inputs['Emission Strength'])
        bb.inputs['Roughness'].default_value = 0.05
        out.append(m)
    # window frames: the trim's colour on the painted houses (Victorian sashes), dark metal on the towers
    frame = pbr(f'of_fac_{key}_frame', None, 1, tuple(float(x) for x in (trim_l if not st.get('ribbons') else (0.03, 0.03, 0.035))), 0.45, 0.0 if not st.get('ribbons') else 0.8)
    garage = pbr(f'of_fac_{key}_garage', 'painted_metal_shutter', 2.0, tuple(float(x) for x in np.clip(trim_l * 0.8 / np.maximum(tex_mean(f'{art}/painted_metal_shutter_albedo.png'), 1e-3), 0, 4)), 0.55)
    door = pbr(f'of_fac_{key}_door', 'black_painted_planks', 1.2, (1.0, 1.0, 1.0), 0.5)
    out += [frame, trim, garage, door]
    if tex_dir:
        out += room_materials(key, lc, tex_dir)
    return out, ('ribbons' if st.get('ribbons') else 'struct'), wall_c


ROOM_DEPTH = {'win': 1.8, 'shop': 3.2, 'door': 1.2, 'ribbon': 2.6}
ROOM_GLOW = 4.0   # the lit rooms' back wall (a lamp-lit room's light at the window: warm, never white)


def room_materials(key, lc, tex_dir):
    """the rooms behind the windows: three lit back walls (_interiors' rooms: a ceiling light's fall-off, blinds, curtains, furniture
    at the sill; tinted to the original's lit window colour), the rooms' walls, floor and ceiling (matte, lit by the back wall), a dark
    room (curtains drawn), and the window's clear glass (a thin pane: the room seen through it, a faint reflection)"""
    rooms = _interiors(tex_dir)
    tint = np.clip(lc / max(float(lc.max()), 1e-3), 0.35, 1.0)
    out = []
    for k, im in enumerate(rooms):
        m = bpy.data.materials.new(f'of_fac_{key}_room{k}')
        m.use_nodes = True
        nt = m.node_tree
        b = nt.nodes['Principled BSDF']
        t = nt.nodes.new('ShaderNodeTexImage'); t.image = im
        mix = nt.nodes.new('ShaderNodeMix'); mix.data_type = 'RGBA'; mix.blend_type = 'MULTIPLY'
        mix.inputs['Factor'].default_value = 0.85   # (the original's lit window colour, mostly)
        mix.inputs['B'].default_value = (*[float(x) for x in tint], 1)
        nt.links.new(t.outputs['Color'], mix.inputs['A'])
        nt.links.new(mix.outputs['Result'], b.inputs['Base Color'])
        nt.links.new(mix.outputs['Result'], b.inputs['Emission Color'])
        b.inputs['Emission Strength'].default_value = ROOM_GLOW * (1.0, 0.8, 0.65)[k]
        b.inputs['Roughness'].default_value = 0.8
        out.append(m)
    side = bpy.data.materials.new(f'of_fac_{key}_roomwall')
    side.use_nodes = True
    side.node_tree.nodes['Principled BSDF'].inputs['Base Color'].default_value = (0.42, 0.33, 0.24, 1)
    side.node_tree.nodes['Principled BSDF'].inputs['Roughness'].default_value = 0.9
    dark = bpy.data.materials.new(f'of_fac_{key}_roomdark')
    dark.use_nodes = True
    dark.node_tree.nodes['Principled BSDF'].inputs['Base Color'].default_value = (0.05, 0.04, 0.035, 1)
    dark.node_tree.nodes['Principled BSDF'].inputs['Roughness'].default_value = 0.9
    pane = bpy.data.materials.new(f'of_fac_{key}_pane')
    pane.use_nodes = True
    nt = pane.node_tree
    for n_ in list(nt.nodes):
        if n_.type != 'OUTPUT_MATERIAL':
            nt.nodes.remove(n_)
    tr = nt.nodes.new('ShaderNodeBsdfTransparent')
    gl = nt.nodes.new('ShaderNodeBsdfGlossy'); gl.inputs['Roughness'].default_value = 0.03
    fr = nt.nodes.new('ShaderNodeFresnel'); fr.inputs['IOR'].default_value = 1.5
    ad = nt.nodes.new('ShaderNodeMath'); ad.operation = 'ADD'; ad.inputs[1].default_value = 0.06; ad.use_clamp = True
    nt.links.new(fr.outputs['Fac'], ad.inputs[0])
    mx = nt.nodes.new('ShaderNodeMixShader')
    nt.links.new(ad.outputs[0], mx.inputs['Fac'])
    nt.links.new(tr.outputs[0], mx.inputs[1])
    nt.links.new(gl.outputs[0], mx.inputs[2])
    nt.links.new(mx.outputs[0], nt.nodes['Material Output'].inputs['Surface'])
    for m in out + [side, dark]:   # (a room's surfaces show from inside it only: from outside the shell, seen from behind, nothing)
        nt = m.node_tree
        o_ = nt.nodes['Material Output']
        sh = o_.inputs['Surface'].links[0].from_socket
        geo = nt.nodes.new('ShaderNodeNewGeometry')
        tr = nt.nodes.new('ShaderNodeBsdfTransparent')
        mx = nt.nodes.new('ShaderNodeMixShader')
        nt.links.new(geo.outputs['Backfacing'], mx.inputs['Fac'])
        nt.links.new(sh, mx.inputs[1])
        nt.links.new(tr.outputs[0], mx.inputs[2])
        nt.links.new(mx.outputs[0], o_.inputs['Surface'])
    return out + [side, dark, pane]


def _wall_cells(M, hull, world, n, rects, umin, umax, vmin, vmax):
    """the face minus the rectangular openings: runs of cells between the openings' edges, each clipped to the face"""
    xs = sorted(set([umin, umax] + [r[0] for r in rects] + [r[2] for r in rects]))
    ys = sorted(set([vmin, vmax] + [r[1] for r in rects] + [r[3] for r in rects]))
    xi = {x: i for i, x in enumerate(xs)}
    yi = {y: i for i, y in enumerate(ys)}
    hole = set()
    for r in rects:
        for ia in range(xi[r[0]], xi[r[2]]):
            for ib in range(yi[r[1]], yi[r[3]]):
                hole.add((ia, ib))
    for ib in range(len(ys) - 1):
        ia = 0
        while ia < len(xs) - 1:
            if (ia, ib) in hole:
                ia += 1
                continue
            ja = ia
            while ja + 1 < len(xs) - 1 and (ja + 1, ib) not in hole:
                ja += 1
            pc = clip(hull, (xs[ia], ys[ib], xs[ja + 1], ys[ib + 1]))
            if len(pc) >= 3:
                pts = [world(*p) for p in pc]
                if (pts[1] - pts[0]).cross(pts[2] - pts[0]).dot(n) < 0:
                    pts.reverse()
                M.poly(pts, WALL)
            ia = ja + 1


def _quad(M, pts, out_dir, mi):
    if (pts[1] - pts[0]).cross(pts[2] - pts[0]).dot(out_dir) < 0:
        pts = pts[::-1]
    M.poly(pts, mi)


def _quad_uv(M, pts, out_dir, mi, uv):
    if (pts[1] - pts[0]).cross(pts[2] - pts[0]).dot(out_dir) < 0:
        pts, uv = pts[::-1], uv[::-1]
    M.poly(pts, mi, uv)


def _room(M, g00, g10, g11, g01, n, kind, mi_back, rooms, depth=None, dots=0, rnd=None, margin=0.25):
    """the room behind a window's glass (g.. its corners at the glass): a box reaching ROOM_DEPTH back and a little past the opening
    on every side (its edges hidden behind the wall), its back wall the room (uv 0..1 across), its walls, floor and ceiling facing in"""
    ex, ey = (g10 - g00).normalized(), (g01 - g00).normalized()
    m = margin
    a00, a10, a11, a01 = g00 - ex * m - ey * m, g10 + ex * m - ey * m, g11 + ex * m + ey * m, g01 - ex * m + ey * m
    D = -n * (depth or ROOM_DEPTH[kind])
    b00, b10, b11, b01 = a00 + D, a10 + D, a11 + D, a01 + D
    _quad_uv(M, [b00, b10, b11, b01], n, mi_back, [(0, 0), (1, 0), (1, 1), (0, 1)])
    wu, wv = (g10 - g00).length, (g01 - g00).length
    for _ in range(dots):   # (an office after hours: a screen or a desk lamp left on here and there, small points of light)
        c = g00 + D * rnd.uniform(0.3, 0.95) + ex * rnd.uniform(0.1, 0.9) * wu + ey * rnd.uniform(0.1, 0.6) * wv
        sz = rnd.uniform(0.05, 0.12)
        _quad(M, [c, c + ex * sz, c + ex * sz + ey * sz * 0.7, c + ey * sz * 0.7], n, LIT0 + rnd.randrange(3))
    side = ROOMSIDE if rooms else mi_back
    for qa, qb, qc, qd in ((a00, a10, b10, b00), (a10, a11, b11, b10), (a11, a01, b01, b11), (a01, a00, b00, b01)):
        _quad(M, [qa, qb, qc, qd], (a00 + a11) / 2 - (qa + qb) / 2, side)


def _unit(M, p00, p10, p11, p01, n, kind, lit_mat, rnd, opts=None, rooms=False):
    """an opening's unit, recessed behind the wall plane: reveals, the glass and the room behind it (or the door, garage door,
    louvres), frame, mullions, sill; opts: its spec's extras (surround, hood, depth, mull, room)"""
    opts = opts or {}
    depth = opts.get('depth', {'win': DEPTH, 'door': 0.3, 'garage': 0.35, 'shop': 0.3, 'ribbon': 0.12, 'louvre': 0.16}[kind])
    d = -n * depth
    for qa, qb in ((p00, p10), (p10, p11), (p11, p01), (p01, p00)):
        _quad(M, [qa, qb, qb + d, qa + d], (p00 + p11) / 2 - (qa + qb) / 2, FRAMEM if kind not in ('ribbon', 'louvre') else (WALL if kind == 'ribbon' else TRIM))
    wu, wv = (p10 - p00).length, (p01 - p00).length
    ex, ey = (p10 - p00).normalized(), (p01 - p00).normalized()
    c = (p00 + p11) / 2 + d * 0.85
    fd = depth * 0.3
    # the raised architrave round it and the moulded hood over it (in front of the wall plane)
    sw = opts.get('surround')
    if sw:
        cw = (p00 + p11) / 2 + n * 0.03
        M.box(cw + ey * (wv / 2 + sw / 2), ex, ey, n, wu + 2 * sw, sw, 0.06, TRIM)
        M.box(cw - ey * (wv / 2 + sw / 2), ex, ey, n, wu + 2 * sw, sw, 0.06, TRIM)
        M.box(cw + ex * (wu / 2 + sw / 2), ex, ey, n, sw, wv, 0.06, TRIM)
        M.box(cw - ex * (wu / 2 + sw / 2), ex, ey, n, sw, wv, 0.06, TRIM)
    hd = opts.get('hood')
    if hd:
        top = (p01 + p11) / 2 + ey * ((sw or 0) + 0.09)
        M.box(top + n * hd / 2, ex, ey, n, wu + 2 * (sw or 0) + 0.3, 0.1, hd, TRIM)
        M.box(top + ey * 0.1 + n * (hd * 0.6) / 2, ex, ey, n, wu + 2 * (sw or 0) + 0.18, 0.1, hd * 0.6, TRIM)
        for sgn in (-1, 1):   # its consoles
            M.box(top - ey * 0.16 + ex * sgn * (wu / 2 + (sw or 0) + 0.05) + n * hd * 0.4, ex, ey, n, 0.09, 0.28, hd * 0.8, TRIM)
    if kind == 'louvre':
        _quad(M, [p00 + d, p10 + d, p11 + d, p01 + d], n, WALL)
        k = max(2, int(wv / 0.14))
        for i in range(k):
            M.box(p00 + ex * (wu / 2) + ey * (wv * (i + 0.5) / k) + d * 0.45, ex, ey, n, wu, 0.035, depth * 0.7, TRIM)
        return 0
    if kind == 'garage':
        _quad(M, [p00 + d, p10 + d, p11 + d, p01 + d], n, GARAGE)
        M.box(c - ey * (wv / 2 - 0.04), ex, ey, n, wu, 0.08, fd, FRAMEM)
        return 0
    want_room = rooms and opts.get('room', True) and kind in ROOM_DEPTH
    glass = (lambda lit: PANE) if want_room else (lambda lit: lit if lit is not None else GLASS)
    if want_room:
        if opts.get('lit') is False:
            lit_mat = None
        back = (ROOM0 + (lit_mat - LIT0)) if lit_mat is not None else ROOMDARK
        rkw = {'depth': opts.get('room_depth'), 'dots': opts.get('dots', 0), 'rnd': rnd, 'margin': opts.get('room_margin', 0.25)}
    if kind == 'door':
        # a panelled door, its upper third glazed (the hall lit behind it when the original's doorway is lit)
        split = p00 + (p01 - p00) * 0.68
        split1 = p10 + (p11 - p10) * 0.68
        _quad(M, [p00 + d, p10 + d, split1 + d, split + d], n, DOOR)
        _quad(M, [split + d, split1 + d, p11 + d, p01 + d], n, glass(lit_mat))
        if want_room:
            _room(M, split + d, split1 + d, p11 + d, p01 + d, n, 'door', back, rooms, **rkw)
        M.box(c, ex, ey, n, FRAME * 0.7, wv, fd, FRAMEM)
        return 1
    _quad(M, [p00 + d, p10 + d, p11 + d, p01 + d], n, glass(lit_mat))
    if want_room:
        _room(M, p00 + d, p10 + d, p11 + d, p01 + d, n, kind, back, rooms, **rkw)
    fw = FRAME if kind != 'ribbon' else 0.05
    M.box(c - ey * (wv / 2 - fw / 2), ex, ey, n, wu, fw, fd, FRAMEM)
    M.box(c + ey * (wv / 2 - fw / 2), ex, ey, n, wu, fw, fd, FRAMEM)
    M.box(c - ex * (wu / 2 - fw / 2), ex, ey, n, fw, wv, fd, FRAMEM)
    M.box(c + ex * (wu / 2 - fw / 2), ex, ey, n, fw, wv, fd, FRAMEM)
    if opts.get('mull', True):
        step = {'win': 0.9, 'shop': 1.6, 'ribbon': 1.5}[kind]
        nm = int(wu / step)
        for k in range(nm):
            M.box(c + ex * (wu * ((k + 1) / (nm + 1) - 0.5)), ex, ey, n, fw * 0.8, wv, fd, FRAMEM)
        if kind == 'win' and wv > 1.3:   # a sash: the meeting rail two fifths down
            M.box(c + ey * (wv * 0.1), ex, ey, n, wu, fw * 0.8, fd, FRAMEM)
    if kind in ('win', 'shop'):
        M.box((p00 + p10) / 2 - ey * 0.04 + n * 0.03, ex, ey, n, wu + 0.12, 0.07, DEPTH * 0.3 + 0.06, TRIM)
    return 1


def ashlar_elements(tex):
    """a stone wall's blocks, read off its texture: the courses between its dark joint rows, the blocks in each course between its
    dark joint columns (in 0..W; the block across the mirror line once); each block a stone standing out of the mortar"""
    h, w = tex.shape[:2]
    lum = tex[..., :3] @ LUM
    med = float(np.median(lum))
    rowj = lum.mean(1) < med * 0.93
    cuts = [0] + [r for r in range(1, h) if rowj[r] and not rowj[r - 1]] + [h]
    els = []
    for a, b in zip(cuts[:-1], cuts[1:]):
        rows = slice(a, b)
        col = lum[rows].mean(0)
        cj = col < float(np.median(col)) * 0.9
        xs = [x for x in range(1, w) if cj[x] and not cj[x - 1]]
        r0, r1 = a + 0.5, b - 0.5
        edges = [0] + xs
        for x0, x1 in zip(edges, edges[1:] + [2 * w - edges[-1]]):
            if x1 - x0 > 1.5:
                els.append(('box', x0 + 0.5, x1 - 0.5, r0, r1, 0.06))
    return els


def build_struct(name, ob, key, tex, eye, mats, seed=0, street=None):
    """the new face(s) for the piece ob from its structural spec; None if its texture has none"""
    st = STRUCT.get(key)
    if st is None:
        return None
    H, W = tex.shape[0], tex.shape[1]
    els = ribbon_elements(tex) if st.get('ribbons') else (ashlar_elements(tex) if st.get('ashlar') else st['elements'])
    rnd = random.Random(seed)
    rooms = len(mats) > PANE
    lumt = tex[..., :3] @ LUM

    def lit_of(x0, x1, r0, r1):
        """the original's window there: lit (a material index, varied a little) or dark (None); some flipped for variety"""
        on = float(np.mean(region(tex, x0, x1, r0, r1) @ LUM)) > 0.38
        if rnd.random() < 0.15:
            on = not on
        elif not on and rnd.random() < LIT_MORE:   # (more rooms lit than the original's few: the street reads lived in)
            on = True
        return (LIT0 + rnd.randrange(3)) if on else None

    M = Mesh()
    nwin = 0
    spans = []   # (first vertex, outward normal) per face: each face set back after (set_back)
    for gi, g in enumerate(face_groups(ob)):
        v_start = len(M.v)
        O, T, B, n = g['O'], g['T'], g['B'], g['n']
        hull = convex_hull(g['uv'])
        if len(hull) < 3:
            continue
        world = lambda u, v: O + T * u + B * v
        cw = world(sum(p[0] for p in hull) / len(hull), sum(p[1] for p in hull) / len(hull))
        if n.dot(eye - cw) < 0:
            n = -n
        n = street_side(street, gi, n)
        spans.append((v_start, n.copy(), cw.copy(), both_sides(street, gi)))
        umin, umax = min(p[0] for p in hull), max(p[0] for p in hull)
        vmin, vmax = min(p[1] for p in hull), max(p[1] for p in hull)
        up = Vector((0, 0, 1))
        openings, bays, boxes, strips = [], [], [], []
        for j in range(math.floor(vmin), math.ceil(vmax)):
            if j % 2:
                continue   # (a mirrored storey tile upside down: wall only)
            vr = lambda r, j=j: j + 1 - r / H
            for el in els:
                if el[0] in ('cornice', 'band'):
                    strips.append((el[0], vr(el[2]), vr(el[1]), min(el[3], PROJ)))
                    continue
            for i in range(math.floor(umin / 2) - 1, math.ceil(umax / 2) + 1):
                ux = lambda x, i=i: 2 * i + x / W
                for el in els:
                    kind = el[0]
                    if kind in ('cornice', 'band'):
                        continue
                    x0, x1 = el[1], (el[4] if kind == 'bay' else el[2])
                    copies = [(x0, x1, False)] + ([(2 * W - x1, 2 * W - x0, True)] if x1 <= W else [])
                    for a0, a1, mir in copies:
                        if kind == 'bay':
                            _, bx0, bf0, bf1, bx1, r0, r1, depth, storeys, bbands = el
                            depth = min(depth, PROJ)
                            rect = (ux(bx0), vr(r1), ux(bx1), vr(r0))
                            item = ('bay', rect, (ux(bf0), ux(bf1)), depth, storeys, bbands, (bx0, bf0, bf1, bx1), vr)
                        elif kind == 'ribbon':
                            rect = (max(ux(a0), umin), vr(el[4]), min(ux(a1), umax), vr(el[3]))
                            item = (kind, rect, el)
                        else:
                            r0, r1 = el[3], el[4]
                            rect = (ux(a0), vr(r1), ux(a1), vr(r0))
                            item = (kind, rect, el)
                        corners = ((rect[0], rect[1]), (rect[2], rect[1]), (rect[2], rect[3]), (rect[0], rect[3]))
                        if kind == 'ribbon':
                            if rect[2] - rect[0] < 0.05:
                                continue
                            pc = clip(hull, rect)
                            if len(pc) < 3:
                                continue
                            us = [p[0] for p in pc]
                            rect = (min(us) + 0.01, rect[1], max(us) - 0.01, rect[3])
                            corners = ((rect[0], rect[1]), (rect[2], rect[1]), (rect[2], rect[3]), (rect[0], rect[3]))
                            item = (kind, rect, el)
                        if kind == 'bay' and not all(inside(hull, p) for p in corners):
                            # a bay the face cuts: from the face's top or foot, the bay shortened to what is inside it (its
                            # storeys that fit); across a side edge, its windows set flat in the wall
                            pc = clip(hull, rect)
                            vs_ = [p[1] for p in pc]
                            us_ = [p[0] for p in pc]
                            if pc and min(us_) <= rect[0] + 1e-3 and max(us_) >= rect[2] - 1e-3:
                                v_lo, v_hi = max(rect[1], min(vs_)), min(rect[3], max(vs_))
                                cut = (rect[0], v_lo, rect[2], v_hi)
                                cc = ((cut[0], cut[1]), (cut[2], cut[1]), (cut[2], cut[3]), (cut[0], cut[3]))
                                st_in = [sr for sr in storeys if v_lo - 1e-6 <= vr(sr[1]) and vr(sr[0]) <= v_hi + 1e-6]
                                if all(inside(hull, p) for p in cc) and st_in and (v_hi - v_lo) > 0.15:
                                    bays.append(('bay', cut, item[2], depth, st_in, [bb for bb in bbands if v_lo <= vr(bb[1]) and vr(bb[0]) <= v_hi], item[6], vr))
                                    continue
                            for (sr0, sr1) in storeys:
                                for wx0, wx1 in ((bx0 + 1, bf0 - 1), (bf0 + 1, bf1 - 1), (bf1 + 1, bx1 - 1)):
                                    wr = (ux(wx0), vr(sr1), ux(wx1), vr(sr0))
                                    if all(inside(hull, p) for p in ((wr[0], wr[1]), (wr[2], wr[1]), (wr[2], wr[3]), (wr[0], wr[3]))):
                                        openings.append(('win', wr, ('win', wx0, wx1, sr0, sr1)))
                            continue
                        if not all(inside(hull, p) for p in corners) and kind in ('box', 'pilaster', 'frame', 'column', 'studs'):
                            # (a pier, column or surround the face cuts: what of it is on the face)
                            rc_ = (max(rect[0], umin), max(min(rect[1], rect[3]), vmin), min(rect[2], umax), min(max(rect[1], rect[3]), vmax))
                            if rc_[2] - rc_[0] > 0.02 and rc_[3] - rc_[1] > 0.05 and all(inside(hull, p) for p in ((rc_[0], rc_[1]), (rc_[2], rc_[1]), (rc_[2], rc_[3]), (rc_[0], rc_[3]))):
                                boxes.append((kind, (rc_[0], rc_[3], rc_[2], rc_[1]) if rect[1] > rect[3] else rc_, el))
                            continue
                        if not all(inside(hull, p) for p in corners):
                            continue
                        if kind == 'bay':
                            bays.append(item)
                        elif kind in ('box', 'pilaster', 'frame', 'column', 'studs'):
                            boxes.append(item)
                        else:
                            openings.append(item)
        # (the wall behind a bay is open: the bay's faces close it, and its windows' rooms reach back into the house)
        _wall_cells(M, hull, world, n, [o[1] for o in openings] + [(b_[1][0], min(b_[1][1], b_[1][3]), b_[1][2], max(b_[1][1], b_[1][3])) for b_ in bays], umin, umax, vmin, vmax)
        for kind, rect, el in openings:
            u0, v0, u1, v1 = rect
            x0, x1 = el[1], el[2]
            r0, r1 = (el[3], el[4])
            lm = lit_of(x0, x1, r0, r1) if kind not in ('garage', 'louvre') else None
            if kind == 'shop' and lm is None and rnd.random() < 0.6:
                lm = LIT0 + 1
            lo_v, hi_v = (v0, v1) if world(0, v0).z < world(0, v1).z else (v1, v0)
            opts = dict(el[-1]) if isinstance(el[-1], dict) else {}
            # (the face is a shell: a room reaches no further back than the opening is from the face's side edge)
            edge_m = min(u0 - umin, umax - u1) * T.length
            opts['room_depth'] = max(0.3, min(ROOM_DEPTH.get(kind, 1.8), edge_m - 0.15))
            opts['room_margin'] = min(0.25, max(0.02, edge_m - 0.05))
            nwin += _unit(M, world(u0, lo_v), world(u1, lo_v), world(u1, hi_v), world(u0, hi_v), n, kind, lm, rnd, opts, rooms)
        for kind, rect, el in boxes:
            u0, v0, u1, v1 = rect
            depth = min(el[5], PROJ)
            pa, pb = world(u0, v0), world(u1, v0)
            hgt = (world(u0, v1) - pa).length
            ex = (pb - pa).normalized()
            cc = (world(u0, v0) + world(u1, v1)) / 2
            wd = (pb - pa).length
            if kind == 'frame':   # a raised surround: its four sides, 0.2 m wide
                fw_ = min(0.2, wd / 4)
                for dx, dy, sx_, sy_ in ((0, hgt / 2 - fw_ / 2, wd, fw_), (0, -hgt / 2 + fw_ / 2, wd, fw_), (wd / 2 - fw_ / 2, 0, fw_, hgt), (-wd / 2 + fw_ / 2, 0, fw_, hgt)):
                    M.box(cc + ex * dx + up * dy * (1 if world(u0, v1).z > world(u0, v0).z else -1) + n * depth / 2, ex, up, n, sx_, sy_, depth, TRIM)
            elif kind == 'column':   # a round shaft (16 sides) half out of the wall, a base and a capital
                r_ = min(wd / 2, depth)
                z0_, z1_ = min(world(u0, v0).z, world(u0, v1).z), max(world(u0, v0).z, world(u0, v1).z)
                axis = Vector((cc.x, cc.y, 0)) + n * (depth - r_)
                ring = lambda z, rr: [axis + Vector((0, 0, z)) + (ex * math.cos(t) + n * math.sin(t)) * rr for t in [math.pi * k / 16 * 2 for k in range(16)]]
                lo_r, hi_r = ring(z0_ + 0.25, r_), ring(z1_ - 0.25, r_)
                for k in range(16):
                    _quad(M, [lo_r[k], lo_r[(k + 1) % 16], hi_r[(k + 1) % 16], hi_r[k]], (lo_r[k] + lo_r[(k + 1) % 16]) / 2 - axis - Vector((0, 0, z0_ + 0.25)), TRIM)
                for zc in (z0_ + 0.125, z1_ - 0.125):
                    M.box(Vector((axis.x, axis.y, zc)) + n * 0.02, ex, up, n, 2 * r_ + 0.12, 0.25, 2 * r_ + 0.04, TRIM)
            elif kind == 'studs':   # a rail of rivet heads, one every 0.14 m
                for k_ in range(max(1, int(wd / 0.14))):
                    M.box(pa + ex * (0.07 + 0.14 * k_) + (cc - (pa + pb) / 2) + n * depth / 2, ex, up, n, 0.045, 0.045, depth, TRIM)
            else:
                M.box(cc + n * depth / 2, ex, up, n, wd, hgt, depth, TRIM)
        for _, rect, (uf0, uf1), depth, storeys, bbands, xs4, vr in bays:
            u0, v0, u1, v1 = rect
            mid = world((u0 + u1) / 2, v0)
            pts = lambda v: [world(u0, v), world(uf0, v) + n * depth, world(uf1, v) + n * depth, world(u1, v)]
            lo, hi = pts(v0), pts(v1)
            for f in range(3):
                a, b_ = lo[f], lo[f + 1]
                fo = (b_ - a).cross(up).normalized()
                if fo.dot(((a + b_) / 2) - mid - n * depth * 0.4) < 0:
                    fo = -fo
                P = lambda s, v, a=a, b_=b_: a + (b_ - a) * s + B * (v - v0)
                # the face's openings: one window per storey, inset (side faces narrower)
                inset = 0.16 if f != 1 else 0.07
                xa, xb = (xs4[0], xs4[1]) if f == 0 else ((xs4[1], xs4[2]) if f == 1 else (xs4[2], xs4[3]))
                rects = []
                for (r0, r1) in storeys:
                    rects.append((inset, vr(r1), 1 - inset, vr(r0), lit_of(xa, xb, r0, r1)))
                # the face's wall: cells between the windows (in its own s, v)
                ss = sorted(set([0.0, 1.0] + [r[0] for r in rects] + [r[2] for r in rects]))
                ys = sorted(set([v0, v1] + [r[1] for r in rects] + [r[3] for r in rects]))
                for ia in range(len(ss) - 1):
                    for ib in range(len(ys) - 1):
                        cs, cv = (ss[ia] + ss[ia + 1]) / 2, (ys[ib] + ys[ib + 1]) / 2
                        if any(r[0] < cs < r[2] and r[1] < cv < r[3] for r in rects):
                            continue
                        _quad(M, [P(ss[ia], ys[ib]), P(ss[ia + 1], ys[ib]), P(ss[ia + 1], ys[ib + 1]), P(ss[ia], ys[ib + 1])], fo, WALL)
                for s0, va, s1, vb, lm in rects:
                    if P(0, va).z > P(0, vb).z:
                        va, vb = vb, va
                    nwin += _unit(M, P(s0, va), P(s1, va), P(s1, vb), P(s0, vb), fo, 'win', lm, rnd,
                                  {'room_depth': max(0.3, min(ROOM_DEPTH['win'], min(u0 - umin, umax - u1) * T.length - 0.15)), 'room_margin': 0.05}, rooms)
                for (r0, r1) in bbands:
                    pa, pb = P(0, vr(r0)), P(1, vr(r0))
                    hgt = (P(0, vr(r1)) - pa).length
                    ex = (pb - pa).normalized()
                    M.box((P(0, vr(r0)) + P(1, vr(r1))) / 2 + fo * 0.05, ex, up, fo, (pb - pa).length + 0.06, hgt, 0.1, TRIM)
            # the bay's roof (a slab, a little proud) and its foot: a corbel tapering back into the wall under it
            top, foot = (lo, hi) if lo[0].z > hi[0].z else (hi, lo)
            _quad(M, [p + up * 0.1 for p in top], up, TRIM)
            for f in range(3):
                _quad(M, [top[f], top[f + 1], top[f + 1] + up * 0.1, top[f] + up * 0.1], (top[f] + top[f + 1]) / 2 - mid, TRIM)
            # the corbel: from the bay's foot down and back into the wall, 18 texel rows below it (as the original's shading)
            w0 = foot[0]
            drop = B.length * 18.0 / H
            onwall = [q - n * n.dot(q - w0) - up * drop for q in foot]
            for f in range(3):
                _quad(M, [foot[f], foot[f + 1], onwall[f + 1], onwall[f]], (foot[f] + foot[f + 1]) / 2 - mid - up, TRIM)
        # cornices and bands across the face (each its extent at that height, clipped to the face)
        for kind, va, vb, depth in strips:
            if vb <= vmin + 1e-4 or va >= vmax - 1e-4:
                continue
            pc = clip(hull, (umin, va, umax, vb))
            if len(pc) < 3:
                continue
            us = [p[0] for p in pc]
            lo_v = va if world(0, va).z < world(0, vb).z else vb
            hi_v = vb if lo_v == va else va
            pa, pb = world(min(us), lo_v), world(max(us), lo_v)
            hgt = (world(0, hi_v) - world(0, lo_v)).length
            ex = (pb - pa).normalized()
            if kind == 'band':
                M.box((pa + pb) / 2 + up * hgt / 2 + n * depth / 2, ex, up, n, (pb - pa).length + 0.1, max(0.06, hgt), depth, TRIM)
            else:
                # a cornice: a deep top slab, a cove under it, a frieze board; brackets under the slab
                M.box((pa + pb) / 2 + up * (hgt * 0.85) + n * depth / 2, ex, up, n, (pb - pa).length + 0.3, hgt * 0.3, depth, TRIM)
                M.box((pa + pb) / 2 + up * (hgt * 0.55) + n * depth * 0.3, ex, up, n, (pb - pa).length + 0.15, hgt * 0.3, depth * 0.6, TRIM)
                M.box((pa + pb) / 2 + up * (hgt * 0.2) + n * 0.04, ex, up, n, (pb - pa).length + 0.05, hgt * 0.4, 0.08, TRIM)
                L = (pb - pa).length
                nb = max(2, int(L / 0.9))
                for k in range(nb + 1):
                    q = pa + ex * (L * k / nb) + up * (hgt * 0.5)
                    M.box(q + n * depth * 0.4, ex, up, n, 0.12, hgt * 0.4, depth * 0.8, TRIM)
    if not M.f:
        return None
    set_back(M, spans)
    return M.to_mesh(name, mats), nwin
