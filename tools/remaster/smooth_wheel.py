#!/usr/bin/env python3
"""A round replacement for the N64 wheel (WHEELWHEEL1_LOD level 0), textured with the game's own wheel textures.

  smooth_wheel.py [--sides 32] [--shoulder 2.0] [--shoulder-steps 4] [--out Rush2049-Mac/Resources/models/WHEELWHEEL1_LOD_LOD0.glb]

Every car draws the same wheel: a 12-sided disc of 44 triangles, 14 units wide (x -7..7, the axle) and 15 units in radius
(references/cars-and-models.md "The wheel"). Its faces sample a 32x32 hubcap (tile 0, with a mip tile), its tread a 32x8 tread
image (tile 2) of the same texture load; which hubcap is loaded (RIM01..RIM21, the blurred RIMB1..RIMB3 at speed) is up to the
game. This script measures the N64 wheel from its extracted mesh (tools/content/meshes/car_00_mesh.json, the first wheel taken
back to model space with its placement in assets/cars/car_00/report.json) and builds a wheel of the same size with
`--sides` sides and rounded tyre shoulders:

- tread: a cylinder of the N64's mean vertex radius over x in [-(w - b), w - b] (b = --shoulder); s is the N64's affine map of
  x, t the N64's own t at each N64 vertex angle, linear in the angle between them (one tread period per N64 side);
- shoulders: quarter circles of radius b from the tread down to the faces, textured with the tread image (s from x as on the
  tread), so the tread's edge columns wrap over them;
- faces: discs of radius R - b at x = +-w, each point mapped to the hubcap with the N64 face triangle under it (barycentric):
  inside the N64 12-gon the hubcap lies exactly where the N64 draws it.

The GLB keeps the game's textures: its texture coordinates are the N64's s, t in texels (after G_TEXTURE scale), its materials
name the tile they sample in extras.rhle_n64_tile, and the renderer draws each primitive with the render state, tiles and
textures of the call's draw that samples that tile (RHLEModels.swift "Game-textured models"). extras.rhle_high_quality_only on
the asset: the renderer uses the model only with high quality on.

ROM: none (reads the extracted car mesh in the repository; writes a model made from its measurements)
"""
import argparse, json, math, os, struct

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..'))
HUB_TILE, TREAD_TILE = 0, 2        # the wheel stream draws its faces with tile 0 and its tread with tile 2
ST_UNITS = 32.0                    # the mesh's uv are s10.5: texels x 32


def n64_wheel(mesh_path, report_path):
    """The N64 wheel in model space: [(positions[3], st[3] in texels, rgba, tile)] for its 44 triangles."""
    mesh, report = json.load(open(mesh_path)), json.load(open(report_path))
    first = report['body_tris']
    placement = report['wheels'][0]
    rot, origin = placement['rot'], placement['translation']
    # car = model * rot + origin (row vectors): model = (car - origin) * rot^T, rot a rotation
    tris = []
    for tri in mesh['triangles'][first:first + 44]:
        pts = []
        for p in tri['p']:
            d = [p[i] - origin[i] for i in range(3)]
            pts.append(tuple(float(round(sum(d[k] * rot[j][k] for k in range(3)))) for j in range(3)))
        st = [(u / ST_UNITS, v / ST_UNITS) for u, v in tri['uv']]
        tile = HUB_TILE if len({p[0] for p in pts}) == 1 else TREAD_TILE      # a face lies in one x plane
        tris.append((pts, st, tri['c'][0], tile))
    return tris


class Measured:
    """What the smooth wheel takes from the N64 one."""

    def __init__(self, tris):
        self.half_width = max(abs(p[0]) for t in tris for p in t[0])
        ring = {(p[1], p[2]) for t in tris for p in t[0]}
        self.radius = sum(math.hypot(y, z) for y, z in ring) / len(ring)
        self.color = [c / 255.0 for c in tris[0][2]]
        self.faces = {+1: [], -1: []}            # side (sign of x) -> [(yz[3], st[3])]
        tread = [t for t in tris if t[3] == TREAD_TILE]
        for pts, st, _, tile in tris:
            if tile == HUB_TILE:
                self.faces[1 if pts[0][0] > 0 else -1].append(([(p[1], p[2]) for p in pts], st))
        # tread s: affine in x (least squares over the tread vertices)
        xs = [(p[0], s[0]) for pts, st, _, _ in tread for p, s in zip(pts, st)]
        n = len(xs); mx = sum(x for x, _ in xs) / n; ms = sum(s for _, s in xs) / n
        self.s_per_x = sum((x - mx) * (s - ms) for x, s in xs) / sum((x - mx) ** 2 for x, _ in xs)
        self.s_at_0 = ms - self.s_per_x * mx
        self.s_residual = max(abs(self.s_at_0 + self.s_per_x * x - s) for x, s in xs)
        # tread t: each N64 side spans one quad; t runs on from side to side (the tread image repeats every 2^maskt texels,
        # so the N64's jumps back by whole periods change nothing). Unwrapped t at each ring angle, in angle order.
        sides = {}
        for pts, st, _, _ in tread:
            for p, s in zip(pts, st):
                sides.setdefault(self.angle(p[1], p[2]), []).append(s[1])
        angles = sorted(sides)
        quads = []
        for pts, st, _, _ in tread:
            quads.append(sorted({(self.angle(p[1], p[2]), s[1]) for p, s in zip(pts, st)}))
        step = {}                                 # angle -> (t at this angle, t at the next angle) of the quad starting there
        for q in quads:
            a = sorted({x for x, _ in q})
            if len(a) != 2:
                continue
            lo, hi = a if (a[1] - a[0]) < math.pi else (a[1], a[0])
            t_lo = [t for x, t in q if x == lo][0]
            t_hi = [t for x, t in q if x == hi][0]
            step[lo] = (t_lo, t_hi)
        t_knots = []
        t = None
        for a in angles:
            t_lo, t_hi = step[a]
            t = t_lo if t is None else t
            t_knots.append((a, t))
            t += t_hi - t_lo
        t_knots.append((angles[0] + 2 * math.pi, t))
        self.t_knots = t_knots
        self.tread_period = abs(step[angles[0]][1] - step[angles[0]][0])

    @staticmethod
    def angle(y, z):
        """Angle around the axle, 0 at (y, z) = (0, -r), increasing toward +y (the order the N64 tread's t increases)."""
        a = math.atan2(y, -z)
        return a + 2 * math.pi if a < 0 else a

    def tread_t(self, a):
        k = self.t_knots
        a0 = k[0][0]
        while a < a0:
            a += 2 * math.pi
        while a >= a0 + 2 * math.pi:
            a -= 2 * math.pi
        for (x0, t0), (x1, t1) in zip(k, k[1:]):
            if x0 <= a <= x1:
                return t0 + (t1 - t0) * (a - x0) / (x1 - x0)
        return k[-1][1]

    def tread_s(self, x):
        return self.s_at_0 + self.s_per_x * x

    def hub_st(self, side, y, z):
        """The hubcap s, t the N64 face of `side` has at (y, z): barycentric in the face triangle holding the point (the nearest
        one outside the 12-gon)."""
        best = None
        for yz, st in self.faces[side]:
            (y0, z0), (y1, z1), (y2, z2) = yz
            den = (z1 - z2) * (y0 - y2) + (y2 - y1) * (z0 - z2)
            w0 = ((z1 - z2) * (y - y2) + (y2 - y1) * (z - z2)) / den
            w1 = ((z2 - z0) * (y - y2) + (y0 - y2) * (z - z2)) / den
            w2 = 1 - w0 - w1
            outside = -min(w0, w1, w2)
            if best is None or outside < best[0]:
                best = (outside, w0, w1, w2, st)
        _, w0, w1, w2, st = best
        return (w0 * st[0][0] + w1 * st[1][0] + w2 * st[2][0], w0 * st[0][1] + w1 * st[1][1] + w2 * st[2][1])


def build(m, sides=32, shoulder=2.0, shoulder_steps=4):
    """Two primitives, {'tile', 'positions', 'normals', 'st', 'indices'}: hub faces (tile 0) and tread with shoulders (tile 2)."""
    w, r, b = m.half_width, m.radius, shoulder
    angles = [2 * math.pi * i / sides for i in range(sides + 1)]       # the last repeats the first (its own t: the seam)

    def ring_point(a, x, rad):
        # angle 0 at (y, z) = (0, -rad), increasing toward +y
        return (x, rad * math.sin(a), -rad * math.cos(a))

    # tread and shoulders: rings along the profile from x = -w (face) over the tread to x = +w
    profile = []                                                        # (x, radius, nx, nr)
    for k in range(shoulder_steps + 1):                                 # left shoulder: from the face up to the tread
        phi = math.pi / 2 * k / shoulder_steps                          # 0 = pointing -x, pi/2 = pointing outward
        profile.append((-(w - b) - b * math.cos(phi), (r - b) + b * math.sin(phi), -math.cos(phi), math.sin(phi)))
    for k in range(shoulder_steps + 1):                                 # right shoulder: from the tread down to the face
        phi = math.pi / 2 * k / shoulder_steps
        profile.append(((w - b) + b * math.sin(phi), (r - b) + b * math.cos(phi), math.sin(phi), math.cos(phi)))
    tread = {'tile': TREAD_TILE, 'positions': [], 'normals': [], 'st': [], 'indices': []}
    for x, rad, nx, nr in profile:
        for a in angles:
            tread['positions'].append(ring_point(a, x, rad))
            tread['normals'].append((nx, nr * math.sin(a), -nr * math.cos(a)))
            tread['st'].append((m.tread_s(x), m.tread_t(a) if a < 2 * math.pi else m.t_knots[-1][1]))
    row = sides + 1
    for i in range(len(profile) - 1):
        for j in range(sides):
            a, bq, c, d = i * row + j, i * row + j + 1, (i + 1) * row + j, (i + 1) * row + j + 1
            tread['indices'] += [a, c, bq, bq, c, d]                    # outward, counter-clockwise
    # faces: a centre and one ring of radius r - b on each side
    hub = {'tile': HUB_TILE, 'positions': [], 'normals': [], 'st': [], 'indices': []}
    for side in (-1, 1):
        base = len(hub['positions'])
        hub['positions'].append((side * w, 0.0, 0.0))
        hub['normals'].append((float(side), 0.0, 0.0))
        hub['st'].append(m.hub_st(side, 0.0, 0.0))
        for a in angles[:-1]:
            p = ring_point(a, side * w, r - b)
            hub['positions'].append(p)
            hub['normals'].append((float(side), 0.0, 0.0))
            hub['st'].append(m.hub_st(side, p[1], p[2]))
        for j in range(sides):
            p0, p1 = base + 1 + j, base + 1 + (j + 1) % sides
            hub['indices'] += [base, p1, p0] if side > 0 else [base, p0, p1]
    return [hub, tread]


def write_glb(path, prims, color):
    """glTF 2.0 binary: one mesh, one primitive per tile; float POSITION, NORMAL, TEXCOORD_0 (N64 s, t in texels), COLOR_0, u16
    indices. Materials name their tile in extras.rhle_n64_tile."""
    blob = bytearray()
    views, accessors, gl_prims, materials = [], [], [], []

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

    for p in prims:
        n = len(p['positions'])
        pos = [c for v in p['positions'] for c in v]
        lo = [min(v[i] for v in p['positions']) for i in range(3)]
        hi = [max(v[i] for v in p['positions']) for i in range(3)]
        a_pos = add(pos, 'f', n, 'VEC3', 5126, 34962, (lo, hi))
        a_nrm = add([c for v in p['normals'] for c in v], 'f', n, 'VEC3', 5126, 34962)
        a_st = add([c for v in p['st'] for c in v], 'f', n, 'VEC2', 5126, 34962)
        a_col = add(color * n, 'f', n, 'VEC4', 5126, 34962)
        a_idx = add(p['indices'], 'H', len(p['indices']), 'SCALAR', 5123, 34963)
        materials.append({'name': 'wheel tile %d' % p['tile'], 'doubleSided': True,
                          'pbrMetallicRoughness': {'baseColorFactor': [1, 1, 1, 1], 'metallicFactor': 0, 'roughnessFactor': 1},
                          'extras': {'rhle_n64_tile': p['tile']}})
        gl_prims.append({'attributes': {'POSITION': a_pos, 'NORMAL': a_nrm, 'TEXCOORD_0': a_st, 'COLOR_0': a_col},
                         'indices': a_idx, 'material': len(materials) - 1, 'mode': 4})
    doc = {'asset': {'version': '2.0', 'generator': 'tools/remaster/smooth_wheel.py',
                     'extras': {'rhle_high_quality_only': True}},
           'scene': 0, 'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0, 'name': 'WHEELWHEEL1_LOD'}],
           'meshes': [{'name': 'WHEELWHEEL1_LOD', 'primitives': gl_prims}], 'materials': materials,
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


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--mesh', default=os.path.join(ROOT, 'tools/content/meshes/car_00_mesh.json'))
    ap.add_argument('--report', default=os.path.join(ROOT, 'assets/cars/car_00/report.json'))
    ap.add_argument('--sides', type=int, default=32)
    ap.add_argument('--shoulder', type=float, default=2.0, help='tyre shoulder radius, model units (1/16 ft)')
    ap.add_argument('--shoulder-steps', type=int, default=4)
    ap.add_argument('--out', default=os.path.join(ROOT, 'Rush2049-Mac/Resources/models/WHEELWHEEL1_LOD_LOD0.glb'))
    a = ap.parse_args()
    m = Measured(n64_wheel(a.mesh, a.report))
    prims = build(m, a.sides, a.shoulder, a.shoulder_steps)
    write_glb(a.out, prims, m.color)
    print('N64 wheel: half width %.1f, mean radius %.2f, tread s = %.3f + %.3f x (max residual %.3f texel), tread period %.1f texels'
          % (m.half_width, m.radius, m.s_at_0, m.s_per_x, m.s_residual, m.tread_period))
    print('wrote %s: %d sides, shoulder %.1f in %d steps, %d triangles (N64: 44)'
          % (a.out, a.sides, a.shoulder, a.shoulder_steps, sum(len(p['indices']) for p in prims) // 3))


if __name__ == '__main__':
    main()
