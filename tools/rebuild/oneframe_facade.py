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
        self.v, self.f, self.m = [], [], []

    def poly(self, pts, mi):
        k = len(self.v)
        self.v += [tuple(p) for p in pts]
        self.f.append(tuple(range(k, k + len(pts))))
        self.m.append(mi)

    def box(self, c, ax, ay, az, sx, sy, sz, mi):
        """an oriented box: centre c, unit axes, full sizes"""
        X, Y, Z = ax * (sx / 2), ay * (sy / 2), az * (sz / 2)
        p = lambda a, b, d: c + X * a + Y * b + Z * d
        for q in ([(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)], [(1, 1, -1), (-1, 1, -1), (-1, 1, 1), (1, 1, 1)],
                  [(-1, 1, -1), (-1, -1, -1), (-1, -1, 1), (-1, 1, 1)], [(1, -1, -1), (1, 1, -1), (1, 1, 1), (1, -1, 1)],
                  [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)], [(-1, 1, -1), (1, 1, -1), (1, -1, -1), (-1, -1, -1)]):
            self.poly([p(*t) for t in q], mi)


def build(name, ob, sp, eye, mats, seed=0, mirror=True):
    """the new face(s) for the piece ob from its facade spec sp: one mesh, material slots per mats (wall, glass, lit_a, lit_b,
    lit_c, frame, ledge)"""
    W, H = sp['w'], sp['h']
    rnd = random.Random(seed)
    M = Mesh()
    WALL, GLASS, LIT0, FRAMEM, LEDGE = 0, 1, 2, 5, 6
    for g in face_groups(ob):
        O, T, B, n = g['O'], g['T'], g['B'], g['n']
        hull = convex_hull(g['uv'])
        if len(hull) < 3:
            continue
        c_uv = (sum(p[0] for p in hull) / len(hull), sum(p[1] for p in hull) / len(hull))
        world = lambda u, v: O + T * u + B * v
        cw = world(*c_uv)
        if n.dot(eye - cw) < 0:
            n = -n                                   # out: toward the street (the camera's side)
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
        # the wall: the face minus the windows (a grid of cells on the window edges, each clipped to the face)
        xs = sorted(set([umin, umax] + [r[0] for r in inner] + [r[2] for r in inner]))
        ys = sorted(set([vmin, vmax] + [r[1] for r in inner] + [r[3] for r in inner]))
        xi = {x: i for i, x in enumerate(xs)}
        yi = {y: i for i, y in enumerate(ys)}
        win = set()
        for r in inner:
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
                    if (pts[1] - pts[0]).cross(pts[2] - pts[0]).dot(n) < 0:
                        pts.reverse()
                    M.poly(pts, WALL)
                ia = ja + 1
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
            if (gl[1] - gl[0]).cross(gl[2] - gl[0]).dot(n) < 0:
                gl.reverse()
            M.poly(gl, (LIT0 + rnd.randrange(3)) if lit else GLASS)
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
    me = bpy.data.meshes.new(name)
    me.from_pydata(M.v, [], M.f)
    for m in mats:
        me.materials.append(m)
    for poly, mi in zip(me.polygons, M.m):
        poly.material_index = mi
    me.validate()
    me.update()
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


def materials(key, sp, pbr, art):
    """wall, glass, lit a/b/c, frame, ledge for one original facade"""
    kind = wall_kind(sp)
    tid, tile = WALLS[kind]
    mean = tex_mean(f'{art}/{tid}_albedo.png')
    srgb2lin = lambda c: np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    target = srgb2lin(np.array(sp['wall']))
    tint = tuple(float(x) for x in np.clip(target / np.maximum(mean, 1e-3), 0, 4))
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
