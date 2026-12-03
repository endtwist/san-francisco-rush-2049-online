"""tools/rebuild/layout.py -- the rebuilt stretch's layout (tools/rebuild/track4_layout.json, committed: placement data only) from
tools/rebuild/extract.py's layout.npz, and the runtime's description of the stretch (Rush2049-Mac/Resources/rebuild/track4_stretch.json:
the corridor the runtime hides the N64 scenery in, hle_rebuild.c).

  python3 -I tools/rebuild/layout.py layout.npz --out tools/rebuild/track4_layout.json --stretch Rush2049-Mac/Resources/rebuild/track4_stretch.json

What it finds, all in the game's world (feet; the track's own x, not the view's mirrored x):
  stations    the road's centre line every STEP feet (from the road texture's u: the N64 road strip is 256 texels across, its
              double yellow line at u 125..130, so the centre is u 128), with the road's left / right edge (u 0 / 256), the
              heading and the arc length s
  stretch     [s0, s1] of the rebuilt stretch and the corridor's half width: the runtime hides the N64 scenery inside it
              (hle_rebuild.c) and draws the rebuilt stretch instead
  ground      every N64 triangle the cars drive or stand on inside the corridor (road, kerb gutter, pavements, the start grid),
              at its exact position, with its class and, for the road, its texel u (the markings are cut from the road by u)
  facades     each side of the street: the N64 building line (the nearest street-facing wall at street height) and its top,
              sampled every STEP feet; tools/rebuild/build.py puts its building lots on it
  trees       the N64 trees (hle_forest.c kind 1 draws): trunk base and crown height
  lamps       the N64 street lamps (their glow billboards, key a304fcba4572ba0e): head position, base on the ground
  camera      the eye path (look frame, eye, forward) of the dump, for the review stills
"""
import argparse
import json

import numpy as np

STEP = 8.0
ROAD_KEYS = {0xfcf42347fee8b9d9: 'road', 0x53ab51a762c94273: 'road', 0xad6e4008eb97e856: 'road'}
GROUND_KEYS = {0xd9cdd6c7882e5d82: 'pavement', 0xd94461d5d70a356f: 'pavement', 0xeee5f209c51829b8: 'plaza',
               0x2602d4e774b9758d: 'pavement', 0xef430f485292ece9: 'pavement', 0x20ff6d241a65871c: 'pavement',
               0x5c07b56ad05c8a36: 'start_line', 0x9d23a7c879f00371: 'grass', 0x3c5a401bc051ffc4: 'grass'}
DECAL_KEYS = {}   # (0xdedd5ed8cef68dd1 and 0x18104563321b19ed follow the cars: their shadows and tyre marks, the game's own)
LAMP_KEY = 0xa304fcba4572ba0e
# N64 race furniture inside the stretch the rebuild keeps (the runtime does not hide it): the start line's chequered banners, the start
# barrier's chevrons and sponsor boards, the striped start poles
KEEP_KEYS = [0x5c07b56ad05c8a36, 0xe5e55af3a9b651dd, 0x707571ccecbb7523, 0x41711a7a961379d0, 0x38271ea1e50daffe, 0xd73ed64e98a1df57,
             0xc09d4db064f46d5a, 0x83630aab62d7ebab, 0xb0783c9a64a0f7d2, 0x869706328386eea0, 0xe68f54a0b9b36b64]
ROAD_TEXELS = 256.0
# the vista past the stretch's end (feet along the last heading, from s1 + start): the N64 buildings there (all but its roads and
# pavements) are hidden too and the rebuild's backdrop stands in for them; half width half + spread * distance
VISTA_START, VISTA_LENGTH, VISTA_HALF, VISTA_SPREAD = 300.0, 6000.0, 350.0, 0.6


def tri_normals(t):
    n = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0])
    a = np.linalg.norm(n, axis=1)
    return n / np.maximum(a[:, None], 1e-9), a / 2


def path_stations(cams):
    """the eye path, resampled every STEP feet of xz arc length (smoothed)"""
    p = cams[:, [1, 3]]
    keep = np.r_[True, np.linalg.norm(np.diff(p, axis=0), axis=1) > 0.5]
    p = p[keep]
    s = np.r_[0, np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))]
    ss = np.arange(0, s[-1], STEP)
    q = np.c_[np.interp(ss, s, p[:, 0]), np.interp(ss, s, p[:, 1])]
    k = np.ones(5) / 5
    q = np.c_[np.convolve(np.pad(q[:, 0], 2, mode='edge'), k, 'valid'), np.convolve(np.pad(q[:, 1], 2, mode='edge'), k, 'valid')]
    return q


def road_samples(tris, uvs):
    g = np.linspace(0, 1, 9)
    B = np.array([(a, b, 1 - a - b) for a in g for b in g if a + b <= 1 + 1e-9])
    P = np.einsum('kj,ijc->ikc', B, tris).reshape(-1, 3)
    U = np.einsum('kj,ij->ik', B, uvs[:, :, 0]).reshape(-1)
    return P, U


def centre_line(q, P, U):
    """for each path station: the road's centre (u 128) and edges (u 0, 256) from the road samples near the station's normal line"""
    out = []
    for i in range(len(q)):
        t = q[min(i + 1, len(q) - 1)] - q[max(i - 1, 0)]
        t = t / max(np.linalg.norm(t), 1e-6)
        nrm = np.array([-t[1], t[0]])
        d = P[:, [0, 2]] - q[i]
        along, lat = d @ t, d @ nrm
        m = (np.abs(along) < STEP * 0.75) & (np.abs(lat) < 80)
        if m.sum() < 6 or np.ptp(U[m]) < 64:
            out.append(None)
            continue
        A = np.c_[U[m], np.ones(m.sum())]
        sol = np.linalg.lstsq(A, lat[m], rcond=None)[0]
        soly = np.linalg.lstsq(np.c_[lat[m], along[m], np.ones(m.sum())], P[m, 1], rcond=None)[0]

        def at(u):
            la = sol[0] * u + sol[1]
            xz = q[i] + nrm * la
            return [float(xz[0]), float(soly[0] * la + soly[2]), float(xz[1])]
        out.append({'centre': at(128), 'left': at(0), 'right': at(ROAD_TEXELS), 'heading': [float(t[0]), float(t[1])],
                    'normal': [float(nrm[0]), float(nrm[1])], 'texel_ft': float(abs(sol[0]))})
    return out


def facade_line(st, walls, wn, side):
    """the nearest street-facing wall from the centre along the station's normal (side +1 / -1), at street height + 6..14 ft"""
    c = np.array(st['centre'])
    nrm = np.array(st['normal']) * side
    o = c[[0, 2]]
    best = None
    a, b = walls[:, :, [0, 2]], None
    # each vertical wall triangle projects to a segment in xz: its two most distant vertices
    for j in range(len(walls)):
        t = walls[j]
        if t[:, 1].max() < c[1] + 6 or t[:, 1].min() > c[1] + 14:
            continue
        if abs(np.dot(wn[j][[0, 2]], nrm)) < 0.6:   # must run along the street (the N64 windings vary: either side)
            continue
        xz = t[:, [0, 2]]
        dd = np.linalg.norm(xz[:, None] - xz[None], axis=2)
        i0, i1 = np.unravel_index(np.argmax(dd), dd.shape)
        p0, p1 = xz[i0], xz[i1]
        e = p1 - p0
        den = nrm[0] * (-e[1]) - nrm[1] * (-e[0])
        if abs(den) < 1e-6:
            continue
        r = p0 - o
        tt = (r[0] * (-e[1]) - r[1] * (-e[0])) / den
        uu = (nrm[0] * r[1] - nrm[1] * r[0]) / den
        if 0 <= uu <= 1 and 10 < tt < 220 and (best is None or tt < best[0]):
            best = (tt, j)
    if best is None:
        return None
    tt, j = best
    # the facade's top: the highest street-facing wall triangle in the same plane around that point
    hit = o + nrm * tt
    top = c[1]
    for k in range(len(walls)):
        t = walls[k]
        if abs(np.dot(wn[k][[0, 2]], nrm)) < 0.6:
            continue
        cxz = t[:, [0, 2]].mean(0)
        if np.linalg.norm(cxz - hit) < 40 and abs(((t[:, [0, 2]] - o) @ nrm).mean() - tt) < 4:
            top = max(top, t[:, 1].max())
    return {'offset': float(tt), 'top': float(top), 'ground': float(c[1])}


BUILDING_TYPES = ['brick', 'plaster', 'tower', 'tiled']


def make_lots(facades, stations, half_width):
    """building lots along each side's facade line: runs of samples on one line (no gap over 12 ft, offset within 5 ft), cut into
    lots 24..56 ft wide (a deterministic sequence), each with its offset, the N64 top (at least two storeys) and a building type
    that differs from its neighbour's"""
    rng = np.random.default_rng(2049)
    road_half = 256 * np.median([st['texel_ft'] for st in stations]) / 2
    lots = []
    for side in ('left', 'right'):
        f = [x for x in sorted(facades[side], key=lambda x: x['s']) if road_half + 6 < x['offset'] < half_width - 40]
        runs, cur = [], []
        for x in f:
            if cur and (x['s'] - cur[-1]['s'] > 12 or abs(x['offset'] - cur[-1]['offset']) > 5):
                runs.append(cur); cur = []
            cur.append(x)
        if cur:
            runs.append(cur)
        last_type = None
        for run in runs:
            sa, sb = run[0]['s'] - 4, run[-1]['s'] + 4
            if sb - sa < 16:
                continue
            s = sa
            while s < sb - 8:
                w = float(rng.uniform(24, 56))
                e = min(sb, s + w)
                if sb - e < 18:
                    e = sb
                part = [x for x in run if s - 4 <= x['s'] <= e + 4]
                top = float(np.median([x['top'] - x['ground'] for x in part]))
                types = [t for t in BUILDING_TYPES if t != last_type]
                t = types[int(rng.integers(len(types)))]
                last_type = t
                lots.append({'side': side, 's0': float(s), 's1': float(e), 'offset': float(np.median([x['offset'] for x in part])),
                             'n64_height': top, 'type': t})
                s = e
    return lots


def clusters(points, radius):
    out = []
    for p in points:
        for c in out:
            if np.linalg.norm(c['sum'][[0, 2]] / c['n'] - p[[0, 2]]) < radius:
                c['sum'] += p; c['n'] += 1; c['ymin'] = min(c['ymin'], p[1]); c['ymax'] = max(c['ymax'], p[1])
                break
        else:
            out.append({'sum': p.copy(), 'n': 1, 'ymin': p[1], 'ymax': p[1]})
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('npz')
    ap.add_argument('--out', required=True)
    ap.add_argument('--s0', type=float, default=None)
    ap.add_argument('--s1', type=float, default=None)
    ap.add_argument('--half-width', type=float, default=300.0)
    ap.add_argument('--stretch', default=None)
    a = ap.parse_args()
    d = np.load(a.npz)
    cams, tris, meta, uvs = d['cams'], d['tris'], d['meta'], d['uvs']
    ext = np.ptp(tris, axis=1).max(1)
    n, area = tri_normals(tris)
    keys = meta[:, 0].astype(np.uint64)
    q = path_stations(cams)
    road = np.array([int(k) in ROAD_KEYS for k in keys])
    P, U = road_samples(tris[road], uvs[road])
    cl = centre_line(q, P, U)
    stations = []
    s = 0.0
    last = None
    for st in cl:
        if st is None:
            continue
        if last is not None:
            s += float(np.linalg.norm(np.array(st['centre'])[[0, 2]] - np.array(last['centre'])[[0, 2]]))
        st['s'] = s
        stations.append(st)
        last = st
    sc = np.array([st['centre'] for st in stations])
    s0 = a.s0 if a.s0 is not None else 0.0
    s1 = a.s1 if a.s1 is not None else stations[-1]['s']
    # the corridor: within half-width of the centre line between s0 and s1
    cen = tris.mean(1)
    dc = np.linalg.norm(cen[:, None, [0, 2]] - sc[None, :, [0, 2]], axis=2)
    near = dc.argmin(1)
    ss = np.array([st['s'] for st in stations])[near]
    inside = (dc.min(1) < a.half_width) & (ss >= s0) & (ss <= s1) & (ext < 600)
    ground = []
    for i in np.where(inside)[0]:
        k = int(keys[i])
        cls = ROAD_KEYS.get(k) or GROUND_KEYS.get(k) or DECAL_KEYS.get(k)
        if cls is None or meta[i, 3] != 0:
            continue
        g = {'class': cls, 'v': np.round(tris[i], 3).tolist()}
        if cls == 'road':
            g['u'] = np.round(uvs[i, :, 0], 3).tolist()
        if cls == 'start_line':
            g['uv'] = np.round(uvs[i], 3).tolist()
        if cls in ('grid_box', 'skid'):
            g['uv'] = np.round(uvs[i], 3).tolist()
        ground.append(g)
    # the street-facing walls (opaque, vertical, not trees) near the corridor
    wall = (np.abs(n[:, 1]) < 0.2) & (meta[:, 1] == 1) & (meta[:, 3] == 0) & (area > 4) & (dc.min(1) < a.half_width + 60) & (ext < 600)
    wt, wn = tris[wall], n[wall]
    facades = {'left': [], 'right': []}
    for st in stations:
        if not (s0 - 40 <= st['s'] <= s1 + 40):
            continue
        for side, name in ((1, 'left'), (-1, 'right')):
            f = facade_line(st, wt, wn, side)
            if f:
                f['s'] = st['s']
                facades[name].append(f)
    # the N64 scenery the stretch replaces (the blockout's reference: buildings, walls, roofs), opaque and not a tree
    ref = inside & (meta[:, 1] == 1) & (meta[:, 3] == 0) & np.array([int(k) not in ROAD_KEYS and int(k) not in GROUND_KEYS for k in keys])
    n64 = np.round(tris[ref], 1).tolist()
    lots = make_lots(facades, stations, a.half_width)
    furn = inside & np.array([int(k) in KEEP_KEYS for k in keys])
    furniture = np.round(tris[furn].reshape(-1, 3), 1).tolist()
    # trees and lamps
    tm = (meta[:, 3] == 1) & inside
    trees = []
    for c in clusters(cen[tm], 14):
        p = c['sum'] / c['n']
        trees.append({'base': [float(p[0]), float(c['ymin']), float(p[2])], 'height': float(c['ymax'] - c['ymin'])})
    lm = (keys == np.uint64(LAMP_KEY)) & inside
    lamps = []
    for c in clusters(cen[lm], 8):
        p = c['sum'] / c['n']
        j = np.argmin(np.linalg.norm(sc[:, [0, 2]] - p[[0, 2]], axis=1))
        lamps.append({'head': [float(p[0]), float(c['ymax']), float(p[2])], 'ground': float(stations[j]['centre'][1])})
    out = {
        'note': 'tools/rebuild/layout.py from a RUSH_LOOK_DUMP_ALL log; game world, feet',
        'track': 4, 'origin': np.round(sc[len(sc) // 2], 1).tolist(),
        'stretch': {'s0': s0, 's1': s1, 'half_width': a.half_width},
        'stations': stations, 'ground': ground, 'facades': facades, 'lots': lots, 'furniture': furniture, 'trees': trees, 'lamps': lamps, 'n64': n64,
        'camera': np.round(cams, 3).tolist(),
    }
    json.dump(out, open(a.out, 'w'))
    if a.stretch:
        json.dump({'note': 'tools/rebuild/layout.py: the rebuilt stretch of track 4 (hle_rebuild.c); game world, feet',
                   'origin': out['origin'], 's0': s0, 's1': s1, 'half_width': a.half_width,
                   'centre': [[round(st['centre'][0], 2), round(st['centre'][1], 2), round(st['centre'][2], 2), round(st['s'], 1)] for st in stations],
                   'rebuilt_ground_keys': ['%016x' % k for k in list(ROAD_KEYS) + [k for k in GROUND_KEYS if k != 0x5c07b56ad05c8a36]],
                   'keep_keys': ['%016x' % k for k in KEEP_KEYS],
                   'vista': {'start': VISTA_START, 'length': VISTA_LENGTH, 'half': VISTA_HALF, 'spread': VISTA_SPREAD}},
                  open(a.stretch, 'w'), indent=0)
    print(f'{len(stations)} stations, s 0..{stations[-1]["s"]:.0f}, ground {len(ground)}, facades {len(facades["left"])}/{len(facades["right"])}, '
          f'trees {len(trees)}, lamps {len(lamps)}, texel {np.median([st["texel_ft"] for st in stations]):.3f} ft')


if __name__ == '__main__':
    main()
