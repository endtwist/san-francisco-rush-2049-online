"""tools/parity/geom.py -- part A of the parity judge: the rebuilt stretch's geometry against the game's own track data (no rendering).

  python3.13 -I tools/parity/geom.py --out DIR [--export EXPORT_DIR] [--config tools/parity/config.json] [--trace TRACE.json]

  1 surface    the game's ground (its wheel ground query on the road resource) sampled every sampling.along_m along the stretch's centre
               line and every sampling.across_m across it, out to the game's walls (type 5 polys) or max_lateral_m; per sample the
               rebuilt visible ground (the highest up-facing rebuilt triangle at most ground_ceiling_m over the game's ground): its height
               difference and the angle between its normal and the game's ground frame's up axis
  2 edges      per station and side: the game's kerb (the first step of the game's ground of kerb_step_m or more going out from the
               centre) and wall (the first wall poly at car height) against the rebuilt kerb (the same step in the rebuilt ground) and the
               rebuilt solids (the first steep rebuilt triangle at band_m over the ground): lateral offsets
  3 keep-out   every rebuilt solid (all but the up-facing ground within floor_m of the game's ground) sampled every point_spacing_m: inside
               the drivable volume (the game's drivable samples, floor_m to car_height_m over the ground) or within eye_radius_m of the chase
               camera's envelope (the game's camera offsets behind / over / beside the car, keepout.camera, at every drivable sample and
               heading the road's +- yaw_deg; the recorded eye path too, when a trace is given)
  4 landmarks  the N64 scenery the stretch replaces (tools/rebuild/track4_layout.json: the game's own drawn triangles, trees and lamps)
               against the rebuild: building line and height per station and side, trees and lamps by position, rebuilt solids that close
               a view the N64 street left open (rays from the game's eye path), N64 triangles the runtime's corridor rule leaves drawn
Writes DIR/geom.json (every measure, pass / fail per check) and DIR/geom_*.png (plan views).
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw
from scipy.spatial import cKDTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402
from keepout import KeepOut  # noqa: E402

# rebuilt materials that are ground (the street's surface and what lies flat on it) and that are street furniture / foliage
GROUND_MATS = {'road_asphalt', 'start_check', 'cut_cracks', 'cut_manhole', 'cut_paint_yellow', 'road_patch_dark', 'road_patch_light',
               'road_puddle', 'road_wear', 'plate', 'gutter', 'slot_dark', 'rail_steel', 'kerb', 'kerb_stone', 'pavement', 'pavement_b',
               'pavement_c', 'plaza', 'grass', 'grate'}


# ------------------------------------------------------------------------------------------------ the samples

class Samples:
    """the stretch's station grid: station i, lateral j (metres, + left); game ground per sample; drivable = ground between the walls"""
    def __init__(self, L, cfg, road):
        s = cfg['sampling']
        self.S = C.Space(L['origin'])
        self.c, self.h, self.n, self.s = C.stations(L, s['along_m'])
        self.lat = np.arange(-s['max_lateral_m'], s['max_lateral_m'] + 1e-6, s['across_m'])
        latft = self.lat / C.FT
        P = self.c[:, None, :] + np.stack([self.n[:, None, 0] * latft[None], np.zeros((len(self.c), len(latft))),
                                           self.n[:, None, 1] * latft[None]], -1)
        P[..., 1] = self.c[:, None, 1] + s['query_above_ft']
        g = C.game_ground(P.reshape(-1, 3))
        # again from 1 ft over what the first query found (where a wheel's contact point is): the query takes the nearest poly up to
        # 5 ft over its point, so a first point well over the road can land on a roof or an awning's collision
        Q = P.reshape(-1, 3).copy()
        Q[:, 1] = np.where(g['hit'], g['y'], Q[:, 1] - s['query_above_ft']) + 1.0
        g2 = C.game_ground(Q)
        g = {k: np.where(g2['hit'][:, None] if g2[k].ndim == 2 else g2['hit'], g2[k], g[k]) for k in g2}
        g['hit'] = g2['hit']
        shp = P.shape[:2]
        self.hit = g['hit'].reshape(shp)
        self.gy_ft = g['y'].reshape(shp)
        self.up = g['up'].reshape(shp + (3,))
        self.P = P
        # the game's walls along each station's normal at car height: lateral distance (m) left (+) and right (-)
        ends, ys, _ = road.walls()
        self.wall = np.full((len(self.c), 2), np.inf)
        a, e = ends[:, 0], ends[:, 1] - ends[:, 0]
        for i in range(len(self.c)):
            o, gy = self.c[i, [0, 2]], self.c[i, 1]
            okh = (ys[:, 0] < gy + 4) & (ys[:, 1] > gy + 1)
            for k, sg in enumerate((1, -1)):
                d = self.n[i] * sg
                den = d[0] * (-e[:, 1]) - d[1] * (-e[:, 0])
                r = a - o
                with np.errstate(divide='ignore', invalid='ignore'):
                    t = (r[:, 0] * (-e[:, 1]) - r[:, 1] * (-e[:, 0])) / den
                    u = (d[0] * r[:, 1] - d[1] * r[:, 0]) / den
                ok = okh & (np.abs(den) > 1e-9) & (t > 0) & (u >= 0) & (u <= 1)
                if ok.any():
                    self.wall[i, k] = t[ok].min() * C.FT
        self.drivable = self.hit & (self.lat[None, :] < self.wall[:, 0:1]) & (-self.lat[None, :] < self.wall[:, 1:2])
        # glTF space
        flat = P.reshape(-1, 3)
        self.pg = self.S.gltf(flat).reshape(shp + (3,))
        self.gy = self.S.gltf(np.c_[flat[:, 0], self.gy_ft.ravel(), flat[:, 2]])[:, 1].reshape(shp)
        self.cg = self.S.gltf(self.c)
        ng = np.stack([-self.n[:, 0], np.zeros(len(self.n)), self.n[:, 1]], 1)   # glTF x is the game's -x
        hg = np.stack([-self.h[:, 0], np.zeros(len(self.h)), self.h[:, 1]], 1)
        self.ng, self.hg = ng, hg
        self.tree = cKDTree(self.cg[:, [0, 2]])
        self.road_y = road.segs[:, 1]   # each road segment origin's height (feet): a start for ground queries off the stretch

    def locate(self, pts):
        """glTF points (n, 3) -> station index, lateral (m, + left), the game's ground y (glTF; nan off the grid), drivable"""
        _, i = self.tree.query(pts[:, [0, 2]])
        d = pts[:, [0, 2]] - self.cg[i][:, [0, 2]]
        lat = (d * self.ng[i][:, [0, 2]]).sum(1)
        j = np.round((lat - self.lat[0]) / (self.lat[1] - self.lat[0])).astype(int)
        on = (j >= 0) & (j < len(self.lat))
        jj = np.clip(j, 0, len(self.lat) - 1)
        gy = np.where(on & self.hit[i, jj], self.gy[i, jj], np.nan)
        return i, lat, gy, on & self.drivable[i, jj]


def visible_ground(scene, grid, xz, ceiling, skip=None):
    """per point: the highest up-facing rebuilt triangle at or under `ceiling` (y), its index (-1: none); `skip`: triangles that are not
    ground (the objects matched to the N64 one at their place: an original tree's or lamp's base)"""
    pi, ti, yy = grid.heights(xz)
    ok = (scene.normal[ti, 1] > 0.5) & (yy <= ceiling[pi])
    if skip is not None:
        ok &= ~skip[ti]
    pi, ti, yy = pi[ok], ti[ok], yy[ok]
    best, bt = np.full(len(xz), -np.inf), np.full(len(xz), -1)
    o = np.lexsort((yy, pi))
    pi, ti, yy = pi[o], ti[o], yy[o]
    last = np.r_[pi[1:] != pi[:-1], True] if len(pi) else np.zeros(0, bool)
    best[pi[last]] = yy[last]
    bt[pi[last]] = ti[last]
    return best, bt


def clusters(pts, vals, cell=2.0, top=15):
    """failing points grouped in cell-metre squares (xz): the worst value per square, its count; worst first"""
    if len(pts) == 0:
        return []
    k = np.floor(pts[:, [0, 2]] / cell).astype(np.int64)
    key = k[:, 0] * 1000003 + k[:, 1]
    out = {}
    for n, kk in enumerate(key):
        b = out.get(kk)
        if b is None or abs(vals[n]) > abs(vals[b[0]]):
            out[kk] = [n, (b[1] if b else 0) + 1]
        else:
            b[1] += 1
    rows = sorted(out.values(), key=lambda r: -abs(vals[r[0]]))
    # neighbouring squares of one spot: keep the worst within 2 cells
    keep = []
    for n, cnt in rows:
        if all(np.linalg.norm(pts[n, [0, 2]] - pts[m, [0, 2]]) > 2 * cell for m, _ in keep):
            keep.append((n, cnt))
        if len(keep) >= top:
            break
    return keep


# ------------------------------------------------------------------------------------------------ plan view images

class Plan:
    def __init__(self, xz, px_per_m=3.0, pad=36.0):
        self.x0, self.z0 = xz.min(0) - pad
        x1, z1 = xz.max(0) + pad
        self.k = px_per_m
        self.w, self.h = int((x1 - self.x0) * px_per_m), int((z1 - self.z0) * px_per_m)
        self.img = Image.new('RGB', (self.w, self.h), (24, 24, 28))
        self.d = ImageDraw.Draw(self.img)

    def uv(self, p):
        return ((p[..., 0] - self.x0) * self.k, (p[..., 2] - self.z0) * self.k)

    def dots(self, p, colours, r=1.0):
        u, v = self.uv(p)
        if len(colours) == 1:
            colours = [colours[0]] * len(u)
        for a, b, c in zip(u, v, colours):
            self.d.rectangle([a - r, b - r, a + r, b + r], fill=tuple(int(x) for x in c))

    def ring(self, p, label, colour=(255, 255, 255)):
        u, v = self.uv(np.asarray(p, float)[None])
        self.d.ellipse([u[0] - 9, v[0] - 9, u[0] + 9, v[0] + 9], outline=colour, width=2)
        self.d.text((u[0] + 11, v[0] - 6), label, fill=colour)

    def legend(self, lines):
        for k, l in enumerate(lines):
            self.d.text((8, 8 + 14 * k), l, fill=(230, 230, 230))

    def save(self, path):
        self.img.save(path)


def diverging(v, scale):
    t = np.clip(v / scale, -1, 1)
    r = np.where(t > 0, 255, 255 * (1 + t))
    b = np.where(t < 0, 255, 255 * (1 - t))
    g = 255 * (1 - np.abs(t))
    return np.stack([r, g, b], 1) * 0.9


# ------------------------------------------------------------------------------------------------ 1 surface

def check_surface(sm, scene, grid, cfg, out):
    c = cfg['surface']
    m = sm.drivable
    pts = sm.pg[m]
    gy = sm.gy[m]
    best, bt = visible_ground(scene, grid, pts[:, [0, 2]], gy + c['ground_ceiling_m'], skip=scene.is_matched)
    hole = ~np.isfinite(best) | (best < gy - c['hole_below_m'])
    dh = np.where(hole, np.nan, best - gy)
    up_g = sm.up[m].copy()
    up_g = np.stack([-up_g[:, 0], up_g[:, 1], up_g[:, 2]], 1)
    up_g /= np.linalg.norm(up_g, axis=1, keepdims=True)
    nr = scene.normal[np.maximum(bt, 0)]
    ang = np.degrees(np.arccos(np.clip((nr * up_g).sum(1), -1, 1)))
    ang = np.where(hole, np.nan, ang)
    bad_h = hole | (np.abs(np.nan_to_num(dh)) > c['dh_m'])
    bad_n = ~hole & (ang > c['normal_deg'])
    bad = bad_h | bad_n
    frac = float(bad.mean())
    hard = int((hole | (np.abs(np.nan_to_num(dh)) > c['hard_dh_m'])).sum())
    ok = frac <= c['fail_fraction'] and hard == 0
    adh = np.abs(dh[~hole])
    mats = scene.material[np.maximum(bt, 0)]
    I, J = np.nonzero(m)
    worst, ring = [], []
    score = np.where(hole, 9.0, np.nan_to_num(dh))
    picks = [(np.flatnonzero(bad & ~hole)[n], cnt) for n, cnt in clusters(pts[bad & ~hole], score[bad & ~hole], top=15)]
    picks += [(np.flatnonzero(hole)[n], cnt) for n, cnt in clusters(pts[hole], score[hole], top=8)]
    for k, cnt in picks:
        ring.append(pts[k])
        worst.append({'where': C.where(pts[k]), 's_m': round(float(sm.s[I[k]] * C.FT), 1), 'lateral_m': round(float(sm.lat[J[k]]), 2),
                      'dh_cm': None if hole[k] else round(float(dh[k] * 100), 1), 'normal_deg': None if hole[k] else round(float(ang[k]), 2),
                      'rebuilt': 'no rebuilt ground' if hole[k] else str(mats[k]), 'samples_near': int(cnt)})
    # by material: where the error lives
    by = {}
    for mt in np.unique(mats[~hole]):
        s = (mats == mt) & ~hole
        by[str(mt)] = {'samples': int(s.sum()), 'median_dh_cm': round(float(np.median(dh[s]) * 100), 1),
                       'p95_abs_dh_cm': round(float(np.percentile(np.abs(dh[s]), 95) * 100), 1), 'fail': int(bad[s].sum())}
    # heat map
    pl = Plan(sm.cg[:, [0, 2]])
    col = diverging(np.nan_to_num(dh), 0.15)
    col[hole] = (255, 0, 255)
    pl.dots(pts, col, 0.8)
    for k, p in enumerate(ring):
        pl.ring(p, str(k))
    pl.legend(['1 surface: rebuilt visible ground - game ground (red above, blue below, full at +-15 cm; magenta: no rebuilt ground)',
               f'{bad.sum()} of {len(bad)} samples past |dh| {c["dh_m"]*100:.0f} cm / normal {c["normal_deg"]} deg; rings: worst spots'])
    pl.save(os.path.join(out, 'geom_1_surface.png'))
    return {'check': '1 surface', 'pass': bool(ok), 'samples': int(len(bad)), 'fail': int(bad.sum()), 'fail_fraction': round(frac, 4),
            'holes': int(hole.sum()), 'past_dh': int(bad_h.sum()), 'past_normal': int(bad_n.sum()), 'past_hard': hard,
            'abs_dh_cm': {q: round(float(np.percentile(adh, p) * 100), 1) for q, p in (('p50', 50), ('p95', 95), ('p99', 99), ('max', 100))} if len(adh) else {},
            'normal_deg': {q: round(float(np.nanpercentile(ang, p)), 2) for q, p in (('p50', 50), ('p95', 95), ('max', 100))} if len(adh) else {},
            'by_material': by, 'worst': worst, 'image': 'geom_1_surface.png'}


# ------------------------------------------------------------------------------------------------ 2 edges

def first_step(y, valid, start, step, direction):
    """from column `start` outward: the first column whose height is `step` or more over its inner neighbour's (-1: none)"""
    n = len(y)
    j = start
    while 0 <= j + direction < n:
        a, b = j, j + direction
        if not (valid[a] and valid[b]):
            return -1
        if y[b] - y[a] >= step:
            return b
        j = b
    return -1


def refine(T, idx, keep, max_edge=4.0):
    """large triangles split in four until no edge is longer than max_edge (metres), the pieces `keep` refuses dropped on the way (a
    backdrop plane hundreds of metres across is sampled where it meets the course, not everywhere)"""
    out_t, out_i = [], []
    while len(T):
        e = np.max(np.stack([np.linalg.norm(T[:, 1] - T[:, 0], axis=1), np.linalg.norm(T[:, 2] - T[:, 1], axis=1),
                             np.linalg.norm(T[:, 0] - T[:, 2], axis=1)]), 0)
        small = e <= max_edge
        out_t.append(T[small]); out_i.append(idx[small])
        T, idx, e = T[~small], idx[~small], e[~small]
        if not len(T):
            break
        ok = keep(T, e)
        T, idx = T[ok], idx[ok]
        a, b, c = T[:, 0], T[:, 1], T[:, 2]
        ab, bc, ca = (a + b) / 2, (b + c) / 2, (c + a) / 2
        T = np.concatenate([np.stack(q, 1) for q in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca))])
        idx = np.tile(idx, 4)
    return np.concatenate(out_t), np.concatenate(out_i)


def solid_points(scene, sel, spacing, keep=None, point_filter=None):
    """points over the selected triangles' surfaces, about `spacing` apart; with their triangle index"""
    T = scene.tris[sel]
    idx = np.flatnonzero(sel)
    if keep is not None:
        T, idx = refine(T, idx, keep)
    e = max(spacing, 1e-3)
    lens = np.maximum(np.linalg.norm(T[:, 1] - T[:, 0], axis=1), np.linalg.norm(T[:, 2] - T[:, 0], axis=1))
    k = np.clip(np.ceil(lens / e).astype(int), 1, 200)
    pts, tri = [], []
    for kk in np.unique(k):
        g = np.linspace(0, 1, kk + 1)
        B = np.array([(a, b) for a in g for b in g if a + b <= 1 + 1e-9])
        sel_k = np.flatnonzero(k == kk)
        per = max(1, 2_000_000 // len(B))
        for c0 in range(0, len(sel_k), per):   # in pieces: a few million points at a time
            s = sel_k[c0:c0 + per]
            Ts = T[s]
            p = (Ts[:, None, 0] + B[None, :, 0:1] * (Ts[:, None, 1] - Ts[:, None, 0]) + B[None, :, 1:2] * (Ts[:, None, 2] - Ts[:, None, 0])).reshape(-1, 3)
            ti = np.repeat(idx[s], len(B))
            if point_filter is not None:
                ok = point_filter(p)
                p, ti = p[ok], ti[ok]
            pts.append(p.astype(np.float32))
            tri.append(ti.astype(np.int32))
    return np.concatenate(pts).astype(np.float64), np.concatenate(tri)


def check_edges(sm, scene, grid, solids, cfg, out):
    c = cfg['edges']
    j0 = int(np.argmin(np.abs(sm.lat)))
    # rebuilt visible ground on the whole grid (not only the drivable part: the kerb's top is past it at times)
    allp = sm.pg.reshape(-1, 3)
    ceil = np.where(np.isfinite(sm.gy), sm.gy, sm.cg[:, None, 1] + np.zeros_like(sm.gy)).ravel() + cfg['surface']['ground_ceiling_m']
    rb, _ = visible_ground(scene, grid, allp[:, [0, 2]], ceil)
    rb = rb.reshape(sm.gy.shape)
    sp, st = solids
    i_s, lat_s, gy_s, _ = sm.locate(sp)
    hgt = sp[:, 1] - gy_s
    band = np.isfinite(hgt) & (hgt >= c['band_m'][0]) & (hgt <= c['band_m'][1])
    near = np.full((len(sm.c), 2), np.inf)   # the nearest rebuilt solid at car height, per station and side
    for k, sg in enumerate((1, -1)):
        sel = band & (lat_s * sg > 0)
        np.minimum.at(near[:, k], i_s[sel], (lat_s * sg)[sel])
    rows, bad = [], []
    for i in range(len(sm.c)):
        for k, sg in enumerate((1, -1)):
            side = 'left' if sg > 0 else 'right'
            gk = first_step(sm.gy[i], sm.hit[i], j0, c['kerb_step_m'], sg)
            kg = sm.lat[gk] * sg if gk >= 0 else None
            # the rebuilt kerb: the first rebuilt step from the centre, looked for up to the game's kerb + 1.5 m (or its wall)
            rk = first_step(rb[i], np.isfinite(rb[i]), j0, c['kerb_step_m'], sg)
            kr = sm.lat[rk] * sg if rk >= 0 else None
            lim = (kg + 1.5) if kg is not None else (sm.wall[i, k] if np.isfinite(sm.wall[i, k]) else c.get('search_m', 15.0))
            if kr is not None and kr > lim:
                kr = None
            wg = sm.wall[i, k] if np.isfinite(sm.wall[i, k]) else None
            wr = float(near[i, k]) if np.isfinite(near[i, k]) else None
            r = {'i': i, 's_m': round(float(sm.s[i] * C.FT), 1), 'side': side, 'kerb_game': kg, 'kerb_rebuilt': kr, 'wall_game': wg, 'wall_rebuilt': wr}
            why = []
            if kg is not None and (kr is None or abs(kr - kg) > c['kerb_m']):
                why.append('kerb ' + ('missing in the rebuild' if kr is None else f'{(kr - kg) * 100:+.0f} cm'))
            if kg is None and kr is not None and (wg is None or kr < wg - 0.05):
                why.append(f'rebuilt kerb at {kr:.2f} m where the game has none')
            if wr is not None and wr < (wg if wg is not None else np.inf) - c['wall_in_front_m'] and (wg is not None or wr < sm.wall[i, k]):
                why.append(f'rebuilt solid {((wg or 0) - wr) * 100:.0f} cm in front of the game wall' if wg else f'rebuilt solid at {wr:.2f} m, no game wall')
            if wg is not None and (wr is None or wr > wg + c['wall_behind_m']):
                why.append('game wall with no rebuilt solid' + ('' if wr is None else f' ({(wr - wg) * 100:.0f} cm behind it)'))
            r['fail'] = why
            rows.append(r)
            if why:
                bad.append(r)
    n = len(rows)
    ok = len(bad) / max(n, 1) <= c['fail_fraction']

    def off(a, b):
        v = [r[b] - r[a] for r in rows if r[a] is not None and r[b] is not None]
        return {'n': len(v), 'median_cm': round(float(np.median(v) * 100), 1), 'p95_abs_cm': round(float(np.percentile(np.abs(v), 95) * 100), 1)} if v else {'n': 0}
    pl = Plan(sm.cg[:, [0, 2]])
    for r in rows:
        i, sg = r['i'], (1 if r['side'] == 'left' else -1)
        base = sm.cg[i]
        for key, colour in (('kerb_game', (90, 200, 90)), ('kerb_rebuilt', (255, 230, 60)), ('wall_game', (90, 140, 255)), ('wall_rebuilt', (255, 120, 60))):
            if r[key] is not None:
                pl.dots((base + sm.ng[i] * r[key] * sg)[None], [colour], 0.9)
        if r['fail']:
            pl.dots((base + sm.ng[i] * (r['wall_game'] or r['kerb_game'] or 3) * sg)[None], [(255, 0, 255)], 2.0)
    pl.legend(['2 edges: game kerb green, rebuilt kerb yellow, game wall blue, rebuilt solid (car height) orange; magenta: station sides failing'])
    pl.save(os.path.join(out, 'geom_2_edges.png'))
    # the failing sides as runs of stations
    runs = []
    for side in ('left', 'right'):
        cur = None
        for r in rows:
            if r['side'] != side:
                continue
            if r['fail']:
                if cur and r['i'] - cur['i1'] <= 2 and cur['why0'] == r['fail'][0].split(' ')[0]:
                    cur['i1'] = r['i']; cur['s1'] = r['s_m']; cur['n'] += 1; cur['worst'].extend(r['fail'])
                else:
                    cur = {'side': side, 'i1': r['i'], 's0': r['s_m'], 's1': r['s_m'], 'n': 1, 'why0': r['fail'][0].split(' ')[0], 'worst': list(r['fail']),
                           'at': C.where(sm.cg[r['i']])}
                    runs.append(cur)
    for u in runs:
        u['example'] = u['worst'][0]
        del u['worst'], u['i1'], u['why0']
    runs.sort(key=lambda u: -u['n'])
    return {'check': '2 edges', 'pass': bool(ok), 'station_sides': n, 'fail': len(bad), 'kerb_offset': off('kerb_game', 'kerb_rebuilt'),
            'wall_offset': off('wall_game', 'wall_rebuilt'), 'runs': runs[:25], 'image': 'geom_2_edges.png'}


# ------------------------------------------------------------------------------------------------ 3 keep-out

def check_keepout(sm, scene, all_solids, ko, cfg, out):
    """every rebuilt solid point (the additions: not the objects matched to the N64 object at their place) against the shared keep-out
    (tools/parity/keepout.py): in the car's volume over the game's course, anywhere on the track, or at the chase camera's eye"""
    c = cfg['keepout']
    S = sm.S
    sp, st = all_solids
    g = S.game(sp)
    near = ko.near(g)
    sp, st, g = sp[near], st[near], g[near]
    car, eye = ko.test(g)
    E = S.gltf(ko.eyes)
    hits = car | eye
    hp = np.flatnonzero(hits)
    t = st[hp]
    merged_nodes = np.isin(scene.node[t], ['static', 'lit', 'overhead_lit', 'trees', 'skyline', 'furniture_lit'])
    names = np.where(merged_nodes, np.char.add(np.char.add(scene.node[t], '/'), scene.material[t]),
                     np.char.add(np.char.add(np.char.add(scene.node[t], ' ('), scene.material[t]), ')'))
    uname, nid = np.unique(names, return_inverse=True)
    cell = np.floor(sp[hp][:, [0, 2]] / 3.0).astype(np.int64) * merged_nodes[:, None]
    key = (nid.astype(np.int64) * 1_000_003 + cell[:, 0]) * 1_000_003 + cell[:, 1]
    uk, grp = np.unique(key, return_inverse=True)
    rows = []
    order = np.argsort(grp, kind='stable')
    for m in np.split(order, np.flatnonzero(np.diff(grp[order])) + 1) if len(order) else []:
        p = sp[hp[m]]
        rows.append({'object': str(uname[nid[m][0]]), 'centre': p.mean(0), 'car_points': int(car[hp[m]].sum()), 'eye_points': int(eye[hp[m]].sum()),
                     'lo': p.min(0), 'hi': p.max(0), 'sample': p[np.linspace(0, len(p) - 1, min(len(p), 40)).astype(int)]})
    merged = []
    for r in sorted(rows, key=lambda r: -(r['car_points'] + r['eye_points'])):
        m = next((q for q in merged if q['object'] == r['object'] and np.linalg.norm(q['centre'][[0, 2]] - r['centre'][[0, 2]]) < 6.0), None)
        if m:
            m['car_points'] += r['car_points']; m['eye_points'] += r['eye_points']
            m['lo'] = np.minimum(m['lo'], r['lo']); m['hi'] = np.maximum(m['hi'], r['hi'])
            m['sample'] = np.concatenate([m['sample'], r['sample']])[:200]
        else:
            merged.append(dict(r))
    in_stretch = lambda p: sm.tree.query(p[[0, 2]])[0] < cfg['sampling']['max_lateral_m']
    for m in merged:
        m['where'] = C.where(m['centre'])
        m['size_m'] = [round(float(v), 1) for v in (m['hi'] - m['lo'])]
        m['stretch'] = bool(in_stretch(m['centre']))
        m['centre'] = [round(float(v), 2) for v in m['centre']]
        m['points'] = np.round(m.pop('sample'), 2).tolist()   # where it intrudes (a sample)
        del m['lo'], m['hi']
    # plan view: over the box of everything found and the stretch
    pts_all = np.concatenate([sm.cg[:, [0, 2]], np.array([m['centre'] for m in merged]).reshape(-1, 3)[:, [0, 2]]])
    pl = Plan(pts_all, px_per_m=2.0)
    course = ko.course
    cg = S.gltf(np.c_[course.x0 + (np.nonzero(course.course)[1][::9] + 0.5) * course.cell, np.zeros(len(np.nonzero(course.course)[1][::9])),
                      course.z0 + (np.nonzero(course.course)[0][::9] + 0.5) * course.cell])
    pl.dots(cg, [(60, 60, 70)], 0.6)
    pl.dots(E[::11], [(40, 90, 130)], 0.6)
    pl.dots(sp[car][::3], [(255, 60, 60)], 0.9)
    pl.dots(sp[eye & ~car][::3], [(255, 200, 40)], 0.9)
    for k, m in enumerate(merged[:40]):
        pl.ring(m['centre'], str(k))
    pl.legend(['3 keep-out: the game course grey, camera envelope blue; rebuilt solid in the car volume red, at the eye yellow; rings: objects (report order)'])
    pl.save(os.path.join(out, 'geom_3_keepout.png'))
    return {'check': '3 keep-out', 'pass': not merged, 'objects': len(merged), 'exempt_n64_matched': sorted(scene.matched), 'objects_outside_stretch': sum(not m['stretch'] for m in merged),
            'car_points': int(car.sum()), 'eye_points': int((eye & ~car).sum()), 'envelope_points': int(len(E)), 'list': merged,
            'image': 'geom_3_keepout.png'}


# ------------------------------------------------------------------------------------------------ 4 landmarks

def building_lines(sm, pts, cfg):
    """per station and side: the nearest point of `pts` in the height band (the building line, m) and the highest point within 10 m
    behind it (its top over the game's ground)"""
    c = cfg['landmarks']
    i, lat, gy, _ = sm.locate(pts)
    gy = np.where(np.isfinite(gy), gy, sm.cg[i, 1])
    h = pts[:, 1] - gy
    line = np.full((len(sm.c), 2), np.nan)
    top = np.full((len(sm.c), 2), np.nan)
    inb = (h >= c['band_m'][0]) & (h <= c['band_m'][1])
    for k, sg in enumerate((1, -1)):
        side = lat * sg > 0
        L = np.full(len(sm.c), np.inf)
        np.minimum.at(L, i[inb & side], (lat * sg)[inb & side])
        line[:, k] = np.where(np.isfinite(L), L, np.nan)
        behind = side & np.isfinite(L[i]) & (lat * sg <= L[i] + 10)
        T = np.full(len(sm.c), -np.inf)
        np.maximum.at(T, i[behind], h[behind])
        top[:, k] = np.where(np.isfinite(T), T, np.nan)
    return line, top


class Voxels:
    """occupied 1 m cells of a point set, as a dense grid over a shared box"""
    def __init__(self, p, cell, lo, hi):
        self.cell, self.lo = cell, lo
        self.shape = tuple((np.ceil((hi - lo) / cell)).astype(int) + 1)
        self.occ = np.zeros(self.shape, bool)
        v = np.floor((p - lo) / cell).astype(np.int64)
        self.occ[v[:, 0], v[:, 1], v[:, 2]] = True

    def depths(self, origin, dirs, step, nmax):
        """distance (m) to the first occupied cell along each ray (inf: none within nmax steps)"""
        out = np.full(len(dirs), np.inf)
        k = np.arange(1, nmax + 1) * step
        p = origin[None, None, :] + dirs[:, None, :] * k[None, :, None]
        v = np.floor((p - self.lo) / self.cell).astype(np.int64)
        inside = np.all((v >= 0) & (v < np.array(self.shape)), axis=2)
        v = np.where(inside[..., None], v, 0)
        hit = self.occ[v[..., 0], v[..., 1], v[..., 2]] & inside
        any_ = hit.any(1)
        out[any_] = k[np.argmax(hit[any_], axis=1)]
        return out


def silhouette(tris, eye, fwd, W=320, H=180, fov_deg=69.02, near=0.3):
    """the image (H x W bool) the triangles cover from a game camera (eye, forward; y up; the game's vertical field of view)"""
    f = np.asarray(fwd, float); f /= np.linalg.norm(f)
    r = np.cross(f, [0, 1, 0]); r /= max(np.linalg.norm(r), 1e-9)
    u = np.cross(r, f)
    t = np.tan(np.radians(fov_deg) / 2)
    d = tris - eye
    z = d @ f
    x = (d @ r) / t / (W / H)
    y = (d @ u) / t
    img = Image.new('1', (W, H), 0)
    dr = ImageDraw.Draw(img)
    front = (z > near).all(1)
    # in front: projected directly; straddling the near plane: clipped to it
    for k in np.flatnonzero(front | ((z > near).any(1))):
        if front[k]:
            P = [(x[k, i], y[k, i], z[k, i]) for i in range(3)]
        else:
            P = []
            for i in range(3):
                a, b = i, (i + 1) % 3
                za, zb = z[k, a], z[k, b]
                if za > near:
                    P.append((x[k, a], y[k, a], za))
                if (za > near) != (zb > near):
                    w = (near - za) / (zb - za)
                    P.append((x[k, a] + w * (x[k, b] - x[k, a]), y[k, a] + w * (y[k, b] - y[k, a]), near))
            if len(P) < 3:
                continue
        pts = [((px / pz + 1) / 2 * W, (1 - py / pz) / 2 * H) for px, py, pz in P]
        xs = [q[0] for q in pts]; ys = [q[1] for q in pts]
        if max(xs) < 0 or min(xs) > W or max(ys) < 0 or min(ys) > H:
            continue
        dr.polygon(pts, fill=1)
    return np.asarray(img, bool)


def skyline_rows(m):
    has = m.any(0)
    return np.where(has, np.argmax(m, 0), m.shape[0]).astype(float)


def check_landmarks(sm, scene, solids, L, cfg, out):
    c = cfg['landmarks']
    S = sm.S
    n64 = S.gltf(np.array(L['n64'], float))   # (n, 3, 3)
    e1, e2 = n64[:, 1] - n64[:, 0], n64[:, 2] - n64[:, 0]
    a = np.linalg.norm(np.cross(e1, e2), axis=1)
    g = np.linspace(0, 1, 9)
    B = np.array([(u, v) for u in g for v in g if u + v <= 1 + 1e-9])
    # N64 triangles are large: sample by area (about 0.5 m apart)
    pts64 = []
    for t, ar in zip(n64, a):
        k = int(np.clip(np.sqrt(ar) / 0.5, 1, 60))
        gg = np.linspace(0, 1, k + 1)
        BB = np.array([(u, v) for u in gg for v in gg if u + v <= 1 + 1e-9])
        pts64.append(t[0] + BB[:, 0:1] * (t[1] - t[0]) + BB[:, 1:2] * (t[2] - t[0]))
    pts64 = np.concatenate(pts64)
    sp, st = solids
    bld = ~np.isin(scene.node[st], [n for n in np.unique(scene.node) if n.startswith(('lamp', 'hydrant', 'bin', 'ac_', 'door', 'board'))])
    bld &= ~np.isin(scene.material[st], ['bark', 'cut_leaves', 'foliage', 'emit_bulb'])
    rp = sp[bld]
    l64, t64 = building_lines(sm, pts64, cfg)
    lrb, trb = building_lines(sm, rp, cfg)
    rows = []
    for i in range(len(sm.c)):
        for k, side in enumerate(('left', 'right')):
            why = []
            if np.isfinite(l64[i, k]) and np.isfinite(lrb[i, k]) and abs(lrb[i, k] - l64[i, k]) > c['line_m']:
                why.append(f'building line {lrb[i, k] - l64[i, k]:+.1f} m')
            elif np.isfinite(l64[i, k]) != np.isfinite(lrb[i, k]):
                why.append('N64 building, none rebuilt' if np.isfinite(l64[i, k]) else 'rebuilt building where the N64 has none')
            if np.isfinite(t64[i, k]) and np.isfinite(trb[i, k]) and t64[i, k] > 3:
                r = trb[i, k] / t64[i, k]
                if not (c['height_ratio'][0] <= r <= c['height_ratio'][1]):
                    why.append(f'height {trb[i, k]:.0f} m vs N64 {t64[i, k]:.0f} m')
            if why:
                wall = bool(np.isfinite(sm.wall[i, k]))
                strict = wall and why[0].startswith(('building line', 'N64 building'))
                rows.append({'i': i, 's_m': round(float(sm.s[i] * C.FT), 1), 'side': side, 'why': why, 'strict': strict})
    runs = []
    for side in ('left', 'right'):
        cur = None
        for r in [r for r in rows if r['side'] == side]:
            kind = r['why'][0].split(' ')[0] + str(r['strict'])
            if cur and r['i'] - cur['i1'] <= 4 and cur['kind'] == kind:
                cur['i1'] = r['i']; cur['s1'] = r['s_m']; cur['n'] += 1
            else:
                cur = {'side': side, 'kind': kind, 's0': r['s_m'], 's1': r['s_m'], 'i1': r['i'], 'n': 1, 'example': '; '.join(r['why']), 'strict': r['strict'],
                       'at': C.where(sm.cg[r['i']])}
                runs.append(cur)
    runs = [r for r in runs if r['n'] >= 3]   # at least 1.5 m of street
    for r in runs:
        del r['i1'], r['kind']
    # trees and lamps
    trees64 = S.gltf(np.array([t['base'] for t in L['trees']], float))
    lamps64 = S.gltf(np.array([[l['head'][0], l['ground'], l['head'][2]] for l in L['lamps']], float))
    bark = sp[scene.material[st] == 'bark']
    trees_rb = []
    if len(bark) and np.isfinite(bark[:, 1] - sm.locate(bark)[2]).any():
        hb = bark[:, 1] - sm.locate(bark)[2]
        low = bark[np.isfinite(hb) & (hb < 1.5)]
        k = np.floor(low[:, [0, 2]] / 1.5).astype(int)
        _, inv = np.unique(k, axis=0, return_inverse=True)
        cent = np.array([low[inv.ravel() == u].mean(0) for u in range(inv.max() + 1)])
        # one trunk per 3 m
        for p in cent:
            if all(np.linalg.norm(p[[0, 2]] - q[[0, 2]]) > 3 for q in trees_rb):
                trees_rb.append(p)
    trees_rb = np.array(trees_rb).reshape(-1, 3)
    lamp_nodes = sorted({n for n in np.unique(scene.node) if n.startswith('lamp_') and not n.endswith('glow')})
    lamps_rb = np.array([sp[scene.node[st] == n].mean(0) for n in lamp_nodes if (scene.node[st] == n).any()]).reshape(-1, 3)

    def match(a, b, tol, what):
        bad = []
        if len(b) == 0:
            return [{'what': what, 'n64': C.where(p), 'nearest_m': None} for p in a], []
        d, _ = cKDTree(b[:, [0, 2]]).query(a[:, [0, 2]])
        bad = [{'what': what, 'n64': C.where(p), 'nearest_m': round(float(x), 1)} for p, x in zip(a, d) if x > tol]
        extra = []
        if len(a):
            d2, _ = cKDTree(a[:, [0, 2]]).query(b[:, [0, 2]])
            extra = [{'what': what, 'rebuilt': C.where(p), 'nearest_n64_m': round(float(x), 1)} for p, x in zip(b, d2) if x > tol]
        return bad, extra
    tb, te = match(trees64, trees_rb, c['tree_m'], 'tree')
    # the matched objects (n64_match): each one's base against its N64 object's, strictly (heights are not judged: the N64 trees are
    # sprites about 2 m tall)
    import re as _re
    fp = []
    tol = c.get('matched_footprint_m', 0.5)
    for node, why in scene.matched.items():
        sel = scene.node[st] == node
        if node.startswith('lamp_') and _re.search(r'lamps\[(\d+)\]', str(why)):
            k = int(_re.search(r'lamps\[(\d+)\]', str(why)).group(1))
            p = sp[sel]
            if not len(p):
                fp.append({'object': node, 'n64': f'lamps[{k}]', 'off_m': None, 'why': 'no geometry near the street'}); continue
            base = p[p[:, 1] < p[:, 1].min() + 0.5].mean(0)
            off = float(np.linalg.norm(base[[0, 2]] - lamps64[k, [0, 2]]))
            if off > tol:
                fp.append({'object': node, 'n64': f'lamps[{k}]', 'off_m': round(off, 2), 'rebuilt_base': C.where(base), 'n64_base': C.where(lamps64[k])})
        elif 'trees[' in str(why):
            for k in map(int, _re.findall(r'trees\[(\d+)\]', str(why))):
                d = np.linalg.norm(trees_rb[:, [0, 2]] - trees64[k, [0, 2]], axis=1) if len(trees_rb) else np.array([np.inf])
                if d.min() > tol:
                    fp.append({'object': node, 'n64': f'trees[{k}]', 'off_m': None if not np.isfinite(d.min()) else round(float(d.min()), 2),
                               'n64_base': C.where(trees64[k])})
    lb, le = match(lamps64, lamps_rb, c['lamp_m'], 'lamp')
    # occlusion: rays from the game's eye path, N64 vs rebuilt
    oc = c['occlusion']
    cams = np.array(L['camera'], float)
    eyes = S.gltf(cams[:, 1:4])
    fwd = cams[:, 4:7]   # the dump's view direction, in the draw list's frame (x negated, as glTF's)
    cell = 1.0
    lo = np.minimum(pts64.min(0), rp.min(0)) - 5
    hi = np.maximum(pts64.max(0), rp.max(0)) + 5
    V64, Vrb = Voxels(pts64, cell, lo, hi), Voxels(rp, cell, lo, hi)
    az = np.radians(np.arange(-80, 81, 4))
    el = np.radians(np.array([0, 5, 10, 20, 30]))
    blocked, total, spots = 0, 0, []
    step = 0.5
    for e, f in zip(eyes, fwd):
        yaw = np.arctan2(f[0], f[2])
        A, Ev = np.meshgrid(az + yaw, el)
        dirs = np.stack([np.sin(A) * np.cos(Ev), np.sin(Ev), np.cos(A) * np.cos(Ev)], -1).reshape(-1, 3)
        d64 = V64.depths(e, dirs, step, int(oc['max_m'] / step))
        drb = Vrb.depths(e, dirs, step, int(oc['max_m'] / step))
        open64 = d64 >= oc['min_open_m']
        closed = open64 & (drb < np.minimum(d64, oc['max_m']) * oc['ratio'])
        total += int(open64.sum())
        blocked += int(closed.sum())
        for dv, dist in zip(dirs[closed], drb[closed]):
            spots.append(e + dv * dist)
    spots = np.array(spots).reshape(-1, 3)
    occ_rows = []
    if len(spots):
        k = np.floor(spots[:, [0, 2]] / 8.0).astype(int)
        u, inv, cnt = np.unique(k, axis=0, return_inverse=True, return_counts=True)
        for q in np.argsort(-cnt)[:15]:
            p = spots[inv.ravel() == q].mean(0)
            occ_rows.append({'at': C.where(p), 'rays': int(cnt[q])})
    occ_frac = blocked / max(total, 1)
    # N64 triangles the corridor rule leaves drawn inside the rebuilt street's extent
    st_json = json.load(open(C.STRETCH))
    cen = np.array(st_json['centre'], float)
    tc = np.array(L['n64'], float).mean(1)
    _, ki = cKDTree(cen[:, [0, 2]]).query(tc[:, [0, 2]])
    d = np.linalg.norm(tc[:, [0, 2]] - cen[ki][:, [0, 2]], axis=1)
    in_corr = (d <= st_json['half_width']) & (cen[ki, 3] >= st_json['s0']) & (cen[ki, 3] <= st_json['s1'])
    left = np.flatnonzero(~in_corr)
    rb_tree = cKDTree(rp[:, [0, 2]][::5])
    dd, _ = rb_tree.query(S.gltf(tc[left])[:, [0, 2]])
    still = left[dd < 3.0]
    still_rows = [{'at': C.where(S.gltf(tc[k]))} for k in still[:20]]
    # silhouettes from the game's own cameras (the dumped eye path through the stretch): the N64 scenery the stretch replaces against
    # the rebuild's buildings, walls and hillsides (not its road surface, trees, lamps or street furniture), within the corridor
    sc = c.get('silhouette', {})
    corr = cKDTree(sm.cg[:, [0, 2]])
    T = scene.tris
    keep_rb = ~np.isin(scene.material, list(GROUND_MATS - {'grass'}) + ['bark', 'cut_leaves', 'foliage', 'emit_bulb', 'emit_lamp'])
    keep_rb &= ~np.array([n.startswith(('lamp', 'hydrant', 'bin', 'ac_', 'door', 'board', 'fire_escape')) or n in ('trees', 'overhead_lit', 'skyline')
                          for n in scene.node])
    keep_rb &= corr.query(T.mean(1)[:, [0, 2]])[0] < st_json['half_width'] * C.FT
    keep_rb &= scene.area > 0.01
    rbT = T[keep_rb]
    sil_rows, sheet = [], []
    for k in range(0, len(cams), max(1, len(cams) // sc.get('cameras', 18))):
        e, f = eyes[k], fwd[k]
        m64, mrb = silhouette(n64, e, f), silhouette(rbT, e, f)
        inter, union = (m64 & mrb).sum(), (m64 | mrb).sum()
        iou = float(inter / union) if union else 1.0
        s64, srb = skyline_rows(m64), skyline_rows(mrb)
        dsky = np.abs(s64 - srb)
        med = float(np.median(dsky))
        run = 0
        cur = 0
        for v in dsky > sc.get('skyline_px', 8):
            cur = cur + 1 if v else 0
            run = max(run, cur)
        why = []
        if iou < sc.get('iou', 0.7):
            why.append(f'silhouette IoU {iou:.2f}')
        if med > sc.get('skyline_px', 8) or run > sc.get('skyline_run_px', 24):
            why.append(f'skyline off by {med:.0f} px median, {run} columns past {sc.get("skyline_px", 8)} px')
        sil_rows.append({'camera': k, 'look_frame': cams[k, 0], 'eye': C.where(e), 'iou': round(iou, 3), 'skyline_median_px': round(med, 1),
                         'skyline_run_px': run, 'fail': why})
        rgb = np.zeros(m64.shape + (3,), np.uint8)
        rgb[m64 & ~mrb] = (70, 130, 255); rgb[mrb & ~m64] = (255, 140, 40); rgb[m64 & mrb] = (230, 230, 230)
        sheet.append((rgb, k, why))
    if sheet:
        cols = 4
        rows_n = (len(sheet) + cols - 1) // cols
        img = Image.new('RGB', (cols * 324, rows_n * 196), (20, 20, 24))
        d = ImageDraw.Draw(img)
        for n, (rgb, k, why) in enumerate(sheet):
            x0, y0 = (n % cols) * 324, (n // cols) * 196
            img.paste(Image.fromarray(rgb), (x0 + 2, y0 + 14))
            d.text((x0 + 4, y0 + 1), f'cam {k}: ' + ('; '.join(why) if why else 'ok')[:48], fill=(255, 90, 90) if why else (150, 230, 150))
        img.save(os.path.join(out, 'geom_4_silhouettes.png'))
    sil_bad = [r for r in sil_rows if r['fail']]
    pl = Plan(sm.cg[:, [0, 2]])
    pl.dots(pts64[::3], [(90, 140, 255)], 0.7)
    pl.dots(rp[::9], [(255, 150, 60)], 0.6)
    pl.dots(trees64, [(60, 220, 60)], 3)
    pl.dots(trees_rb, [(200, 255, 120)], 2)
    pl.dots(lamps64, [(255, 255, 255)], 3)
    pl.dots(lamps_rb, [(255, 255, 0)], 2)
    if len(spots):
        pl.dots(spots, [(255, 0, 255)], 1.2)
    for k, r in enumerate(runs[:20]):
        i = int(np.argmin(np.abs(sm.s * C.FT - r['s0'])))
        pl.ring(sm.cg[i] + sm.ng[i] * (8 if r['side'] == 'left' else -8), str(k))
    pl.legend(['4 landmarks: N64 scenery blue, rebuilt solids orange; trees green / pale green, lamps white / yellow (N64 / rebuilt);',
               'magenta: where rebuilt solids close a view the N64 street left open; rings: building line / height runs (report order)'])
    pl.save(os.path.join(out, 'geom_4_landmarks.png'))
    # the gate (the functional track): the building line where the game has a wall (the car collides there), the matched objects' bases
    # (the original's trees and lamps where it has them), the N64 triangles left drawn. Advisory (reported, scored, not a gate): the
    # building line where no wall is, heights (height class within the configured ratio), silhouettes, views closed, trees and lamps not
    # matched to an N64 one.
    strict_runs = [r for r in runs if r['strict']]
    ok = not strict_runs and not fp and not len(still)
    advisory = {'building_runs': len(runs) - len(strict_runs), 'trees_unmatched': len(tb), 'trees_extra': len(te), 'lamps_unmatched': len(lb),
                'lamps_extra': len(le), 'silhouettes_failing': len(sil_bad), 'silhouette_mean_iou': round(float(np.mean([r['iou'] for r in sil_rows])), 3) if sil_rows else None,
                'views_closed_fraction': round(occ_frac, 4)}
    return {'check': '4 landmarks', 'pass': bool(ok), 'line_height_runs': runs[:25], 'trees_n64': len(trees64), 'trees_rebuilt': len(trees_rb),
            'trees_unmatched': tb, 'trees_extra': te, 'lamps_n64': len(lamps64), 'lamps_rebuilt': len(lamps_rb), 'lamps_unmatched': lb,
            'lamps_extra': le, 'occlusion': {'open_rays': total, 'closed_by_rebuild': blocked, 'fraction': round(occ_frac, 4), 'spots': occ_rows},
            'n64_still_drawn': {'count': int(len(still)), 'examples': still_rows}, 'matched_footprint_off': fp,
            'matched_objects': len(scene.matched), 'strict_runs': len(strict_runs), 'advisory': advisory, 'silhouettes': sil_rows, 'silhouettes_failing': len(sil_bad),
            'image': 'geom_4_landmarks.png', 'silhouette_image': 'geom_4_silhouettes.png'}


# ------------------------------------------------------------------------------------------------ main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--export')
    ap.add_argument('--config', default=C.CONFIG)
    ap.add_argument('--trace', help='a recorded drive (tools/parity/record.c): its eye path joins the camera envelope')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    cfg = C.config(a.config)
    L = C.layout()
    exp = C.export_dir(a.export)
    scene = C.Scene(exp)
    road = C.Road()
    sm = Samples(L, cfg, road)
    grid = C.TriGrid(scene.tris, 2.0)
    # the solids: every rebuilt triangle but the up-facing ground (that is check 1's), near the street
    near = cKDTree(sm.cg[:, [0, 2]]).query(scene.tris.mean(1)[:, [0, 2]])[0] < cfg['sampling']['max_lateral_m'] + 15
    ground_flat = np.isin(scene.material, list(GROUND_MATS)) & (scene.normal[:, 1] > 0.5)
    solids = solid_points(scene, near & ~ground_flat & (scene.area > 1e-6), cfg['keepout']['point_spacing_m'])
    g_all = sm.S.game(scene.tris.reshape(-1, 3))
    box = (g_all[:, 0].min() - 60, g_all[:, 2].min() - 60, g_all[:, 0].max() + 60, g_all[:, 2].max() + 60)
    ko = KeepOut(box=box, cfg=cfg, road=road, trace=a.trace, seeds=sm.c)
    course = ko.course

    def keep(T, e):
        return ko.keep_piece(sm.S.game(T.reshape(-1, 3)).reshape(T.shape), e)

    def point_filter(p):
        return ko.near(sm.S.game(p))
    all_solids = solid_points(scene, ~ground_flat & (scene.area > 1e-6) & ~scene.is_matched, cfg['keepout']['point_spacing_m'], keep, point_filter)
    res = {'export': exp, 'gltf': scene.path, 'road': C.ROAD, 'stations': int(len(sm.c)), 'stretch_m': round(float(sm.s[-1] * C.FT), 1),
           'drivable_samples': int(sm.drivable.sum()), 'checks': []}
    for fn in (lambda: check_surface(sm, scene, grid, cfg, a.out), lambda: check_edges(sm, scene, grid, solids, cfg, a.out),
               lambda: check_keepout(sm, scene, all_solids, ko, cfg, a.out), lambda: check_landmarks(sm, scene, solids, L, cfg, a.out)):
        r = fn()
        res['checks'].append(r)
        print(f"[parity] {r['check']}: {'pass' if r['pass'] else 'FAIL'}", flush=True)
    res['pass'] = all(r['pass'] for r in res['checks'])
    json.dump(res, open(os.path.join(a.out, 'geom.json'), 'w'), indent=1, default=lambda o: o.tolist() if hasattr(o, 'tolist') else str(o))
    sys.exit(0 if res['pass'] else 1)


if __name__ == '__main__':
    main()
