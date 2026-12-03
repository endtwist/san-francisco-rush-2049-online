"""tools/rebuild/n64_remaster.py -- the stretch's buildings as remasters of the original's own: each N64 building the game draws there,
its massing exactly (footprint, height, setbacks, roofline: its own faces), re-skinned with the rebuild's PBR sets in the colour family of
its original texture, and its windows where the original has them (found in its texture, repeated as the texture repeats), each a real
unit (frame, sill, glass, a room behind it lit or dark as the original's window is).

Input: tools/rebuild/extract.py's dump (layout.npz: the triangles, their texture keys and uvs, the texels), local only: it is the
game's data and never goes into git, nor does anything taken from it but the geometry built here from its measurements.

  clusters(npz, layout, S)  -> the N64 buildings: [{'tris': (n, 3, 3) game ft, 'keys', 'uvs', 'height_m', 'centre'}]
  texture_info(npz)         -> key -> {'family', 'colour', 'windows': [(u0, v0, u1, v1, lit), ...] in texels, 'w', 'h'}
"""
import colorsys

import numpy as np

FT = 0.3048
# the layout's ground and road texture keys (layout.py): not buildings
GROUND_KEYS = {0xfcf42347fee8b9d9, 0x53ab51a762c94273, 0xad6e4008eb97e856, 0xd9cdd6c7882e5d82, 0xd94461d5d70a356f, 0xeee5f209c51829b8,
               0x2602d4e774b9758d, 0xef430f485292ece9, 0x20ff6d241a65871c, 0x5c07b56ad05c8a36, 0x9d23a7c879f00371, 0x3c5a401bc051ffc4}


def texture_info(d):
    out = {}
    for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):
        a = np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(int(h), int(w), 4).astype(np.float32) / 255
        rgb, al = a[..., :3], a[..., 3]
        solid = al > 0.5
        if not solid.any():
            continue
        lum = rgb @ np.array([0.3, 0.59, 0.11])
        med = float(np.median(lum[solid]))
        wall = solid & (np.abs(lum - med) < 0.12)
        col = rgb[wall].mean(0) if wall.any() else rgb[solid].mean(0)
        hh, ss, vv = colorsys.rgb_to_hsv(*col)
        spread = float(rgb[solid].std(0).mean())
        if ss > 0.2 and 0.17 < hh < 0.45 and vv < 0.7:
            fam = 'grass'
        elif spread > 0.22 and w >= 32:
            fam = 'sign'   # lettering, pictures: a sign or a billboard (the rebuild puts its own design there)
        elif vv < 0.22 and (col[2] >= col[0] or ss < 0.25):
            fam = 'glass'
        elif ss > 0.3 and (hh < 0.08 or hh > 0.92):
            fam = 'brick'
        elif ss > 0.25 and 0.05 <= hh < 0.14:
            fam = 'brick_brown' if vv < 0.5 else 'stucco_warm'
        elif ss < 0.15 and vv > 0.6:
            fam = 'stucco'
        elif ss < 0.15:
            fam = 'concrete'
        else:
            fam = 'stucco_colour'
        # the windows: rectangles of texels off the wall's light (brighter: lit; darker: dark glass)
        mask = solid & (np.abs(lum - med) > 0.16)
        seen = np.zeros_like(mask)
        wins = []
        H, W = mask.shape
        for y in range(H):
            for x in range(W):
                if mask[y, x] and not seen[y, x]:
                    st, pts = [(y, x)], []
                    seen[y, x] = True
                    while st:
                        cy, cx = st.pop()
                        pts.append((cy, cx))
                        for ny_, nx_ in ((cy + 1, cx), (cy - 1, cx), (cy, cx + 1), (cy, cx - 1)):
                            if 0 <= ny_ < H and 0 <= nx_ < W and mask[ny_, nx_] and not seen[ny_, nx_]:
                                seen[ny_, nx_] = True
                                st.append((ny_, nx_))
                    ys, xs = [p[0] for p in pts], [p[1] for p in pts]
                    bw, bh = max(xs) - min(xs) + 1, max(ys) - min(ys) + 1
                    if len(pts) >= 3 and bw >= 2 and bh >= 2 and len(pts) >= 0.45 * bw * bh and bw < W and bh < H:
                        lit = float(np.mean([lum[p] for p in pts])) > med
                        wins.append((min(xs), min(ys), max(xs) + 1, max(ys) + 1, lit))
        out[int(k)] = {'family': fam, 'colour': tuple(float(c) for c in col), 'windows': wins, 'w': int(w), 'h': int(h)}
    return out


def clusters(d, L, hw_ft=300.0, far_ft=0.0, min_height_m=4.0):
    """the N64 buildings in the corridor (within hw_ft of the stretch; out to far_ft too if given): the scenery's triangles (not the
    ground, the trees, the decals), joined where they share a vertex, then where their footprints touch"""
    T, M, U = d['tris'], d['meta'], d['uvs']
    cs = np.array([[s['centre'][0], s['centre'][2]] for s in L['stations']])
    c = T.mean(1)
    dist = np.min(np.hypot(c[:, None, 0] - cs[None, :, 0], c[:, None, 2] - cs[None, :, 1]), axis=1)
    keep = (dist < max(hw_ft, far_ft)) & ~np.isin(M[:, 0].astype(np.uint64), np.array(sorted(GROUND_KEYS), np.uint64)) \
        & (M[:, 2] == 0) & (M[:, 3] == 0)
    idx = np.flatnonzero(keep)
    parent = {i: i for i in idx}

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    vmap = {}
    for i in idx:
        for v in T[i]:
            key = tuple(np.round(v * 4).astype(int))
            j = vmap.setdefault(key, i)
            if j != i:
                ra, rb = find(i), find(j)
                if ra != rb:
                    parent[ra] = rb
    groups = {}
    for i in idx:
        groups.setdefault(find(i), []).append(i)
    gl = list(groups.values())
    # join groups whose footprints overlap (a facade and its roof drawn apart)
    bb = [(T[g][..., 0].min(), T[g][..., 2].min(), T[g][..., 0].max(), T[g][..., 2].max()) for g in gl]
    par = list(range(len(gl)))

    def f2(a):
        while par[a] != a:
            par[a] = par[par[a]]
            a = par[a]
        return a
    for a in range(len(gl)):
        for b in range(a + 1, len(gl)):
            A, B = bb[a], bb[b]
            if A[0] <= B[2] + 1 and B[0] <= A[2] + 1 and A[1] <= B[3] + 1 and B[1] <= A[3] + 1:
                ia, ib = f2(a), f2(b)
                if ia != ib:
                    par[ia] = ib
    merged = {}
    for a, g in enumerate(gl):
        merged.setdefault(f2(a), []).extend(g)
    out = []
    for g in merged.values():
        t = T[g]
        hgt = (t[..., 1].max() - t[..., 1].min()) * FT
        if hgt < min_height_m:
            continue
        out.append({'tris': t, 'keys': M[g, 0].astype(np.uint64), 'uvs': U[g], 'height_m': hgt, 'centre': t.reshape(-1, 3).mean(0),
                    'near_ft': float(dist[g].min())})
    return out


def lot_params(d, info, L):
    """the original's building at each rebuilt lot (layout lots: the N64 building line), measured from its own faces: those standing
    on the lot's stretch of street, its facade line to 25 ft behind it, upright. Per lot index: height (m above the street), the
    material family by face area (and its colour), the window density (the texture's windows per square metre of facade), and how
    its height varies along the street (a step: the upper part set back or a lower wing). Only measurements: nothing of the original
    is kept"""
    T, M, U = d['tris'], d['meta'], d['uvs']
    n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    area = np.linalg.norm(n, axis=1) / 2
    up = np.abs(n[:, 1]) / (np.linalg.norm(n, axis=1) + 1e-9) < 0.3
    c = T.mean(1)
    st = L['stations']
    S_ = np.array([s['s'] for s in st])
    cs = np.array([[s['centre'][0], s['centre'][2]] for s in st])
    nr = np.array([s['normal'] for s in st])
    k = np.argmin(np.hypot(c[:, None, 0] - cs[None, :, 0], c[:, None, 2] - cs[None, :, 1]), axis=1)
    sv = S_[k]
    lat = ((c[:, 0] - cs[k, 0]) * nr[k, 0] + (c[:, 2] - cs[k, 1]) * nr[k, 1])
    gy = np.array([s['centre'][1] for s in st])[k]
    out = {}
    for li, lot in enumerate(L['lots']):
        sg = 1 if lot['side'] == 'left' else -1
        sel = up & (sv >= lot['s0'] - 2) & (sv <= lot['s1'] + 2) & (lat * sg > lot['offset'] - 4) & (lat * sg < lot['offset'] + 25) \
            & (M[:, 2] == 0) & (M[:, 3] == 0)
        if not sel.any():
            continue
        tops = T[sel][..., 1].max(1) - gy[sel]
        h = float(np.percentile(tops, 95)) * FT
        fam_area = {}
        wins, warea = 0.0, 0.0
        for i in np.flatnonzero(sel):
            inf = info.get(int(M[i, 0]))
            if not inf or inf['family'] in ('sign', 'grass'):
                continue
            fam_area.setdefault(inf['family'], [0.0, np.zeros(3)])
            fam_area[inf['family']][0] += area[i]
            fam_area[inf['family']][1] += area[i] * np.array(inf['colour'])
            e1, e2 = U[i][1] - U[i][0], U[i][2] - U[i][0]
            uvA = abs(e1[0] * e2[1] - e1[1] * e2[0]) / 2
            wins += len(inf['windows']) * uvA / max(inf['w'] * inf['h'], 1)
            warea += area[i] * FT * FT
        if not fam_area:
            continue
        fam = max(fam_area, key=lambda f: fam_area[f][0])
        col = fam_area[fam][1] / max(fam_area[fam][0], 1e-9)
        # the roofline along the street: the top in thirds of the lot
        thirds = []
        for a, b in ((0, 1 / 3), (1 / 3, 2 / 3), (2 / 3, 1)):
            s0, s1 = lot['s0'] + (lot['s1'] - lot['s0']) * a, lot['s0'] + (lot['s1'] - lot['s0']) * b
            m_ = sel & (sv >= s0) & (sv <= s1)
            thirds.append(float(np.percentile(T[m_][..., 1].max(1) - gy[m_], 95)) * FT if m_.any() else h)
        out[li] = {'height_m': h, 'family': fam, 'colour': tuple(float(v) for v in col), 'win_density': wins / max(warea, 1e-9),
                   'roofline_m': thirds}
    return out


def towers(d, info, L, near_ft=300.0, far_ft=4000.0, cell_ft=60.0, min_h_m=30.0):
    """the original's skyline beyond the corridor: its tall upright faces gathered in cells and joined into towers (neighbouring cells
    of a like height): per tower its footprint (centre, the dominant facade direction, width, depth: game feet), height (m over its
    foot), material family and colour. Measurements only"""
    T, M = d['tris'], d['meta']
    n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    up = np.abs(n[:, 1]) / (np.linalg.norm(n, axis=1) + 1e-9) < 0.3
    c = T.mean(1)
    cs = np.array([[s['centre'][0], s['centre'][2]] for s in L['stations']])
    dist = np.min(np.hypot(c[:, None, 0] - cs[None, :, 0], c[:, None, 2] - cs[None, :, 1]), axis=1)
    sel = np.flatnonzero(up & (dist > near_ft) & (dist < far_ft) & (M[:, 3] == 0))
    cells = {}
    for i in sel:
        key = (int(c[i, 0] // cell_ft), int(c[i, 2] // cell_ft))
        cells.setdefault(key, []).append(i)
    tall = {k_: v for k_, v in cells.items() if (T[v][..., 1].max() - T[v][..., 1].min()) * FT > min_h_m}
    seen, out = set(), []
    for k_ in tall:
        if k_ in seen:
            continue
        st_, grp = [k_], []
        seen.add(k_)
        while st_:
            a = st_.pop()
            grp.append(a)
            for dx in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    b = (a[0] + dx, a[1] + dz)
                    if b in tall and b not in seen:
                        seen.add(b)
                        st_.append(b)
        idx = np.concatenate([tall[g] for g in grp])
        P = T[idx].reshape(-1, 3)
        y0, y1 = P[:, 1].min(), P[:, 1].max()
        xz = P[:, [0, 2]]
        cen = xz.mean(0)
        # the dominant facade direction: the area-weighted normal angle (mod 90 degrees)
        nn = n[idx][:, [0, 2]]
        ang = np.arctan2(nn[:, 1], nn[:, 0]) % (np.pi / 2)
        wgt = np.linalg.norm(n[idx], axis=1)
        a0 = float(np.angle(np.sum(wgt * np.exp(4j * ang))) / 4)
        ax_ = np.array([np.cos(a0), np.sin(a0)])
        ay_ = np.array([-ax_[1], ax_[0]])
        pu, pv = (xz - cen) @ ax_, (xz - cen) @ ay_
        fams = {}
        for i in idx:
            inf = info.get(int(M[i, 0]))
            if inf and inf['family'] not in ('sign', 'grass'):
                fams[inf['family']] = fams.get(inf['family'], 0) + 1
        fam = max(fams, key=fams.get) if fams else 'concrete'
        out.append({'centre': (float(cen[0]), float(y0), float(cen[1])), 'axis': (float(ax_[0]), float(ax_[1])),
                    'width_ft': float(pu.max() - pu.min()), 'depth_ft': float(pv.max() - pv.min()), 'height_m': float((y1 - y0) * FT),
                    'family': fam})
    return out


class GamePaint:
    """the original's road paint at a point (game feet x, z): its road triangles (the layout's road texture keys) with their uvs, the
    texture mirrored as the N64 strip mirrors it; yellow(x, z) -> True / False, None where no road triangle of the original lies"""
    ROAD = (0xfcf42347fee8b9d9, 0x53ab51a762c94273, 0xad6e4008eb97e856)

    def __init__(self, d, cell=8.0):
        sel = np.isin(d['meta'][:, 0], np.array(self.ROAD, np.uint64))
        self.T, self.U, self.K = d['tris'][sel], d['uvs'][sel], d['meta'][sel, 0]
        self.tex = {int(k): np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(int(h), int(w), 4)
                    for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']) if int(k) in self.ROAD}
        self.cell = cell
        self.grid = {}
        for i, t in enumerate(self.T):
            for gx in range(int(t[:, 0].min() // cell), int(t[:, 0].max() // cell) + 1):
                for gz in range(int(t[:, 2].min() // cell), int(t[:, 2].max() // cell) + 1):
                    self.grid.setdefault((gx, gz), []).append(i)

    def u_at(self, x, z):
        """the original's road texture u at (x, z) (texels, unmirrored), None off its road"""
        for i in self.grid.get((int(x // self.cell), int(z // self.cell)), []):
            (x0, z0), (x1, z1), (x2, z2) = [(q[0], q[2]) for q in self.T[i]]
            dd = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2)
            if abs(dd) < 1e-12:
                continue
            a = ((z1 - z2) * (x - x2) + (x2 - x1) * (z - z2)) / dd
            b = ((z2 - z0) * (x - x2) + (x0 - x2) * (z - z2)) / dd
            c = 1 - a - b
            if min(a, b, c) < -1e-6:
                continue
            return a * self.U[i][0][0] + b * self.U[i][1][0] + c * self.U[i][2][0]
        return None

    def w_of_u(self, Lp, Rp, u, w0):
        """where across a row (Lp..Rp, game feet) the original's road has texture u: bisection near w0 (0..1 across), or w0"""
        f = lambda w: self.u_at(Lp[0] + (Rp[0] - Lp[0]) * w, Lp[2] + (Rp[2] - Lp[2]) * w)
        a, b = max(0.0, w0 - 0.06), min(1.0, w0 + 0.06)
        fa, fb = f(a), f(b)
        if fa is None or fb is None or (fa - u) * (fb - u) > 0:
            return w0
        for _ in range(24):
            m = (a + b) / 2
            fm = f(m)
            if fm is None:
                return w0
            if (fa - u) * (fm - u) <= 0:
                b, fb = m, fm
            else:
                a, fa = m, fm
        return (a + b) / 2

    def yellow(self, x, z):
        for i in self.grid.get((int(x // self.cell), int(z // self.cell)), []):
            (x0, z0), (x1, z1), (x2, z2) = [(q[0], q[2]) for q in self.T[i]]
            dd = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2)
            if abs(dd) < 1e-12:
                continue
            a = ((z1 - z2) * (x - x2) + (x2 - x1) * (z - z2)) / dd
            b = ((z2 - z0) * (x - x2) + (x0 - x2) * (z - z2)) / dd
            c = 1 - a - b
            if min(a, b, c) < -1e-6:
                continue
            u = a * self.U[i][0][0] + b * self.U[i][1][0] + c * self.U[i][2][0]
            v = a * self.U[i][0][1] + b * self.U[i][1][1] + c * self.U[i][2][1]
            px = self.tex.get(int(self.K[i]))
            if px is None:
                return None
            h, w = px.shape[:2]
            mir = lambda q, n: (int(np.floor(q)) % (2 * n)) if (int(np.floor(q)) % (2 * n)) < n else 2 * n - 1 - (int(np.floor(q)) % (2 * n))
            p = px[mir(v, h), mir(u, w)].astype(float) / 255
            return bool(p[3] > 0.5 and p[0] > 0.45 and p[1] > 0.3 and p[2] < 0.6 * p[0] and p[0] - p[2] > 0.2)
        return None
