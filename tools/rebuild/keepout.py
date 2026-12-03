"""tools/rebuild/keepout.py -- the space the rebuilt stretch must leave empty: where the game's cars drive and its chase camera flies,
derived from the track's own road / collision resource (Rush2049-Mac/Resources/data/res/142_road_TRACK4.bin, parsed by
tools/xtrack/n64road.py), not from a list of spots.

  the surface  every drivable poly of the resource (types other than 5, the walls), rasterised into a grid of the game's world (feet,
               the track's own x, as tools/rebuild/track4_layout.json): per cell the lowest and highest drivable surface
  the course   only what a car can reach from the road's spine without crossing a wall poly (the drivable polys run on under the
               buildings, behind their walls)
  the margin   the course grown MARGIN_FT sideways where no wall bounds it; next to a wall the cell touching it stays free (a facade
               on the game's wall line and what stands up to ~1 ft proud of it is where the game's wall stops the car)
  the envelope from the surface up to the car's roof and the chase camera's eye: the eye rides up to 3.2 m over the car, up to 7.5 m
               behind (and beside) it, so per cell up to 3.2 m (+ its radius) over the highest course surface within 7.5 m; then raised
               around every eye recorded closest to the scene (camera_eyes.json: a car flying the crest put it ~7 m up)

  KeepOut(path).intrudes(points)  -> bool per point (points: (n, 3) game feet)
  python3 -I tools/rebuild/keepout.py [ROAD.bin] --png OUT.png [--box x0 z0 x1 z1]   a map of the course, walls and margin

tools/rebuild/build.py checks every vertex of every solid it builds (not the ground itself, the decals on it, wires and banners high
over the road, or the far skyline's lit glass) against it and fails the build naming what intrudes.
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'xtrack'))
import n64road as R  # noqa: E402

ROAD = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res', '142_road_TRACK4.bin')
CELL = 1.0          # feet
MARGIN_FT = 4.0     # ~1.2 m beside the drivable surface
CAR_FT = 1.6 / 0.3048          # the car's height
EYE_UP_FT = (3.2 + 0.25) / 0.3048   # the chase camera's eye over the car (the game's camera over a recorded drive: tools/parity config), + its radius
EYE_BACK_FT = 7.5 / 0.3048     # how far behind (and, yawing, beside) the car the eye rides
EYES = os.path.join(HERE, 'camera_eyes.json')
CLEAR_FT = EYE_UP_FT           # (kept for the report line)
WALL = 5


class KeepOut:
    def __init__(self, path=ROAD, margin=MARGIN_FT, clear=CLEAR_FT, eyes=EYES):
        r = R.parse(open(path, 'rb').read())
        polys = R.world_polys(r)
        kind = r['polys']['flags'] & 15
        allp = np.concatenate(polys)
        self.x0, self.z0 = allp[:, 0].min() - 40, allp[:, 2].min() - 40
        self.nx = int((allp[:, 0].max() + 40 - self.x0) / CELL) + 1
        self.nz = int((allp[:, 2].max() + 40 - self.z0) / CELL) + 1
        self.polys = [q for q, k in zip(polys, kind) if k != WALL]   # the drivable surface, as the game has it
        segs = []
        for q, k in zip(polys, kind):
            if k == WALL:
                for a, b in zip(q, np.roll(q, -1, 0)):
                    if np.hypot(b[0] - a[0], b[2] - a[2]) > 0.1:
                        segs.append((a[0], a[2], b[0], b[2], q[:, 1].min(), q[:, 1].max()))
        self.wall_segs = np.array(segs)
        lo = np.full((self.nz, self.nx), np.inf, np.float32)
        hi = np.full((self.nz, self.nx), -np.inf, np.float32)
        wall = np.zeros((self.nz, self.nx), bool)
        for p, k in zip(polys, kind):
            if k == WALL:
                for a, b in zip(p, np.roll(p, -1, 0)):
                    n = int(max(abs(b[0] - a[0]), abs(b[2] - a[2])) / (CELL * 0.5)) + 2
                    t = np.linspace(0, 1, n)[:, None]
                    q = a + (b - a) * t
                    wall[((q[:, 2] - self.z0) / CELL).astype(int), ((q[:, 0] - self.x0) / CELL).astype(int)] = True
                continue
            nrm = np.cross(p[1] - p[0], p[2] - p[0])
            if abs(nrm[1]) < 1e-6 * (np.linalg.norm(nrm) + 1e-9):
                continue
            i0, i1 = int((p[:, 0].min() - self.x0) / CELL), int((p[:, 0].max() - self.x0) / CELL) + 1
            j0, j1 = int((p[:, 2].min() - self.z0) / CELL), int((p[:, 2].max() - self.z0) / CELL) + 1
            xs = self.x0 + (np.arange(i0, i1 + 1) + 0.5) * CELL
            zs = self.z0 + (np.arange(j0, j1 + 1) + 0.5) * CELL
            X, Z = np.meshgrid(xs, zs)
            pos = np.ones(X.shape, bool)
            neg = np.ones(X.shape, bool)
            for a, b in zip(p, np.roll(p, -1, 0)):   # convex polygon in xz, either winding; a cell touched by it counts
                c = (b[0] - a[0]) * (Z - a[2]) - (b[2] - a[2]) * (X - a[0])
                tol = 0.75 * CELL * np.hypot(b[0] - a[0], b[2] - a[2])
                pos &= c >= -tol
                neg &= c <= tol
            inside = pos | neg
            if not inside.any():
                continue
            Y = p[0][1] - (nrm[0] * (X - p[0][0]) + nrm[2] * (Z - p[0][2])) / nrm[1]
            Y = np.clip(Y, p[:, 1].min(), p[:, 1].max())
            sl = (slice(j0, j1 + 1), slice(i0, i1 + 1))
            lo[sl] = np.where(inside, np.minimum(lo[sl], Y), lo[sl])
            hi[sl] = np.where(inside, np.maximum(hi[sl], Y), hi[sl])
        # the course is what a car can reach: the drivable cells connected to the road's spine (its segments' origins) without
        # crossing a wall (the resource's drivable polys run on under the buildings, behind the walls)
        free = np.isfinite(hi) & ~wall
        reach = self._reachable(free, r['segs'][:, 0:3])
        lo[~reach] = np.inf
        hi[~reach] = -np.inf
        self.course = reach
        # grow sideways, one cell at a time, never into or through a wall cell
        glo, ghi = lo.copy(), hi.copy()
        for _ in range(int(round(margin / CELL))):
            nlo, nhi = glo.copy(), ghi.copy()
            for dz, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                slo = np.roll(glo, (dz, dx), (0, 1))
                shi = np.roll(ghi, (dz, dx), (0, 1))
                nlo = np.minimum(nlo, slo)
                nhi = np.maximum(nhi, shi)
            nlo[wall] = glo[wall]
            nhi[wall] = ghi[wall]
            glo, ghi = nlo, nhi
        # the envelope's top per cell: the car's roof over the surface, and the chase camera's eye: up to EYE_UP_FT over the car's
        # surface wherever the car can be within EYE_BACK_FT (the highest course surface around, so an uphill car's camera behind it is
        # held); then raised to hold every eye recorded closest to the scene (a car flying a crest)
        fin = np.isfinite(ghi)
        m = np.where(fin, ghi, -np.inf)
        for _ in range(int(round(EYE_BACK_FT / CELL))):
            n_ = m.copy()
            for dz, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                n_ = np.maximum(n_, np.roll(m, (dz, dx), (0, 1)))
            n_[~fin | wall] = -np.inf   # not across a wall: the camera follows the car along the course
            m = n_
        top = np.where(fin, np.maximum(ghi + CAR_FT, m + EYE_UP_FT), -np.inf)
        self.raised = 0
        if eyes and os.path.exists(eyes):
            import json
            r_ = int(30 / CELL)
            for x, y, z in json.load(open(eyes))['eyes']:
                i, j = int((x - self.x0) / CELL), int((z - self.z0) / CELL)
                sl = (slice(max(0, j - r_), j + r_ + 1), slice(max(0, i - r_), i + r_ + 1))
                need = y + 1.0
                if fin[sl].any() and (top[sl][fin[sl]] < need).any():
                    top[sl] = np.where(fin[sl], np.maximum(top[sl], need), top[sl])
                    self.raised += 1
        # the cells touching a wall stay free: a facade on the wall line, its sills, string courses and flush signs (up to ~1 ft
        # proud of it) are where the game's own wall stops the car
        near = wall.copy()
        for dz, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            near |= np.roll(wall, (dz, dx), (0, 1))
        glo[near] = np.inf
        ghi[near] = -np.inf
        top[near] = -np.inf
        self.lo, self.hi, self.top, self.wall, self.clear = glo, ghi, top, wall, clear

    def _reachable(self, free, seeds):
        """the free cells 4-connected to any seed (runs per row, joined row to row: a union-find over the runs)"""
        runs, parent = [], []

        def find(a):
            while parent[a] != a:
                parent[a] = parent[parent[a]]
                a = parent[a]
            return a
        prev = []
        row_runs = []
        for j in range(self.nz):
            row = free[j]
            d = np.diff(np.r_[0, row.view(np.int8), 0])
            st, en = np.flatnonzero(d == 1), np.flatnonzero(d == -1)
            cur = []
            for a, b in zip(st, en):
                k = len(runs)
                runs.append((j, a, b))
                parent.append(k)
                cur.append(k)
            pi = 0
            for k in cur:   # join with the overlapping runs of the row below
                _, a, b = runs[k]
                while pi < len(prev) and runs[prev[pi]][2] <= a:
                    pi += 1
                q = pi
                while q < len(prev) and runs[prev[q]][1] < b:
                    ra, rb = find(k), find(prev[q])
                    if ra != rb:
                        parent[ra] = rb
                    q += 1
            row_runs.append(cur)
            prev = cur
        roots = set()
        for x, y, z in seeds:
            i, j = int((x - self.x0) / CELL), int((z - self.z0) / CELL)
            for k in row_runs[j] if 0 <= j < self.nz else []:
                if runs[k][1] <= i < runs[k][2]:
                    roots.add(find(k))
        out = np.zeros_like(free)
        for k, (j, a, b) in enumerate(runs):
            if find(k) in roots:
                out[j, a:b] = True
        return out

    def wall_hit(self, origin, d, maxd, y=None):
        """the distance along the horizontal ray origin (x, z) + t * d (x, z, unit) to the first wall the game has there (a wall poly's
        edge seen from above, spanning height y if given), or None"""
        S = self.wall_segs
        if y is not None:
            S = S[(S[:, 4] <= y + 3.0) & (S[:, 5] >= y + 1.0)]
        ex, ez = S[:, 2] - S[:, 0], S[:, 3] - S[:, 1]
        den = d[0] * ez - d[1] * ex
        ok = np.abs(den) > 1e-9
        wx, wz = S[:, 0] - origin[0], S[:, 1] - origin[1]
        t = np.where(ok, (wx * ez - wz * ex) / np.where(ok, den, 1), np.inf)
        u = np.where(ok, (wx * d[1] - wz * d[0]) / np.where(ok, den, 1), -1)
        t = np.where((u >= 0) & (u <= 1) & (t > 0) & (t < maxd), t, np.inf)
        return float(t.min()) if np.isfinite(t.min()) else None

    def surface_y(self, poly, x, z):
        """the height of a drivable poly's plane at (x, z)"""
        n = np.cross(poly[1] - poly[0], poly[2] - poly[0])
        return poly[0][1] - (n[0] * (x - poly[0][0]) + n[2] * (z - poly[0][2])) / n[1]

    def intrudes(self, pts):
        pts = np.asarray(pts, np.float64).reshape(-1, 3)
        i = ((pts[:, 0] - self.x0) / CELL).astype(int)
        j = ((pts[:, 2] - self.z0) / CELL).astype(int)
        ok = (i >= 0) & (i < self.nx) & (j >= 0) & (j < self.nz)
        out = np.zeros(len(pts), bool)
        lo = self.lo[j[ok], i[ok]]
        hi = self.hi[j[ok], i[ok]]
        y = pts[ok, 1]
        top = self.top[j[ok], i[ok]]
        out[ok] = np.isfinite(hi) & (y > lo - 1.0) & (y < top)
        return out

    def top_at(self, pts):
        """the envelope's top (feet) over each point (x, z of (n, 3) game feet); -inf where there is no course"""
        pts = np.asarray(pts, np.float64).reshape(-1, 3)
        i = ((pts[:, 0] - self.x0) / CELL).astype(int)
        j = ((pts[:, 2] - self.z0) / CELL).astype(int)
        ok = (i >= 0) & (i < self.nx) & (j >= 0) & (j < self.nz)
        out = np.full(len(pts), -np.inf)
        out[ok] = self.top[j[ok], i[ok]]
        return out

    def png(self, path, box=None):
        from PIL import Image
        img = np.zeros((self.nz, self.nx, 3), np.uint8) + 20
        img[np.isfinite(self.hi)] = (90, 90, 140)
        img[self.course] = (150, 150, 150)
        img[self.wall] = (230, 40, 40)
        if box:
            a, b = int((box[0] - self.x0) / CELL), int((box[2] - self.x0) / CELL)
            c, d = int((box[1] - self.z0) / CELL), int((box[3] - self.z0) / CELL)
            img = img[c:d, a:b]
        Image.fromarray(img[::-1]).save(path)


if __name__ == '__main__':
    a = sys.argv[1:]
    road = a[0] if a and not a[0].startswith('--') else ROAD
    k = KeepOut(road)
    print('course cells', int(k.course.sum()), 'with margin', int(np.isfinite(k.hi).sum()), 'wall cells', int(k.wall.sum()))
    if '--png' in a:
        box = [float(v) for v in a[a.index('--box') + 1:a.index('--box') + 5]] if '--box' in a else None
        k.png(a[a.index('--png') + 1], box)
