"""tools/parity/common.py -- shared by the parity judge (tools/parity/run.sh): its settings, the coordinates, the rebuilt stretch's glTF
as world triangles, the game's road / collision resource and its own wheel ground query.

Coordinates. Everything the judge reports is in the rebuilt stretch's glTF space (metres, y up; render2's world and the scene lane's
spots), with Blender (x, -z, y) beside it. The game's world is feet (the track's own x); tools/rebuild/common.py:
    glTF = (-(x - ox), y - oy, z - oz) * FT      game = (ox - X / FT, oy + Y / FT, oz + Z / FT)
The game's ground is what its physics reads: the road resource (Rush2049-Mac/Resources/data/res/142_road_TRACK4.bin, parsed by
tools/xtrack/n64road.py) and the wheel ground query (0x800C6AA0, tools/track/mirror/track_collision.c, bit-exact against the ROM) run
by tools/xtrack/ground_cmp.c on it: never the draw list.
"""
import json
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'xtrack'))
import n64road  # noqa: E402

FT = 0.3048
RES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources')
ROAD = os.path.join(RES, 'data', 'res', '142_road_TRACK4.bin')
DATA = os.path.join(RES, 'data', 'code', 'gamecode', 'data_8010FD80.bin')
LAYOUT = os.path.join(ROOT, 'tools', 'rebuild', 'track4_layout.json')
STRETCH = os.path.join(RES, 'rebuild', 'track4_stretch.json')
CONFIG = os.path.join(HERE, 'config.json')
CACHE = os.environ.get('PARITY_CACHE', '/tmp/parity-cache')
WALL = 5


def config(path=CONFIG):
    return json.load(open(path))


def layout():
    return json.load(open(LAYOUT))


class Space:
    """game feet <-> glTF metres"""
    def __init__(self, origin):
        self.o = np.asarray(origin, np.float64)

    def gltf(self, p):
        p = np.asarray(p, np.float64)
        return np.stack([-(p[..., 0] - self.o[0]), p[..., 1] - self.o[1], p[..., 2] - self.o[2]], -1) * FT

    def game(self, q):
        q = np.asarray(q, np.float64)
        return np.stack([self.o[0] - q[..., 0] / FT, self.o[1] + q[..., 1] / FT, self.o[2] + q[..., 2] / FT], -1)


def where(p):
    """a glTF point as the report writes it: glTF (x, y, z) and Blender (x, y, z)"""
    x, y, z = (float(v) for v in p)
    return f'glTF ({x:7.1f}, {y:6.1f}, {z:7.1f})  Blender ({x:7.1f}, {-z:7.1f}, {y:6.1f})'


# ------------------------------------------------------------------------------------------------ the rebuilt stretch (glTF)

COMPONENT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
WIDTH = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}


def export_dir(given=None):
    """the export the judge reads: the one given, else the scene lane's newest with a glTF in it"""
    if given:
        return given
    for d in (os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'render2', 'track4'), '/tmp/online-rebuild/export_v2', '/tmp/online-rebuild/export_v2_round1'):
        if os.path.exists(os.path.join(d, 'track4_stretch.gltf')):
            return d
    sys.exit('no export with track4_stretch.gltf (give --export DIR)')


def _accessor(g, bins, i):
    a = g['accessors'][i]
    v = g['bufferViews'][a['bufferView']]
    dt = np.dtype(COMPONENT[a['componentType']])
    n, w = a['count'], WIDTH[a['type']]
    off = v.get('byteOffset', 0) + a.get('byteOffset', 0)
    stride = v.get('byteStride', 0) or dt.itemsize * w
    raw = bins[v['buffer']]
    if stride == dt.itemsize * w:
        x = np.frombuffer(raw, dt, n * w, off).reshape(n, w)
    else:
        x = np.stack([np.frombuffer(raw, dt, w, off + k * stride) for k in range(n)])
    x = x.astype(np.float64)
    if a.get('normalized'):
        x = x / float(np.iinfo(dt).max) if dt.kind == 'u' else np.maximum(x / float(np.iinfo(dt).max), -1.0)
    return x


def _trs(n):
    if 'matrix' in n:
        return np.array(n['matrix'], np.float64).reshape(4, 4).T
    t = np.array(n.get('translation', [0, 0, 0]), np.float64)
    q = np.array(n.get('rotation', [0, 0, 0, 1]), np.float64)
    s = np.array(n.get('scale', [1, 1, 1]), np.float64)
    x, y, z, w = q
    R = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    M = np.eye(4)
    M[:3, :3] = R * s[None, :]
    M[:3, 3] = t
    return M


class Scene:
    """the export's triangles in glTF world space: tris (n, 3, 3), and per triangle the index of its part (parts: node, mesh,
    material, alpha mode)"""
    def __init__(self, d):
        path = os.path.join(d, 'track4_stretch.gltf')
        g = json.load(open(path))
        bins = [open(os.path.join(d, b['uri']), 'rb').read() for b in g['buffers']]
        self.path = path
        tris, part, self.parts = [], [], []
        scene = g['scenes'][g.get('scene', 0)] if 'scene' in g else next(s for s in g['scenes'] if s.get('nodes'))
        stack = [(i, np.eye(4)) for i in scene['nodes']]
        while stack:
            i, P = stack.pop()
            n = g['nodes'][i]
            M = P @ _trs(n)
            for c in n.get('children', []):
                stack.append((c, M))
            if 'mesh' not in n:
                continue
            mesh = g['meshes'][n['mesh']]
            for prim in mesh['primitives']:
                if prim.get('mode', 4) != 4:
                    continue
                pos = _accessor(g, bins, prim['attributes']['POSITION'])
                idx = _accessor(g, bins, prim['indices']).astype(np.int64).ravel() if 'indices' in prim else np.arange(len(pos))
                w = (np.c_[pos, np.ones(len(pos))] @ M.T)[:, :3]
                t = w[idx.reshape(-1, 3)]
                mat = g['materials'][prim['material']] if 'material' in prim else {}
                self.parts.append({'node': n.get('name', f'node{i}'), 'mesh': mesh.get('name', ''), 'material': mat.get('name', ''),
                                   'alpha': mat.get('alphaMode', 'OPAQUE'), 'triangles': len(t), 'extras': n.get('extras') or {}})
                tris.append(t)
                part.append(np.full(len(t), len(self.parts) - 1, np.int32))
        self.tris = np.concatenate(tris)
        self.part = np.concatenate(part)
        e1, e2 = self.tris[:, 1] - self.tris[:, 0], self.tris[:, 2] - self.tris[:, 0]
        n = np.cross(e1, e2)
        a = np.linalg.norm(n, axis=1)
        self.area = a / 2
        self.normal = n / np.maximum(a, 1e-12)[:, None]
        self.material = np.array([p['material'] for p in self.parts])[self.part]
        self.node = np.array([p['node'] for p in self.parts])[self.part]
        self.alpha = np.array([p['alpha'] for p in self.parts])[self.part]
        # the objects the scene says stand where the N64 track has the same object (a tree, a lamp, a building): node extras n64_match,
        # and the scene lane's list beside the export (n64_matched.json; tools/rebuild/build.py N64_MATCHED)
        self.matched = {p['node']: p['extras']['n64_match'] for p in self.parts if 'n64_match' in p['extras']}
        for f in (os.environ.get('PARITY_MATCHED') or os.path.join(d, 'n64_matched.json'),):
            if os.path.exists(f):
                for k, v in json.load(open(f)).items():
                    self.matched.setdefault(k, v)
                self.matched_file = f
                break
        self.is_matched = np.isin(self.node, list(self.matched)) if self.matched else np.zeros(len(self.tris), bool)


class TriGrid:
    """triangles bucketed by their xz bounds in square cells: vertical rays (heights at x, z) and boxes"""
    def __init__(self, tris, cell=2.0):
        self.t, self.cell = tris, cell
        lo, hi = tris[:, :, [0, 2]].min(1), tris[:, :, [0, 2]].max(1)
        self.x0, self.z0 = lo[:, 0].min() - cell, lo[:, 1].min() - cell
        i0 = ((lo - [self.x0, self.z0]) // cell).astype(int)
        i1 = ((hi - [self.x0, self.z0]) // cell).astype(int)
        self.nx = int(i1[:, 0].max()) + 2
        buckets = {}
        for k in range(len(tris)):
            for a in range(i0[k, 0], i1[k, 0] + 1):
                for b in range(i0[k, 1], i1[k, 1] + 1):
                    buckets.setdefault(b * self.nx + a, []).append(k)
        self.b = {k: np.array(v, np.int64) for k, v in buckets.items()}

    def candidates(self, x, z):
        return self.b.get(int((z - self.z0) // self.cell) * self.nx + int((x - self.x0) // self.cell))

    def heights(self, pts):
        """per point (x, z): every triangle under / over it, as (point index, triangle index, y)"""
        keys = (((pts[:, 1] - self.z0) // self.cell).astype(np.int64) * self.nx + ((pts[:, 0] - self.x0) // self.cell).astype(np.int64))
        out_p, out_t, out_y = [], [], []
        order = np.argsort(keys, kind='stable')
        ks = keys[order]
        cuts = np.flatnonzero(np.r_[True, ks[1:] != ks[:-1], True])
        for c0, c1 in zip(cuts[:-1], cuts[1:]):
            tri = self.b.get(int(ks[c0]))
            if tri is None:
                continue
            pi = order[c0:c1]
            T = self.t[tri]
            P = pts[pi]
            a, b, c = T[:, 0], T[:, 1], T[:, 2]
            d = (b[:, 2] - c[:, 2]) * (a[:, 0] - c[:, 0]) + (c[:, 0] - b[:, 0]) * (a[:, 2] - c[:, 2])
            ok = np.abs(d) > 1e-12
            d = np.where(ok, d, 1.0)
            px, pz = P[:, 0][:, None], P[:, 1][:, None]
            u = ((b[:, 2] - c[:, 2]) * (px - c[:, 0]) + (c[:, 0] - b[:, 0]) * (pz - c[:, 2])) / d
            v = ((c[:, 2] - a[:, 2]) * (px - c[:, 0]) + (a[:, 0] - c[:, 0]) * (pz - c[:, 2])) / d
            w = 1 - u - v
            e = -1e-9
            hit = (u >= e) & (v >= e) & (w >= e) & ok
            y = u * a[:, 1] + v * b[:, 1] + w * c[:, 1]
            r, s = np.nonzero(hit)
            out_p.append(pi[r]); out_t.append(tri[s]); out_y.append(y[r, s])
        if not out_p:
            return np.zeros(0, np.int64), np.zeros(0, np.int64), np.zeros(0)
        return np.concatenate(out_p), np.concatenate(out_t), np.concatenate(out_y)


# ------------------------------------------------------------------------------------------------ the game's road and collision

class Road:
    """the road resource: polys (world points per poly, flags), walls (type 5) and the segments"""
    def __init__(self, path=ROAD):
        self.path = path
        self.r = n64road.parse(open(path, 'rb').read())
        self.polys = n64road.world_polys(self.r)
        self.flags = self.r['polys']['flags']
        self.type = self.flags & 15
        self.segs = self.r['segs']

    def walls(self):
        """the wall polys as xz segments with their height range: (n, 2, 2) xz ends, (n, 2) y min / max, poly index"""
        ends, ys, idx = [], [], []
        for i in np.flatnonzero(self.type == WALL):
            p = self.polys[i]
            xz = p[:, [0, 2]]
            dd = np.linalg.norm(xz[:, None] - xz[None], axis=2)
            a, b = np.unravel_index(np.argmax(dd), dd.shape)
            if dd[a, b] < 1e-3:
                continue
            ends.append([xz[a], xz[b]]); ys.append([p[:, 1].min(), p[:, 1].max()]); idx.append(i)
        return np.array(ends), np.array(ys), np.array(idx)


def ground_query_exe():
    """tools/xtrack/ground_cmp.c built against the decompiled query (tools/track/mirror), cached"""
    os.makedirs(CACHE, exist_ok=True)
    exe = os.path.join(CACHE, 'ground_cmp')
    src = [os.path.join(ROOT, 'tools/xtrack/ground_cmp.c'), os.path.join(ROOT, 'tools/track/mirror/track_collision.c'),
           os.path.join(ROOT, 'tools/track/mirror/track_mem.c')]
    if not os.path.exists(exe) or os.path.getmtime(exe) < max(os.path.getmtime(s) for s in src):
        subprocess.run(['nice', '-n', '19', 'cc', '-std=c11', '-O2', '-ffp-contract=off', '-I' + os.path.join(ROOT, 'tools/track/mirror'),
                        '-o', exe] + src + ['-lm'], check=True, timeout=300)
    return exe


def game_ground(pts_ft, road=ROAD, batch=400_000):
    """the game's wheel ground query at game points (n, 3) feet: hit, surface type, poly, the ground's height under the point (feet,
    vertical: the query's height above the poly along its up axis, divided by that axis's y) and the up axis"""
    exe = ground_query_exe()
    pts_ft = np.asarray(pts_ft, np.float64)
    parts = []
    for k in range(0, len(pts_ft), batch):
        p = pts_ft[k:k + batch]
        inp = '\n'.join(' '.join(f'{v:.4f}' for v in row) for row in p.tolist()) + '\n'
        out = subprocess.run(['nice', '-n', '19', exe, DATA, road], input=inp, capture_output=True, text=True, check=True, timeout=1800).stdout
        parts.append(np.array(out.split(), np.float64).reshape(-1, 13))
    a = np.concatenate(parts) if parts else np.zeros((0, 13))
    up = a[:, 7:10]
    hit = (a[:, 0] > 0) & (up[:, 1] > 0.05)
    h = a[:, 3]
    gy = pts_ft[:, 1] - h / np.where(hit, up[:, 1], 1.0)
    return {'hit': hit, 'surf': a[:, 1].astype(int), 'poly': a[:, 2].astype(int), 'y': gy, 'up': up}


def stations(L, step_m):
    """the layout's centre line resampled every step_m metres of arc (game feet): centre, heading (xz unit), normal (xz unit), s (ft)"""
    st = L['stations']
    s = np.array([p['s'] for p in st])
    c = np.array([p['centre'] for p in st])
    ss = np.arange(s[0], s[-1], step_m / FT)
    cc = np.stack([np.interp(ss, s, c[:, k]) for k in range(3)], 1)
    h = np.gradient(cc[:, [0, 2]], axis=0)
    h /= np.maximum(np.linalg.norm(h, axis=1, keepdims=True), 1e-9)
    nrm = np.stack([-h[:, 1], h[:, 0]], 1)
    return cc, h, nrm, ss


class Course:
    """the game's course over a box of its world (feet): every cell (cell_ft) a drivable poly covers (not types 5, 6, 15), the wall
    polys' cells, and the course: the drivable cells a car reaches from the road's spine (its segments' origins) without crossing a
    wall (the resource's drivable polys run on behind the walls, under the buildings)"""
    def __init__(self, road, box, cell=1.0, seeds=()):
        x0, z0, x1, z1 = box
        self.x0, self.z0, self.cell = x0, z0, cell
        self.nx, self.nz = int((x1 - x0) / cell) + 1, int((z1 - z0) / cell) + 1
        drv = np.zeros((self.nz, self.nx), bool)
        wall = np.zeros((self.nz, self.nx), bool)
        for p, t in zip(road.polys, road.type):
            if p[:, 0].max() < x0 or p[:, 0].min() > x1 or p[:, 2].max() < z0 or p[:, 2].min() > z1:
                continue
            if t == WALL:
                for a, b in zip(p, np.roll(p, -1, 0)):
                    n = int(max(abs(b[0] - a[0]), abs(b[2] - a[2])) / (cell * 0.5)) + 2
                    q = a + (b - a) * np.linspace(0, 1, n)[:, None]
                    i, j = ((q[:, 0] - x0) / cell).astype(int), ((q[:, 2] - z0) / cell).astype(int)
                    ok = (i >= 0) & (i < self.nx) & (j >= 0) & (j < self.nz)
                    wall[j[ok], i[ok]] = True
                continue
            if t in (6, 15):
                continue
            nrm = np.cross(p[1] - p[0], p[2] - p[0])
            if abs(nrm[1]) < 0.2 * (np.linalg.norm(nrm) + 1e-9):
                continue
            i0, i1 = max(int((p[:, 0].min() - x0) / cell), 0), min(int((p[:, 0].max() - x0) / cell) + 1, self.nx - 1)
            j0, j1 = max(int((p[:, 2].min() - z0) / cell), 0), min(int((p[:, 2].max() - z0) / cell) + 1, self.nz - 1)
            if i1 < i0 or j1 < j0:
                continue
            X, Z = np.meshgrid(x0 + (np.arange(i0, i1 + 1) + 0.5) * cell, z0 + (np.arange(j0, j1 + 1) + 0.5) * cell)
            pos, neg = np.ones(X.shape, bool), np.ones(X.shape, bool)
            for a, b in zip(p, np.roll(p, -1, 0)):
                c = (b[0] - a[0]) * (Z - a[2]) - (b[2] - a[2]) * (X - a[0])
                tol = 0.5 * cell * np.hypot(b[0] - a[0], b[2] - a[2])
                pos &= c >= -tol
                neg &= c <= tol
            drv[j0:j1 + 1, i0:i1 + 1] |= pos | neg
        from scipy import ndimage
        free = drv & ~wall
        lab, _ = ndimage.label(free)
        sd = np.concatenate([road.segs[:, 0:3], np.asarray(seeds, float).reshape(-1, 3)])
        i, j = ((sd[:, 0] - x0) / cell).astype(int), ((sd[:, 2] - z0) / cell).astype(int)
        ok = (i >= 0) & (i < self.nx) & (j >= 0) & (j < self.nz)
        keep = np.unique(lab[j[ok], i[ok]])
        keep = keep[keep > 0]
        self.course = np.isin(lab, keep)
        self.drivable, self.wall = drv, wall
        # the road's heading per course cell: the nearest segment's along-road axis (frame row 2), xz
        from scipy.spatial import cKDTree
        segs = road.segs
        self._segtree = cKDTree(segs[:, [0, 2]])
        self._along = segs[:, 9:12][:, [0, 2]]
        self._along /= np.maximum(np.linalg.norm(self._along, axis=1, keepdims=True), 1e-9)

    def cells(self, xz):
        i, j = ((xz[:, 0] - self.x0) / self.cell).astype(int), ((xz[:, 1] - self.z0) / self.cell).astype(int)
        ok = (i >= 0) & (i < self.nx) & (j >= 0) & (j < self.nz)
        return np.clip(i, 0, self.nx - 1), np.clip(j, 0, self.nz - 1), ok

    def on_course(self, xz, grow=0):
        i, j, ok = self.cells(xz)
        c = self.course
        if grow:
            if not hasattr(self, '_grown'):
                self._grown = {}
            if grow not in self._grown:
                from scipy import ndimage
                self._grown[grow] = ndimage.binary_dilation(c, iterations=grow) & ~self.wall
            c = self._grown[grow]
        return ok & c[j, i]

    def heading(self, xz):
        _, k = self._segtree.query(xz)
        return self._along[k]
