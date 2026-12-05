#!/usr/bin/env python3
"""tools/remaster/ui_blender/ui_meshes.py -- smooth replacements for the menus' UI models, game-textured GLBs.

  ui_meshes.py --meshes DIR --out PACK/local/models [--json DIR] [--segments 128]

Reads ui_models.py's json of each N64 model (DIR/<NAME>.json) and builds the same shape with round outlines:

- AB_BUTTONG1, the A / B ball: a dome over y 0..45, 218 units in radius (the N64's 15-sided one, rings at y 16, 31, 41). The
  profile is a Catmull-Rom curve through the N64 rings, mirrored at y = 0 so the rim meets the menu plane at a right angle and
  flat at the top; --segments around, 32 rings.
- BUTTONG1, BUTTON_S0G1 .. BUTTON_S8G1, the pills: a stadium plate whose rim (radius 272, y -80..50) stands above its inner
  face (radius 210, y -64..35) on both sides, as the N64's; the N64 ends are 8 straight sides from 0 to 81 degrees, here
  semicircles of --segments / 2 sides on the same centres (x = +-(half width - 272) and +-(inner tip - 210)).
- CURSORG1, the coin: the N64's profile (faces at y 87 and -35 out to radius 243, chamfers to the rim at radius 320, y 0..52)
  turned with --segments sides; the four corners of the profile are rounded (radius 10).
ARROW_FGG1 / ARROW_BGG1 are flat quads already: nothing to do.

Texture coordinates. Every N64 model here maps its texture as a plane: s and t are linear in x and z (fitted from the N64
vertices; largest error 0.09 texel), the pills' s in |x| (the left half mirrored; the wider pills stretch the middle, so s is
the N64's own piecewise-linear map of |x|). The new vertices take the same maps, so the game's texture lies where the N64 puts
it and the outlines only get rounder. TEXCOORD_0 is s, t in texels; the material says it samples tile 0
(extras.rhle_n64_tile), so the renderer draws the game's texture load of the call (the BUTTON / BUTTON_SELECT switch of a
flipping pill, A1 or B1 on the ball) with the call's state: references/remaster-car-models.md "Wheels", RHLEModels.swift.

Winding as the N64's: cross(b - a, c - a) points into the solid (game axes). Positions are model units (the call's matrix
places them), so the size, pivot and orientation are the N64's and the cursor's spin and the pills' flip work unchanged.
The pills' walls (the band between their two rims) sample the rows above the pill instead (WALL_S, WALL_T): the wall on the
pill's high-t side takes a light row, the one on its low-t side a dark row, the ends going from one to the other, as the N64's
pills show them (a pale band over each blue pill, a dark one under the title pill and over the selected pill: ui_pieces.py).

--json DIR also writes DIR/<NAME>.json ({"name", "parts": [{"part", "positions", "st", "normals", "indices"}]}) for the Blender
scripts. The models are made from measurements of the game's; they go to the pack's local/ folder (committed).
"""
import argparse
import json
import math
import os
import struct

TILE = 0


# ------------------------------------------------------------------ N64 measurements

def load(path):
    return json.load(open(path))


def vertices(m):
    return [(tuple(p), tuple(st)) for t in m['triangles'] for p, st in zip(t['p'], t['st'])]


def solve(rows, rhs):
    """least squares by the normal equations (small systems)"""
    n = len(rows[0])
    a = [[sum(r[i] * r[j] for r in rows) for j in range(n)] for i in range(n)]
    b = [sum(r[i] * v for r, v in zip(rows, rhs)) for i in range(n)]
    for i in range(n):                       # Gaussian elimination with partial pivoting
        p = max(range(i, n), key=lambda k: abs(a[k][i]))
        a[i], a[p], b[i], b[p] = a[p], a[i], b[p], b[i]
        if abs(a[i][i]) < 1e-12:
            continue
        for k in range(i + 1, n):
            f = a[k][i] / a[i][i]
            for j in range(i, n):
                a[k][j] -= f * a[i][j]
            b[k] -= f * b[i]
    x = [0.0] * n
    for i in reversed(range(n)):
        x[i] = (b[i] - sum(a[i][j] * x[j] for j in range(i + 1, n))) / a[i][i] if abs(a[i][i]) > 1e-12 else 0.0
    return x


def planar_map(m):
    """(s, t) = linear in (x, y, z): the N64 model's texture plane; returns f(p) -> (s, t) and the largest error"""
    vs = vertices(m)
    rows = [(p[0], p[1], p[2], 1.0) for p, _ in vs]
    cs = [solve(rows, [st[k] for _, st in vs]) for k in range(2)]

    def f(p):
        return tuple(c[0] * p[0] + c[1] * p[1] + c[2] * p[2] + c[3] for c in cs)
    err = max(abs(f(p)[k] - st[k]) for p, st in vs for k in range(2))
    return f, err


def pill_map(m):
    """the pills: s piecewise linear in |x| (the N64's own knots), t linear in (y, z)"""
    vs = vertices(m)
    knots = {}
    for p, st in vs:
        knots.setdefault(abs(p[0]), []).append(st[0])
    xs = sorted(knots)
    ss = [sum(knots[x]) / len(knots[x]) for x in xs]
    # keep only the knots where the slope changes (the map is linear between them)
    keep = [0]
    for i in range(1, len(xs) - 1):
        a = (ss[i] - ss[keep[-1]]) / (xs[i] - xs[keep[-1]])
        b = (ss[i + 1] - ss[i]) / (xs[i + 1] - xs[i])
        if abs(a - b) > 1e-4:
            keep.append(i)
    keep.append(len(xs) - 1)
    kx, ks = [xs[i] for i in keep], [ss[i] for i in keep]
    rows = [(p[1], p[2], 1.0) for p, _ in vs]
    ct = solve(rows, [st[1] for _, st in vs])

    def s_of(ax):
        if ax <= kx[0]:
            return ks[0] + (ax - kx[0]) * (ks[1] - ks[0]) / (kx[1] - kx[0])
        for i in range(1, len(kx)):
            if ax <= kx[i]:
                return ks[i - 1] + (ax - kx[i - 1]) * (ks[i] - ks[i - 1]) / (kx[i] - kx[i - 1])
        return ks[-1] + (ax - kx[-1]) * (ks[-1] - ks[-2]) / (kx[-1] - kx[-2])

    def f(p):
        return (s_of(abs(p[0])), ct[0] * p[1] + ct[1] * p[2] + ct[2])
    err = max(abs(f(p)[k] - st[k]) for p, st in vs for k in range(2))
    return f, err, kx


# ------------------------------------------------------------------ geometry

class Part:
    def __init__(self, name):
        self.name, self.positions, self.normals, self.indices = name, [], [], []

    def vertex(self, p, n):
        self.positions.append(tuple(float(c) for c in p))
        self.normals.append(n)
        return len(self.positions) - 1

    def tri(self, a, b, c, outward):
        """a triangle wound as the N64's: cross(b - a, c - a) . outward < 0"""
        pa, pb, pc = self.positions[a], self.positions[b], self.positions[c]
        u = [pb[i] - pa[i] for i in range(3)]
        v = [pc[i] - pa[i] for i in range(3)]
        cr = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
        if sum(cr[i] * outward[i] for i in range(3)) > 0:
            b, c = c, b
        self.indices += [a, b, c]

    def quad(self, a, b, c, d, outward):
        """a b c d around"""
        self.tri(a, b, c, outward)
        self.tri(a, c, d, outward)


def unit(v):
    n = math.sqrt(sum(c * c for c in v)) or 1.0
    return tuple(c / n for c in v)


def catmull_rom(points, steps):
    """a centripetal-free (uniform) Catmull-Rom through points[1:-1]; points[0] / [-1] are the end controls"""
    out = []
    for i in range(1, len(points) - 2):
        p0, p1, p2, p3 = points[i - 1], points[i], points[i + 1], points[i + 2]
        for k in range(steps):
            t = k / steps
            t2, t3 = t * t, t * t * t
            out.append(tuple(0.5 * ((2 * p1[j]) + (-p0[j] + p2[j]) * t + (2 * p0[j] - 5 * p1[j] + 4 * p2[j] - p3[j]) * t2
                                    + (-p0[j] + 3 * p1[j] - 3 * p2[j] + p3[j]) * t3) for j in range(2)))
    out.append(points[-2])
    return out


def revolve(part, profile, segments, centre_y):
    """a surface of revolution about the y axis: profile [(r, y)] in order; outward = away from (0, centre_y, 0)"""
    rings = []
    for r, y in profile:
        ring = []
        for k in range(segments):
            a = 2 * math.pi * k / segments
            p = (r * math.cos(a), y, r * math.sin(a))
            ring.append(part.vertex(p, unit((p[0], p[1] - centre_y, p[2]))))
            if r < 1e-6:
                ring = [ring[0]] * segments   # the pole: one vertex
                break
        rings.append(ring)
    for i in range(len(rings) - 1):
        a_ring, b_ring = rings[i], rings[i + 1]
        for k in range(segments):
            k1 = (k + 1) % segments
            a, b, c, d = a_ring[k], a_ring[k1], b_ring[k1], b_ring[k]
            cen = [sum(part.positions[v][j] for v in (a, b, c, d)) / 4 for j in range(3)]
            out = (cen[0], cen[1] - centre_y, cen[2])
            if a == b:
                part.tri(a, c, d, out)
            elif c == d:
                part.tri(a, b, c, out)
            else:
                part.quad(a, b, c, d, out)


def ball(m, segments):
    rings = {}
    for p, _ in vertices(m):
        rings.setdefault(p[1], []).append(math.hypot(p[0], p[2]))
    prof = sorted(((sum(v) / len(v), y) for y, v in rings.items()), key=lambda ry: ry[1])   # (r, y) from the rim up
    rim_r, rim_y = prof[0]
    top_y = prof[-1][1]
    # mirrored at the rim (y = 0) and at the pole (r = 0): a vertical rim and a flat top
    pts = [(prof[1][0], 2 * rim_y - prof[1][1])] + prof + [(-prof[-2][0], prof[-2][1])]
    curve = catmull_rom(pts, 8)
    part = Part('ball')
    revolve(part, curve, segments, (rim_y + top_y) * 0.2)
    return [part]


def coin(m, segments, fillet=10.0):
    ys = sorted({p[1] for p, _ in vertices(m)})
    rs = {}
    for p, _ in vertices(m):
        rs.setdefault(p[1], []).append(math.hypot(p[0], p[2]))
    r = {y: sum(v) / len(v) for y, v in rs.items()}
    y_bot, y_lo, y_hi, y_top = ys
    corners = [(0.0, y_top), (r[y_top], y_top), (r[y_hi], y_hi), (r[y_lo], y_lo), (r[y_bot], y_bot), (0.0, y_bot)]
    prof = [corners[0]]
    for i in range(1, len(corners) - 1):        # each inner corner rounded: a quadratic Bezier between points fillet away
        p0, p1, p2 = corners[i - 1], corners[i], corners[i + 1]
        d0 = math.hypot(p1[0] - p0[0], p1[1] - p0[1])
        d2 = math.hypot(p2[0] - p1[0], p2[1] - p1[1])
        f0, f2 = min(fillet, d0 / 2) / d0, min(fillet, d2 / 2) / d2
        a = (p1[0] + (p0[0] - p1[0]) * f0, p1[1] + (p0[1] - p1[1]) * f0)
        b = (p1[0] + (p2[0] - p1[0]) * f2, p1[1] + (p2[1] - p1[1]) * f2)
        for k in range(7):
            t = k / 6
            prof.append(tuple((1 - t) ** 2 * a[j] + 2 * (1 - t) * t * p1[j] + t * t * b[j] for j in range(2)))
    prof.append(corners[-1])
    part = Part('coin')
    revolve(part, prof, segments, (y_top + y_bot) / 2)
    return [part]


def pill(m, segments, knots):
    vs = [p for p, _ in vertices(m)]
    ys = sorted({p[1] for p in vs})
    y_bot_o, y_bot_i, y_top_i, y_top_o = ys            # -80, -64, 35, 50
    outer = [p for p in vs if p[1] in (y_bot_o, y_top_o)]
    inner = [p for p in vs if p[1] in (y_bot_i, y_top_i)]
    ro, ri = max(abs(p[2]) for p in outer), max(abs(p[2]) for p in inner)
    co, ci = max(abs(p[0]) for p in outer) - ro, max(abs(p[0]) for p in inner) - ri
    half = segments // 2

    def stations(c, r):
        """x stations from the left tip to the right one: the arcs at equal angles, the straight part at the s knots"""
        left = [(-c - r * math.cos(math.pi / 2 * k / (half // 2)), r * math.sin(math.pi / 2 * k / (half // 2)))
                for k in range(half // 2 + 1)]                      # the tip (h 0) to the arc's end (h r)
        mid = sorted({x for x in knots if x < c} | {0.0})
        straight = [(-x, r) for x in sorted(mid, reverse=True) if x > 0] + [(0.0, r)] + [(x, r) for x in mid if x > 0]
        right = [(-x, h) for x, h in reversed(left)]
        return left + straight + right

    so, si = stations(co, ro), stations(ci, ri)
    assert len(so) == len(si)
    parts = []

    def ring(part, st, y, nrm_of):
        """the outline at height y: the top edge (z +h) left to right, then the bottom edge (z -h) right to left; the tips once"""
        top = [part.vertex((x, y, h), nrm_of(x, h, 1)) for x, h in st]
        bottom = [part.vertex((x, y, -h), nrm_of(x, h, -1)) for x, h in reversed(st[1:-1])]
        return top + bottom

    def fill(name, st, y, up):
        part = Part(name)
        n = (0.0, up, 0.0)
        top = [part.vertex((x, y, h), n) for x, h in st]
        bot = [part.vertex((x, y, -h), n) for x, h in st]
        for k in range(len(st) - 1):
            a, b, c, d = top[k], top[k + 1], bot[k + 1], bot[k]
            if st[k][1] < 1e-6:
                part.tri(a, b, c, n)
            elif st[k + 1][1] < 1e-6:
                part.tri(a, b, d, n)
            else:
                part.quad(a, b, c, d, n)
        return part

    def radial(c):
        def f(x, h, side):
            if abs(x) <= c:
                return (0.0, 0.0, float(side))
            return unit((x - math.copysign(c, x), 0.0, side * h))
        return f

    def band(name, st_a, y_a, c_a, st_b, y_b, c_b, outward_of):
        part = Part(name)
        a = ring(part, st_a, y_a, radial(c_a))
        b = ring(part, st_b, y_b, radial(c_b))
        n = len(a)
        for k in range(n):
            k1 = (k + 1) % n
            pa = part.positions[a[k]]
            pb = part.positions[a[k1]]
            mid = ((pa[0] + pb[0]) / 2, 0.0, (pa[2] + pb[2]) / 2)
            part.quad(a[k], a[k1], b[k1], b[k], outward_of(mid))
        return part

    def out_dir(c, up):
        def f(mid):
            x, _, z = mid
            rad = (x - math.copysign(c, x), 0.0, z) if abs(x) > c else (0.0, 0.0, z)
            rad = unit(rad)
            return (rad[0] * up[0], up[1], rad[2] * up[0])
        return f

    parts.append(fill('front', si, y_top_i, 1.0))
    parts.append(band('front rim', si, y_top_i, ci, so, y_top_o, co, out_dir(co, (-1.0, 1.0))))   # faces up and inwards
    parts.append(band('edge', so, y_top_o, co, so, y_bot_o, co, out_dir(co, (1.0, 0.0))))
    parts.append(band('back rim', so, y_bot_o, co, si, y_bot_i, ci, out_dir(co, (-1.0, -1.0))))
    parts.append(fill('back', si, y_bot_i, -1.0))
    return parts


# ------------------------------------------------------------------ output

WALL_S = 32.0            # the pills' walls sample the rows above the pill (t < 9), which the face never shows: ui_pieces.py
WALL_T = (0.5, 7.5)      # paints them light at t 0..1 and dark at t 7..9; a wall vertex on the pill's high-t side takes the first
                         # (light) t, one on the low-t side the second (dark), in between by its own t (the ends)


def write_glb(path, name, parts, st_of):
    blob = bytearray()
    views, accessors, prims = [], [], []

    def add(data, fmt, count, kind, comp, target, minmax=None):
        while len(blob) % 4:
            blob.append(0)
        off = len(blob)
        blob.extend(struct.pack('<%d%s' % (len(data), fmt), *data))
        views.append({'buffer': 0, 'byteOffset': off, 'byteLength': len(blob) - off, 'target': target})
        acc = {'bufferView': len(views) - 1, 'componentType': comp, 'count': count, 'type': kind}
        if minmax:
            acc['min'], acc['max'] = minmax
        accessors.append(acc)
        return len(accessors) - 1

    positions, normals, sts, indices = [], [], [], []
    for p in parts:                     # one primitive: every part samples the same tile
        base = len(positions)
        positions += p.positions
        normals += p.normals
        sts += part_st(p, st_of)
        indices += [base + i for i in p.indices]
    n = len(positions)
    lo = [min(v[i] for v in positions) for i in range(3)]
    hi = [max(v[i] for v in positions) for i in range(3)]
    a_pos = add([c for v in positions for c in v], 'f', n, 'VEC3', 5126, 34962, (lo, hi))
    a_nrm = add([c for v in normals for c in v], 'f', n, 'VEC3', 5126, 34962)
    a_st = add([c for v in sts for c in v], 'f', n, 'VEC2', 5126, 34962)
    a_col = add([1.0, 1.0, 1.0, 1.0] * n, 'f', n, 'VEC4', 5126, 34962)
    big = n > 65535
    a_idx = add(indices, 'I' if big else 'H', len(indices), 'SCALAR', 5125 if big else 5123, 34963)
    doc = {'asset': {'version': '2.0', 'generator': 'tools/remaster/ui_blender/ui_meshes.py'},
           'scene': 0, 'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0, 'name': name}],
           'meshes': [{'name': name, 'primitives': [{'attributes': {'POSITION': a_pos, 'NORMAL': a_nrm, 'TEXCOORD_0': a_st,
                                                                    'COLOR_0': a_col}, 'indices': a_idx, 'material': 0,
                                                     'mode': 4}]}],
           'materials': [{'name': name + ' tile %d' % TILE, 'doubleSided': True,
                          'pbrMetallicRoughness': {'baseColorFactor': [1, 1, 1, 1], 'metallicFactor': 0, 'roughnessFactor': 1},
                          'extras': {'rhle_n64_tile': TILE}}],
           'accessors': accessors, 'bufferViews': views, 'buffers': [{'byteLength': len(blob)}]}
    js = json.dumps(doc, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4)
    while len(blob) % 4:
        blob.append(0)
    out = struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(blob))
    out += struct.pack('<II', len(js), 0x4E4F534A) + js + struct.pack('<II', len(blob), 0x004E4942) + bytes(blob)
    os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
    with open(path, 'wb') as f:
        f.write(out)
    return n, len(indices) // 3


def part_st(part, st_of):
    """the part's texture coordinates: the texture map's, or for a pill's wall a texel of the rows above the pill, light on the
    high-t side and dark on the low-t side (WALL_T)"""
    st = [st_of(q) for q in part.positions]
    if part.name == 'edge':
        ts = [t for _, t in st]
        lo, hi = min(ts), max(ts)
        return [(WALL_S, WALL_T[1] + (WALL_T[0] - WALL_T[1]) * (t - lo) / (hi - lo)) for t in ts]
    return st


PILLS = ['BUTTONG1'] + ['BUTTON_S%dG1' % k for k in range(9)]


def build(name, m, segments):
    if name == 'AB_BUTTONG1':
        f, err = planar_map(m)
        return ball(m, segments), f, err
    if name == 'CURSORG1':
        f, err = planar_map(m)
        return coin(m, segments), f, err
    f, err, knots = pill_map(m)
    return pill(m, segments, knots), f, err


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--meshes', required=True, help="ui_models.py's output folder")
    ap.add_argument('--out', required=True, help='the GLB folder (the pack\'s local/models)')
    ap.add_argument('--json', help='also write the meshes as json here (for the Blender scripts)')
    ap.add_argument('--segments', type=int, default=128)
    a = ap.parse_args()
    for name in ['AB_BUTTONG1', 'CURSORG1'] + PILLS:
        src = os.path.join(a.meshes, name + '.json')
        if not os.path.exists(src):
            continue
        m = load(src)
        parts, st_of, err = build(name, m, a.segments)
        if err > 0.1:
            raise SystemExit(f'error: {name}: the texture map does not fit the N64 vertices (largest error {err:.3f} texel)')
        nv, nt = write_glb(os.path.join(a.out, name + '.glb'), name, parts, st_of)
        if a.json:
            os.makedirs(a.json, exist_ok=True)
            json.dump({'name': name, 'parts': [{'part': p.name, 'positions': p.positions, 'normals': p.normals,
                                                'st': part_st(p, st_of), 'indices': p.indices} for p in parts]},
                      open(os.path.join(a.json, name + '.json'), 'w'))
        print(f'[ui_meshes] {name}: {len(m["triangles"])} N64 triangles -> {nt} ({nv} vertices); texture map error {err:.3f} texel')


if __name__ == '__main__':
    main()
