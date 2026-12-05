"""tools/rebuild/contact_fit.py -- the rebuilt stretch's drivable surfaces laid on the game's collision surface (a step of the export:
oneframe_export.py runs it on its output; it can also run alone on an export folder). View only: the collision and the cars are the
game's; this moves what is drawn onto what the wheels stand on, so a car's tyres meet the road render2 draws.

  python3 -I tools/rebuild/contact_fit.py EXPORT_DIR [--report OUT.json] [--force]

EXPORT_DIR holds track4_stretch.gltf / .bin (render2's scene). Rewrites them in place (asset.extras.contact_fit records it; a second run
does nothing without --force). Needs numpy, scipy and the game's road resource (tools/parity/common.Road).

The surfaces a car drives on, by material (the export's class names, oneframe_export.CLASS):
  base    road_asphalt, kerb_stone (its up-facing faces), pavement, pavement_b, pavement_c, plaza, grass: in that order of precedence,
          each up-facing triangle (in x, z) less what a surface before it already covers at the same level (the N64's overlapping road
          pieces drew two or more surfaces a few millimetres apart: a depth fight); then cut along the game's drivable collision polys
          (types other than 5, 6, 15) under it and every piece laid on its poly's plane, where that plane is within REACH of the drawn
          surface (where the game has no such ground the triangle keeps its own heights). The pieces keep the triangle's vertex
          attributes (uv, lightmap uv, normal) at their x, z: the texture and the baked light stay where they were
  paint   cut_paint_yellow (the road's paint, a copy of the road's triangles 3 mm up): cut exactly as its road triangle, laid at the
          same height (no lift: render2 draws a cut_* material depth biased toward the eye, render2/shaders/scene.wgsl)
  decal   rail_steel, slot_dark (the cable car's rails and slot, strips in the road): cut along the collision polys and laid on them,
          marked extras.r2_decal (render2 biases them toward the eye like the paint)
  steps   where a piece's edge runs along a collision poly's edge and the ground across it is lower (a kerb's face in the collision),
          a vertical face down to it in the piece's own material (the drawn kerb's face is where the N64 put it, up to a few cm off)
Other triangles of these materials (the kerb's faces) and every other primitive are left as they are.
"""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))
import common as P  # noqa: E402  (tools/parity/common: the road resource, glTF accessors, game <-> glTF space)

VERSION = 1
REACH = 0.45            # m: a drawn surface this close to a collision poly's plane is laid on it
ROAD_REACH = 0.05       # m: the road and its paint are laid only on a poly this close to them: where the collision steps up under the
                        # N64's road (its ramp up to a kerb, its painted edge line), the road stays as the game drew it (the cars' wheels
                        # meet it there: render2/src/r2_contact.c settles them on what is drawn)
LAYER = 0.25            # m: two drawn surfaces this close where they overlap are one layer (the later one gives way)
STEP_MIN = 0.015        # m: a lower ground across a poly edge by more than this gets a face down to it
EDGE_TOL = 0.1 * 0.3048 # m: the game's wheel query takes a poly for a point within 0.1 ft outside its edge (trk_poly_test: the
                        # squared distance to the edge under 0.01, ft): each poly reaches that far
KERB_FLAT = 0.95        # a kerb_stone face with |normal y| over this is the kerb's top (a base surface); a face between 0.5 and this is
                        # its sloped face down to the road (the N64's gutter ramp): rebuilt as a rounded gutter (gutter), not cut away
GUTTER_BANDS = 8        # the gutter's rounded profile: bands across it
GUTTER_SINK = 0.01      # m: its toe ends this far under the road (it meets the road at an angle, no depth fight along a tangent)
BASE = ['road_asphalt', 'kerb_stone', 'pavement', 'pavement_b', 'pavement_c', 'plaza', 'grass']
PAINT = 'cut_paint_yellow'
DECAL = ['rail_steel', 'slot_dark']
GROUND_REACH = 0.03     # m: any other opaque up-facing face this close to the collision is ground too (a building piece laid flat in the
                        # street, the start's platform): laid like the base surfaces, after them
NOT_GROUND = ('tree', 'bark', 'leaves', 'grass_cards', 'lamp', 'glass', '_lit', 'sign', 'chevron', 'chainlink', 'hazard')
EPS = 1e-9
# CONTACT_FIT_PROBE=x,z (glTF metres): print every piece laid over that point (which triangle, which collision poly)
_pr = os.environ.get('CONTACT_FIT_PROBE')
PROBE = None if not _pr else np.array([[float(_pr.split(',')[0]) + dx, float(_pr.split(',')[1]) + dz] for dx, dz in ((-0.005, -0.005), (0.005, -0.005), (0.005, 0.005), (-0.005, 0.005))])


# ---------------------------------------------------------------- 2D convex polygons (x, z), counter-clockwise

def area2(p):
    x, z = p[:, 0], p[:, 1]
    return float(np.dot(x, np.roll(z, -1)) - np.dot(np.roll(x, -1), z))


def ccw(p):
    return p if area2(p) >= 0 else p[::-1].copy()


def clip_half(poly, a, b, keep_left=True):
    """the part of a convex polygon left of the line a -> b (right with keep_left False)"""
    if len(poly) == 0:
        return poly
    d = b - a
    s = d[0] * (poly[:, 1] - a[1]) - d[1] * (poly[:, 0] - a[0])
    if not keep_left:
        s = -s
    scale = max(1.0, float(np.abs(d).max()))
    inside = s >= -1e-9 * scale
    if inside.all():
        return poly
    if not inside.any():
        return poly[:0]
    out = []
    n = len(poly)
    for i in range(n):
        j = (i + 1) % n
        if inside[i]:
            out.append(poly[i])
        if inside[i] != inside[j]:
            t = s[i] / (s[i] - s[j])
            out.append(poly[i] + t * (poly[j] - poly[i]))
    out = np.array(out)
    return out if len(out) >= 3 and abs(area2(out)) > 1e-8 else poly[:0]


def clip_convex(poly, clip):
    for k in range(len(clip)):
        poly = clip_half(poly, clip[k], clip[(k + 1) % len(clip)])
        if not len(poly):
            break
    return poly


def subtract_convex(poly, clip):
    """poly less a convex clip polygon: convex pieces"""
    pieces, cur = [], poly
    for k in range(len(clip)):
        a, b = clip[k], clip[(k + 1) % len(clip)]
        out = clip_half(cur, a, b, keep_left=False)
        if len(out):
            pieces.append(out)
        cur = clip_half(cur, a, b)
        if not len(cur):
            break
    return pieces


def grow(p, r):
    """a convex counter-clockwise polygon with every edge moved out by r (its corners mitred)"""
    n = len(p)
    lines = []
    for k in range(n):
        a, b = p[k], p[(k + 1) % n]
        d = b - a
        L = np.hypot(*d)
        if L < 1e-9:
            continue
        o = np.array([d[1], -d[0]]) / L * r
        lines.append((a + o, d))
    out = []
    for k in range(len(lines)):
        (p1, d1), (p2, d2) = lines[k - 1], lines[k]
        den = d1[0] * d2[1] - d1[1] * d2[0]
        if abs(den) < 1e-12:
            out.append(p2)
            continue
        t = ((p2[0] - p1[0]) * d2[1] - (p2[1] - p1[1]) * d2[0]) / den
        out.append(p1 + t * d1)
    return np.array(out)


def bbox(p):
    return np.r_[p.min(0), p.max(0)]


# ---------------------------------------------------------------- the collision polys (glTF metres)

class Collision:
    def __init__(self, space):
        road = P.Road()
        self.polys, self.planes, self.boxes, self.ids, self.smooth = [], [], [], [], []
        for i, p in enumerate(road.polys):
            if road.type[i] in (5, 6, 15) or len(p) < 3:
                continue
            g = space.gltf(np.asarray(p, np.float64))
            xz = ccw(g[:, [0, 2]])
            if abs(area2(xz)) < 1e-6:
                continue
            c = g.mean(0)
            u, s, vt = np.linalg.svd(g - c)
            n = vt[-1] * (1 if vt[-1][1] > 0 else -1)
            if n[1] < 0.2:   # (a steep one: not ground)
                continue
            self.polys.append(grow(xz, EDGE_TOL))   # (as far as the game's query takes it)
            self.planes.append((c, n))
            self.boxes.append(bbox(self.polys[-1]))
            self.ids.append(i)
            self.smooth.append(bool(int(road.flags[i]) & 0x1000))
        self.boxes = np.array(self.boxes)
        self._above = {}
        print('CONTACT_FIT collision polys', len(self.polys))

    def height(self, k, xz):
        c, n = self.planes[k]
        xz = np.atleast_2d(xz)
        return c[1] - (n[0] * (xz[:, 0] - c[0]) + n[2] * (xz[:, 1] - c[2])) / n[1]

    def near(self, box):
        b = self.boxes
        return np.flatnonzero(~((b[:, 2] < box[0]) | (box[2] < b[:, 0]) | (b[:, 3] < box[1]) | (box[3] < b[:, 1])))

    def above(self, a, b):
        """-1 when poly a lies over poly b where the two overlap (the game's wheel query takes the higher), 1 under, 0 apart or level"""
        key = (a, b)
        if key not in self._above:
            ov = clip_convex(self.polys[a], self.polys[b])
            if not len(ov):
                r = 0
            else:
                c = ov.mean(0, keepdims=True)
                dh = self.height(a, c)[0] - self.height(b, c)[0]
                r = 0 if abs(dh) < 0.01 else -1 if dh > 0 else 1   # (neighbours meeting at the same height: no order)
            self._above[key], self._above[(b, a)] = r, -r
        return self._above[key]

    def top_down(self, ks):
        """polys in an order where each comes before every poly it lies over (a partial order: disjoint polys do not compare)"""
        left, out = list(ks), []
        while left:
            for i, a in enumerate(left):
                if not any(self.above(b, a) < 0 for b in left if b != a):
                    out.append(left.pop(i))
                    break
            else:   # (a cycle: the rest as they come)
                out += left
                break
        return out

    def contains(self, k, pt, tol=1e-7):
        p = self.polys[k]
        d = np.roll(p, -1, 0) - p
        s = d[:, 0] * (pt[1] - p[:, 1]) - d[:, 1] * (pt[0] - p[:, 0])
        return bool((s >= -tol).all())


# ---------------------------------------------------------------- the glTF

def world_matrices(g):
    M = {}
    scene = g['scenes'][g.get('scene', 0)]
    stack = [(i, np.eye(4)) for i in scene['nodes']]
    while stack:
        i, Pm = stack.pop()
        n = g['nodes'][i]
        W = Pm @ P._trs(n)
        M[i] = W
        for c in n.get('children', []):
            stack.append((c, W))
    return M


def tri_plane_y(T, xz):
    """the height of the plane through triangle T (3, 3) at points xz (n, 2)"""
    a, b, c = T
    n = np.cross(b - a, c - a)
    if abs(n[1]) < 1e-12:
        return np.full(len(xz), np.nan)
    return a[1] - (n[0] * (xz[:, 0] - a[0]) + n[2] * (xz[:, 1] - a[2])) / n[1]


def bary(T2, pts):
    """barycentric coordinates of x, z points in a triangle's x, z projection"""
    a, b, c = T2
    v0, v1 = b - a, c - a
    d = v0[0] * v1[1] - v0[1] * v1[0]
    w = pts - a
    l1 = (w[:, 0] * v1[1] - w[:, 1] * v1[0]) / d
    l2 = (v0[0] * w[:, 1] - v0[1] * w[:, 0]) / d
    return np.stack([1 - l1 - l2, l1, l2], 1)


class Prim:
    def __init__(self, g, bins, node, M, mi, pi):
        self.node, self.M, self.mi, self.pi = node, M, mi, pi
        self.p = g['meshes'][mi]['primitives'][pi]
        self.mat = g['materials'][self.p['material']]['name']
        self.attrs = {k: P._accessor(g, bins, a) for k, a in self.p['attributes'].items()}
        self.idx = P._accessor(g, bins, self.p['indices']).astype(np.int64).ravel().reshape(-1, 3)
        pos = self.attrs['POSITION']
        self.world = (np.c_[pos, np.ones(len(pos))] @ M.T)[:, :3]
        self.Minv = np.linalg.inv(M)
        self.N3inv = M[:3, :3].T   # (world normal = inverse transpose of M times local: local = M^T times world, up to length)
        T = self.world[self.idx]
        nrm = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
        ln = np.linalg.norm(nrm, axis=1)
        self.top = np.abs(nrm[:, 1]) > 0.5 * np.maximum(ln, 1e-12)
        self.out_tris = []    # (attribute dict of 3 vertices) per new triangle

    def emit(self, verts):
        self.out_tris.append(verts)


def vertices_at(prim, t, xz, heights):
    """vertex attribute dicts of triangle t of prim at x, z points (its attributes interpolated there), world y = heights"""
    T = prim.world[prim.idx[t]]
    B = bary(T[:, [0, 2]], xz)
    vs = []
    for k in range(len(xz)):
        v = {name: B[k] @ arr[prim.idx[t]] for name, arr in prim.attrs.items() if name != 'POSITION'}
        v['POSITION_W'] = np.array([xz[k][0], heights[k], xz[k][1]])
        vs.append(v)
    return vs


def piece_vertices(prim, t, poly, heights):
    """a convex piece of triangle t of prim as a fan of triangles, in the triangle's own winding"""
    T = prim.world[prim.idx[t]]
    vs = vertices_at(prim, t, poly, heights)
    flip = (area2(T[:, [0, 2]]) < 0)
    tris = []
    for k in range(1, len(vs) - 1):
        tri = [vs[0], vs[k], vs[k + 1]]
        tris.append(tri[::-1] if flip else tri)
    return tris


def lay(prim, t, poly, col, steps, reach=REACH):
    """a convex piece of a drawn triangle cut along the collision polys under it and laid on them; the rest at its own heights. Where
    two of them overlap (a pavement's poly over the road's, 15 cm up) the higher takes the ground, as the game's wheel query does"""
    T = prim.world[prim.idx[t]]
    cands = []
    for k in col.near(bbox(poly)):
        cp = clip_convex(poly, col.polys[k])
        if not len(cp):
            continue
        pts = np.r_[cp, cp.mean(0, keepdims=True)]   # (anywhere on it: a long sloped kerb piece meets the ground at one end)
        if np.abs(col.height(k, pts) - tri_plane_y(T, pts)).min() > reach:
            continue
        cands.append(k)
    rest = [poly]
    pieces = []
    for k in col.top_down(cands):
        nr = []
        for r in rest:
            cp = clip_convex(r, col.polys[k])
            if len(cp):
                pieces.append((cp, k))
            nr += subtract_convex(r, col.polys[k])
        rest = nr
    out = 0
    if PROBE is not None:
        for cp, k in pieces:
            if len(clip_convex(cp, PROBE)):
                print('PROBE', prim.mat, prim.node, t, 'poly', col.ids[k], 'y', float(col.height(k, PROBE.mean(0, keepdims=True))[0]))
        for r in rest:
            if len(clip_convex(r, PROBE)):
                print('PROBE', prim.mat, prim.node, t, 'kept at its own height')
    for cp, k in pieces:
        if col.smooth[k]:
            # a poly the game smooths over its road segments (flag 0x1000: trk_road_smooth, the road's crown and shear): its ground is
            # curved, not the poly's plane; the piece is cut on a fixed 0.5 m grid (the same lines for every piece: no cracks) and each
            # corner takes the game's own height there (deferred: one query for all, smooth_finish)
            lo, hi = cp.min(0), cp.max(0)
            for gx in np.arange(np.floor(lo[0] / SMOOTH_CELL), np.ceil(hi[0] / SMOOTH_CELL)) * SMOOTH_CELL:
                for gz in np.arange(np.floor(lo[1] / SMOOTH_CELL), np.ceil(hi[1] / SMOOTH_CELL)) * SMOOTH_CELL:
                    cell = np.array([[gx, gz], [gx + SMOOTH_CELL, gz], [gx + SMOOTH_CELL, gz + SMOOTH_CELL], [gx, gz + SMOOTH_CELL]])
                    sub = clip_convex(cp, cell)
                    if len(sub):
                        SMOOTH_PENDING.append((prim, t, sub, k))
        else:
            h = col.height(k, cp)
            for tri in piece_vertices(prim, t, cp, h):
                prim.emit(tri)
        out += 1
        if steps is not None:
            steps.append((prim, t, cp, k))
    for r in rest:
        for tri in piece_vertices(prim, t, r, tri_plane_y(T, r)):
            prim.emit(tri)
    return out, len(rest)


SMOOTH_CELL = 0.5
STEP_HEIGHTS = []
SMOOTH_PENDING = []


def smooth_finish(col, space):
    """the pieces on smoothed polys: every corner at the game's own ground height (its wheel query), the poly's plane where it
    answers with another poly"""
    if not SMOOTH_PENDING:
        return 0
    pts = np.concatenate([sub for _, _, sub, _ in SMOOTH_PENDING])
    ks = np.concatenate([[k] * len(sub) for _, _, sub, k in SMOOTH_PENDING])
    plane = np.array([col.height(k, p[None])[0] for k, p in zip(ks, pts)])
    game = space.game(np.c_[pts[:, 0], plane, pts[:, 1]])
    q = P.game_ground(game + np.array([0, 0.3, 0]))
    gy = space.gltf(np.c_[game[:, 0], q['y'], game[:, 2]])[:, 1]
    smooth_ids = {col.ids[k] for k in range(len(col.ids)) if col.smooth[k]}
    ok = q['hit'] & np.isin(q['poly'], list(smooth_ids)) & (np.abs(gy - plane) < 0.15)
    h = np.where(ok, gy, plane)
    i = 0
    for prim, t, sub, k in SMOOTH_PENDING:
        for tri in piece_vertices(prim, t, sub, h[i:i + len(sub)]):
            prim.emit(tri)
        i += len(sub)
    print('CONTACT_FIT smoothed ground', len(SMOOTH_PENDING), 'pieces,', int(ok.sum()), 'of', len(pts), 'corners at the game\'s height')
    return len(SMOOTH_PENDING)


class KerbFaces:
    """the drawn kerb's own faces (kerb_stone triangles that are not up-facing): a step face takes its material and its texture's
    projection from the nearest of them, so a kerb reads as kerb, not as the road's asphalt turned up"""
    def __init__(self, prims):
        self.items = []
        for pr in prims:
            if pr.mat != 'kerb_stone':
                continue
            for t in np.flatnonzero(~pr.top):
                self.items.append((pr, t))
        self.cen = np.array([pr.world[pr.idx[t]].mean(0) for pr, t in self.items]) if self.items else np.zeros((0, 3))

    def near(self, p, lim=0.6):
        if not len(self.cen):
            return None
        d = np.linalg.norm(self.cen[:, [0, 2]] - p[None, [0, 2]], axis=1)
        i = int(np.argmin(d))
        return self.items[i] if d[i] < lim else None


def vertices_on_face(prim, t, pts):
    """vertex attribute dicts of triangle t of prim at 3D points (projected onto its plane; its attributes extrapolated affinely)"""
    T = prim.world[prim.idx[t]]
    e1, e2 = T[1] - T[0], T[2] - T[0]
    G = np.array([[e1 @ e1, e1 @ e2], [e1 @ e2, e2 @ e2]])
    vs = []
    for p in pts:
        r = p - T[0]
        l1, l2 = np.linalg.solve(G + np.eye(2) * 1e-12, np.array([r @ e1, r @ e2]))
        B = np.array([1 - l1 - l2, l1, l2])
        v = {name: B @ arr[prim.idx[t]] for name, arr in prim.attrs.items() if name != 'POSITION'}
        v['POSITION_W'] = np.asarray(p, float)
        vs.append(v)
    return vs


def add_steps(steps, col, kerbs=None):
    """vertical faces where a laid piece's edge runs along its collision poly's edge and the ground across it is lower"""
    n = 0
    for prim, t, cp, k in steps:
        poly = col.polys[k]
        m = len(cp)
        for e in range(m):
            a, b = cp[e], cp[(e + 1) % m]
            on = None
            for q in range(len(poly)):
                p0, p1 = poly[q], poly[(q + 1) % len(poly)]
                d = p1 - p0
                L = np.hypot(*d)
                if L < 1e-9:
                    continue
                da = abs(d[0] * (a[1] - p0[1]) - d[1] * (a[0] - p0[0])) / L
                db = abs(d[0] * (b[1] - p0[1]) - d[1] * (b[0] - p0[0])) / L
                if da < 1e-4 and db < 1e-4:
                    on = q
                    break
            if on is None:
                continue
            ed = b - a
            le = np.hypot(*ed)
            if le < 1e-3:
                continue
            outn = np.array([ed[1], -ed[0]]) / le     # (the piece is counter-clockwise: its outside is to the right)
            mid = (a + b) / 2 + outn * 0.02
            ya, yb = col.height(k, np.array([a, b]))
            # the ground across: the highest poly there (the game's wheel query's), if it is lower than this one by a kerb's height
            lower, best = None, -np.inf
            for j in col.near(np.r_[mid - 1e-3, mid + 1e-3]):
                if j == k or not col.contains(j, mid, 1e-6):
                    continue
                yj = col.height(j, np.array([a, b]))
                if yj.mean() > best and yj.mean() < max(ya, yb) + 1.0:
                    best, lower = yj.mean(), yj
            if lower is not None and not ((ya - lower[0] > STEP_MIN or yb - lower[1] > STEP_MIN) and ya - lower[0] < 1.0 and yb - lower[1] < 1.0):
                lower = None
            if lower is None:
                continue
            nrm3 = np.array([outn[0], 0.0, outn[1]])
            P3 = [np.array([a[0], ya, a[1]]), np.array([b[0], yb, b[1]]), np.array([a[0], lower[0], a[1]]), np.array([b[0], lower[1], b[1]])]
            kf = kerbs.near((P3[0] + P3[1]) / 2) if kerbs is not None else None
            target = prim
            if kf is not None:
                target = kf[0]
                ta, tb, qa, qb = vertices_on_face(kf[0], kf[1], P3)
            else:
                ta, tb = vertices_at(prim, t, np.array([a, b]), np.array([ya, yb]))
                qa, qb = vertices_at(prim, t, np.array([a, b]), lower)
            for w in (qa, qb, ta, tb):
                w['NORMAL_W'] = nrm3   # (the face's own normal, outward)
            # outward-facing quad: seen from outside (the lower side), counter-clockwise
            STEP_HEIGHTS.append((prim.mat, float(max(ya - lower[0], yb - lower[1])), float(a[0]), float(a[1])))
            target.emit([ta, qa, qb])
            target.emit([ta, qb, tb])
            n += 1
    return n


def slope_of(T):
    """|normal y| of triangle T (world, 3 x 3)"""
    n = np.cross(T[1] - T[0], T[2] - T[0])
    return abs(n[1]) / max(np.linalg.norm(n), 1e-12)


def gutter(items, col):
    """the kerb's sloped faces down to the road (the N64's ramp from the road up to the kerb's top: the gutter the original draws, a
    rounded channel and the kerb's face) as a rounded profile. A corner of the face is its top when the game's collision under it has
    ground more than 4 cm lower (the road beside the kerb), else its toe; across the face u runs 0 at the toe to 1 at the top. Each
    triangle is cut in GUTTER_BANDS bands across u and every corner lifted from the road under it (the lowest collision poly under the
    face's corners, linear between them) by
    the kerb's height (its top corners' height over the road) times smoothstep(u) (3u^2 - 2u^3: level into the road at the toe, a
    concave channel, then a rounded edge onto the kerb's top), the toe sunk GUTTER_SINK under the road; its normal the profile's own (it
    reads lit like the original's gutter, not a dark band). A face with no ground under it, or all top or all toe, keeps its plane. The
    face's material, texture and baked light stay (its attributes at each corner)."""
    def road_under(p, y):
        best = np.inf
        for k in col.near(np.r_[p - 1e-3, p + 1e-3]):
            if col.contains(k, p):
                h = col.height(k, p[None])[0]
                if y - 0.5 < h < y + 0.05 and h < best:
                    best = h
        return best
    n = 0
    for prim, t in items:
        T = prim.world[prim.idx[t]]
        prim.replaced[t] = True
        xz = T[:, [0, 2]]
        lows = np.array([road_under(xz[v], T[v, 1]) for v in range(3)])
        top = np.isfinite(lows) & (T[:, 1] - lows > 0.04)
        flip = (area2(xz) < 0)
        if not np.isfinite(lows).all() or top.all() or not top.any():
            for tr in piece_vertices(prim, t, ccw(xz.copy()), tri_plane_y(T, ccw(xz.copy()))):
                prim.emit(tr)
            continue
        Hv = np.where(top, T[:, 1] - lows, 0.0)

        def bary_at(pts):
            return bary(xz, np.atleast_2d(pts))

        def u_at(pts):
            return bary_at(pts) @ top.astype(float)

        def y_at(pts):
            pts = np.atleast_2d(pts)
            B = bary_at(pts)
            u = np.clip(B @ top.astype(float), 0, 1)
            wt = B * top
            H = (wt @ Hv) / np.maximum(wt.sum(1), 1e-9)
            low = B @ lows                              # (the road under its corners, between them linear: no seams)
            return low + H * (3 * u * u - 2 * u ** 3) - GUTTER_SINK * (1 - u) ** 2
        # u's gradient over x, z (u is linear over the triangle)
        c0 = xz.mean(0)
        gu = np.array([(u_at(c0 + [1e-3, 0]) - u_at(c0 - [1e-3, 0]))[0], (u_at(c0 + [0, 1e-3]) - u_at(c0 - [0, 1e-3]))[0]]) / 2e-3
        ln = np.hypot(*gu)
        if ln < 1e-6:
            continue
        d = gu / ln
        base = u_at(c0)[0] - c0 @ gu                    # u(p) = base + p . gu
        tri = ccw(xz.copy())
        for b in range(GUTTER_BANDS):
            lo = (b / GUTTER_BANDS - base) / ln
            hi = ((b + 1) / GUTTER_BANDS - base) / ln
            band = cut_between(tri, d, lo, hi)
            if len(band) < 3 or abs(area2(band)) < 1e-10:
                continue
            y = y_at(band)
            vs = vertices_at(prim, t, band, y)
            e = 0.01
            for k, v in enumerate(vs):
                q = band[k]
                gx = (y_at(q + [e, 0])[0] - y_at(q - [e, 0])[0]) / (2 * e)
                gz = (y_at(q + [0, e])[0] - y_at(q - [0, e])[0]) / (2 * e)
                nv = np.array([-gx, 1.0, -gz])
                nrm = np.cross(T[1] - T[0], T[2] - T[0])
                v['NORMAL_W'] = nv / np.linalg.norm(nv) * (1 if nrm[1] > 0 else -1)
            for k in range(1, len(vs) - 1):
                tr = [vs[0], vs[k], vs[k + 1]]
                prim.emit(tr[::-1] if flip else tr)
            n += 1
    return n


def cut_between(poly, d, lo, hi):
    """the part of convex poly (x, z) where lo <= p . d <= hi"""
    out = poly
    for sgn, c in ((1, lo), (-1, hi)):
        if not len(out):
            break
        v = out @ d * sgn - c * sgn
        res = []
        m = len(out)
        for i in range(m):
            a, b, va, vb = out[i], out[(i + 1) % m], v[i], v[(i + 1) % m]
            if va >= 0:
                res.append(a)
            if (va >= 0) != (vb >= 0):
                res.append(a + (b - a) * (va / (va - vb)))
        out = np.array(res) if res else np.zeros((0, 2))
    return out


# ---------------------------------------------------------------- writing

def write(g, bins, prims, path_gltf):
    """the changed primitives' new vertices and indices; the buffer compacted (the old views of changed primitives dropped)"""
    blob = bytearray(bins[0])
    def add_view(arr, target):
        data = arr.tobytes()
        while len(blob) % 4:
            blob.append(0)
        off = len(blob)
        blob.extend(data)
        g['bufferViews'].append({'buffer': 0, 'byteOffset': off, 'byteLength': len(data), 'target': target})
        return len(g['bufferViews']) - 1
    def add_acc(arr, typ, ctype, target, minmax=False):
        v = add_view(arr, target)
        a = {'bufferView': v, 'componentType': ctype, 'count': int(len(arr)), 'type': typ}
        if minmax:
            a['min'] = arr.min(0).astype(float).tolist()
            a['max'] = arr.max(0).astype(float).tolist()
        g['accessors'].append(a)
        return len(g['accessors']) - 1
    for prim in prims:
        if not prim.replaced.any() and not prim.out_tris:
            continue
        names = list(prim.attrs)
        cols = {n: [] for n in names}
        # the triangles left as they were (not top, or not handled)
        for t in np.flatnonzero(~prim.replaced):
            for vi in prim.idx[t]:
                for n in names:
                    cols[n].append(prim.attrs[n][vi])
        for tri in prim.out_tris:
            for v in tri:
                w = v['POSITION_W']
                loc = (prim.Minv @ np.r_[w, 1.0])[:3]
                for n in names:
                    if n == 'POSITION':
                        cols[n].append(loc)
                    elif n == 'NORMAL':
                        nl = prim.N3inv @ v['NORMAL_W'] if 'NORMAL_W' in v else v['NORMAL']
                        ln = np.linalg.norm(nl)
                        cols[n].append(nl / ln if ln > 1e-12 else np.array([0, 1.0, 0]))
                    else:
                        cols[n].append(v[n])
        nv = len(cols['POSITION'])
        if nv == 0:   # (all of it given way to the surfaces before it: one degenerate triangle keeps the primitive valid, drawing nothing)
            for n in names:
                cols[n] = [prim.attrs[n][prim.idx[0, 0]]] * 3
            nv = 3
        # indexed: each distinct vertex (all its attributes the same) once
        arrs = [np.asarray(cols[n], np.float32) for n in names]
        allv = np.ascontiguousarray(np.concatenate(arrs, 1))
        uniq, inv = np.unique(allv.view(np.dtype((np.void, allv.dtype.itemsize * allv.shape[1]))).ravel(), return_inverse=True)
        first = np.full(len(uniq), -1, np.int64)
        first[inv[::-1]] = np.arange(len(inv))[::-1]
        nu = len(uniq)
        for n, arr in zip(names, arrs):
            arr = arr[first]
            typ = {1: 'SCALAR', 2: 'VEC2', 3: 'VEC3', 4: 'VEC4'}[arr.shape[1]]
            prim.p['attributes'][n] = add_acc(arr, typ, 5126, 34962, minmax=(n == 'POSITION'))
        ind = inv.astype(np.uint32 if nu > 65535 else np.uint16)
        prim.p['indices'] = add_acc(ind, 'SCALAR', 5125 if nu > 65535 else 5123, 34963)
    # compact: only the accessors the meshes use (the changed primitives' old ones go), only the views those and the images use
    keep_acc = sorted({a for m in g['meshes'] for pr in m['primitives'] for a in list(pr['attributes'].values()) + ([pr['indices']] if 'indices' in pr else [])})
    amap = {a: i for i, a in enumerate(keep_acc)}
    g['accessors'] = [g['accessors'][a] for a in keep_acc]
    for m in g['meshes']:
        for pr in m['primitives']:
            pr['attributes'] = {k: amap[v] for k, v in pr['attributes'].items()}
            if 'indices' in pr:
                pr['indices'] = amap[pr['indices']]
    used = sorted({a['bufferView'] for a in g['accessors'] if 'bufferView' in a} | {im['bufferView'] for im in g.get('images', []) if 'bufferView' in im})
    out = bytearray()
    remap = {}
    for v in used:
        bv = g['bufferViews'][v]
        while len(out) % 4:
            out.append(0)
        o = bv.get('byteOffset', 0)
        data = blob[o:o + bv['byteLength']]
        nb = dict(bv)
        nb['byteOffset'] = len(out)
        out.extend(data)
        remap[v] = len(remap)
        g.setdefault('_views', []).append(nb)
    g['bufferViews'] = g.pop('_views')
    for a in g['accessors']:
        if 'bufferView' in a:
            a['bufferView'] = remap[a['bufferView']]
    for im in g.get('images', []):
        if 'bufferView' in im:
            im['bufferView'] = remap[im['bufferView']]
    g['buffers'][0]['byteLength'] = len(out)
    with open(os.path.join(os.path.dirname(path_gltf), g['buffers'][0]['uri']), 'wb') as f:
        f.write(out)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    d = args[0]
    report = sys.argv[sys.argv.index('--report') + 1] if '--report' in sys.argv else None
    path = os.path.join(d, 'track4_stretch.gltf')
    g = json.load(open(path))
    if g.get('asset', {}).get('extras', {}).get('contact_fit') and '--force' not in sys.argv:
        print('CONTACT_FIT already applied', g['asset']['extras']['contact_fit'])
        return
    bins = [open(os.path.join(d, b['uri']), 'rb').read() for b in g['buffers']]
    origin = g.get('asset', {}).get('extras', {}).get('origin_game_feet') or P.layout()['origin']
    space = P.Space(origin)
    col = Collision(space)
    Ms = world_matrices(g)
    prims = []
    for ni, n in enumerate(g['nodes']):
        if 'mesh' not in n or ni not in Ms:
            continue
        for pi, p in enumerate(g['meshes'][n['mesh']]['primitives']):
            name = g['materials'][p['material']]['name'] if 'material' in p else ''
            if name in BASE or name == PAINT or name in DECAL:
                prims.append(Prim(g, bins, ni, Ms[ni], n['mesh'], pi))
    for pr in prims:
        pr.replaced = np.zeros(len(pr.idx), bool)
    stats = {'base_triangles': 0, 'pieces_laid': 0, 'pieces_kept': 0, 'overlap_cut': 0, 'paint_triangles': 0, 'paint_unmatched': 0,
             'decal_triangles': 0, 'steps': 0}
    steps = []
    # base surfaces in precedence order: each less what earlier ones cover at the same level
    covered, cboxes = [], np.zeros((0, 4))   # (xz poly, box, source triangle world (3, 3)); their boxes
    road_pieces = {}   # road (prim index, tri) -> its pieces after the overlap cut
    gutters = []   # (prim, triangle): the kerb's sloped faces down to the road
    for cls in BASE:
        for ip, pr in enumerate(prims):
            if pr.mat != cls:
                continue
            for t in np.flatnonzero(pr.top):
                T = pr.world[pr.idx[t]]
                if cls == 'kerb_stone' and slope_of(T) < KERB_FLAT:
                    gutters.append((pr, t))
                    continue
                tri = ccw(T[:, [0, 2]].copy())
                bx = bbox(tri)
                pieces = [tri]
                hits = np.flatnonzero(~((cboxes[:, 2] < bx[0]) | (bx[2] < cboxes[:, 0]) | (cboxes[:, 3] < bx[1]) | (bx[3] < cboxes[:, 1]))) if len(cboxes) else []
                for h in hits:
                    cxz, cb, CT = covered[h]
                    nxt = []
                    for pc in pieces:
                        inter = clip_convex(pc, cxz)
                        if not len(inter):
                            nxt.append(pc)
                            continue
                        cen = inter.mean(0, keepdims=True)
                        if abs(tri_plane_y(T, cen)[0] - tri_plane_y(CT, cen)[0]) > LAYER:
                            nxt.append(pc)
                            continue
                        nxt += subtract_convex(pc, cxz)
                        stats['overlap_cut'] += 1
                    pieces = nxt
                if PROBE is not None and len(clip_convex(tri, PROBE)):
                    print('PROBE base', pr.mat, pr.node, t, 'pieces after overlaps', len(pieces), 'over the point', sum(len(clip_convex(pc, PROBE)) > 0 for pc in pieces))
                covered.append((tri, bx, T))
                cboxes = np.vstack([cboxes, bx[None]])
                pr.replaced[t] = True
                stats['base_triangles'] += 1
                if cls == 'road_asphalt':
                    road_pieces[(ip, t)] = pieces
                for pc in pieces:
                    a, b = lay(pr, t, pc, col, steps, reach=ROAD_REACH if cls == 'road_asphalt' else REACH)
                    stats['pieces_laid'] += a
                    stats['pieces_kept'] += b
    # any other opaque face lying on the drivable ground within GROUND_REACH (after the base surfaces, less what they cover)
    extra = 0
    for ni, n in enumerate(g['nodes']):
        if 'mesh' not in n or ni not in Ms:
            continue
        for pi, p in enumerate(g['meshes'][n['mesh']]['primitives']):
            m = g['materials'][p['material']] if 'material' in p else {}
            name = m.get('name', '')
            if name in BASE or name == PAINT or name in DECAL or m.get('alphaMode') in ('MASK', 'BLEND') or any(w in name for w in NOT_GROUND):
                continue
            pr = Prim(g, bins, ni, Ms[ni], n['mesh'], pi)
            pr.replaced = np.zeros(len(pr.idx), bool)
            used = False
            for t in np.flatnonzero(pr.top):
                T = pr.world[pr.idx[t]]
                cen = T.mean(0)
                ks = [k for k in col.near(np.r_[cen[[0, 2]], cen[[0, 2]]]) if col.contains(k, cen[[0, 2]])]
                if not ks or min(abs(col.height(k, cen[None, [0, 2]])[0] - cen[1]) for k in ks) > GROUND_REACH:
                    continue
                tri = ccw(T[:, [0, 2]].copy())
                bx = bbox(tri)
                pieces = [tri]
                hits = np.flatnonzero(~((cboxes[:, 2] < bx[0]) | (bx[2] < cboxes[:, 0]) | (cboxes[:, 3] < bx[1]) | (bx[3] < cboxes[:, 1])))
                for h in hits:
                    cxz, cb, CT = covered[h]
                    nxt = []
                    for pc in pieces:
                        inter = clip_convex(pc, cxz)
                        cc = inter.mean(0, keepdims=True) if len(inter) else None
                        if cc is None or abs(tri_plane_y(T, cc)[0] - tri_plane_y(CT, cc)[0]) > LAYER:
                            nxt.append(pc)
                        else:
                            nxt += subtract_convex(pc, cxz)
                    pieces = nxt
                pr.replaced[t] = True
                used = True
                extra += 1
                for pc in pieces:
                    lay(pr, t, pc, col, None, reach=GROUND_REACH)
            if used:
                prims.append(pr)
    stats['other_ground_triangles'] = extra
    # the paint: each triangle as its road triangle (the same x, z) was cut
    road_index = {}
    for (ip, t), pcs in road_pieces.items():
        c = prims[ip].world[prims[ip].idx[t]].mean(0)
        road_index.setdefault((round(c[0], 1), round(c[2], 1)), []).append((ip, t, c))
    for pr in prims:
        if pr.mat != PAINT:
            continue
        for t in range(len(pr.idx)):
            T = pr.world[pr.idx[t]]
            c = T.mean(0)
            best = None
            for dx in (-0.1, 0.0, 0.1):
                for dz in (-0.1, 0.0, 0.1):
                    for ip, rt, rc in road_index.get((round(c[0] + dx, 1), round(c[2] + dz, 1)), []):
                        dd = np.linalg.norm(rc[[0, 2]] - c[[0, 2]])
                        if dd < 0.02 and (best is None or dd < best[0]):
                            best = (dd, ip, rt)
            pr.replaced[t] = True
            stats['paint_triangles'] += 1
            if best is None:
                stats['paint_unmatched'] += 1
                lay(pr, t, ccw(T[:, [0, 2]].copy()), col, None)
                continue
            for pc in road_pieces[(best[1], best[2])]:
                lay(pr, t, pc, col, None, reach=ROAD_REACH)
    # the rails and the slot: laid on the collision, drawn as decals
    for pr in prims:
        if pr.mat not in DECAL:
            continue
        for t in np.flatnonzero(pr.top):
            T = pr.world[pr.idx[t]]
            pr.replaced[t] = True
            stats['decal_triangles'] += 1
            lay(pr, t, ccw(T[:, [0, 2]].copy()), col, None)
    stats['smoothed_pieces'] = smooth_finish(col, space)
    stats['steps'] = add_steps(steps, col, KerbFaces(prims))
    stats['gutter_triangles'] = gutter(gutters, col)
    for m in g['materials']:
        if m.get('name') in DECAL:
            m.setdefault('extras', {})['r2_decal'] = 1
    write(g, bins, prims, path)
    g.setdefault('asset', {}).setdefault('extras', {})['contact_fit'] = {'version': VERSION, 'tool': 'tools/rebuild/contact_fit.py', **stats}
    json.dump(g, open(path, 'w'), indent=1)
    print('CONTACT_FIT', json.dumps(stats))
    if report:
        json.dump(stats, open(report, 'w'), indent=1)


if __name__ == '__main__':
    main()
