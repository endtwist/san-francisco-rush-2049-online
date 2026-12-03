"""tools/dress/plan.py -- propose a stretch's dressing from a RUSH_LOOK_DUMP log: building walls along the camera's path get neon
signs (one business per lit front: a flush shop sign with its neon frame, a blade sign, or a backlit board); neon only as part of a
sign, never as lines along facades, corners or rooflines. The output is a starting point for the track's dressing JSON
(Rush2049-Mac/Resources/dress/<track>.json): edit it by hand afterwards (colours, which walls, sign art).

  python3 -I tools/dress/plan.py LOG --track TRACK4 --frames 0:800 --out plan.json [--png topdown.png]
"""
import argparse
import json
import sys
import os

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_parse as dp  # noqa: E402
import attach  # noqa: E402

UNITS_PER_FOOT = 1.0   # the game's world is in feet
NEAR = 90.0            # a wall triangle this close to the path (xz)
GAP = 8.0              # a gap this wide splits a wall into two facades
ROAD_WIDTH = 70.0      # the wet asphalt material's zone along the path
DRIVEN_WIDTH = 40.0    # the cars' part of the street: nothing may hang over it (the sidewalks beside it may have storefronts)
CAMERA_HEIGHT = 9.0    # the chase camera above the street (feet)
STOREFRONT = 12.0      # the storefront frame's top above the street
CROSS_WALL_NEAR = 45.0  # a wall facing along the street is dressed only this close to the path (the start's corner)
MIN_FACADE = 22.0      # a street-facing wall at least this long is a building front
CLUSTER, GAP_DARK = 170.0, 150.0   # feet of path: a lit cluster, then a dark stretch
PER_CLUSTER = 3        # lit fronts in one cluster
CYAN, MAGENTA, AMBER, PURPLE, RED, TEAL, GREEN = ([0.1, 0.9, 1.0], [1.0, 0.2, 0.8], [1.0, 0.62, 0.15], [0.62, 0.3, 1.0],
                                                  [1.0, 0.18, 0.12], [0.1, 0.85, 0.7], [0.3, 1.0, 0.45])
# the stretch's businesses (invented names; the art is dress/art/<sign>.png), in the order the lit facades get them
BUSINESSES = [
    {'name': 'Nova Noodle', 'kind': 'noodle bar', 'sign': 'nova_noodle', 'colours': [MAGENTA, CYAN], 'window': 'shop_noodle'},
    {'name': 'Hotel Orbit', 'kind': 'hotel', 'sign': 'hotel_orbit', 'colours': [CYAN, AMBER]},
    {'name': 'Zero-G Arcade', 'kind': 'arcade', 'sign': 'zero_g_arcade', 'colours': [MAGENTA], 'window': 'shop_arcade'},
    {'name': 'Circuit Cafe', 'kind': 'all-night cafe', 'sign': 'circuit_cafe', 'colours': [AMBER], 'window': 'shop_cafe'},
    {'name': 'Moonbeam Karaoke', 'kind': 'karaoke bar', 'sign': 'moonbeam', 'colours': [PURPLE, MAGENTA], 'window': 'shop_karaoke'},
    {'name': 'Skyline Sushi', 'kind': 'sushi bar', 'sign': 'skyline_sushi', 'colours': [RED, TEAL], 'window': 'shop_noodle'},
    {'name': 'Park', 'kind': 'parking garage', 'sign': 'park_blade', 'colours': [GREEN]},
    {'name': 'Volta Cells', 'kind': 'billboard on a feature wall', 'sign': 'volta_cells', 'colours': [CYAN]},
]
BOARD_ART = {'zero_g_arcade', 'volta_cells'}
BLADE_ART = {'hotel_orbit', 'park_blade'}


def walls_of(tris, cams):
    """planar wall pieces facing the path: (normal, base point, axis, s range, y range)"""
    v0, v1, v2 = tris[:, 0], tris[:, 1], tris[:, 2]
    n = np.cross(v1 - v0, v2 - v0)
    area = np.linalg.norm(n, axis=1) / 2
    n = n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
    keep = (np.abs(n[:, 1]) < 0.15) & (area > 8)
    cen = tris.mean(1)
    dpath = np.sqrt(((cen[:, None, [0, 2]] - cams[None, :, [0, 2]]) ** 2).sum(2)).min(1)
    keep &= dpath < NEAR
    groups = {}
    for t, nn in zip(tris[keep], n[keep]):
        c = t.mean(0)
        # face the nearest camera position (the street)
        near = cams[np.argmin(((cams[:, [0, 2]] - c[[0, 2]]) ** 2).sum(1))]
        if np.dot(near - c, nn) < 0:
            nn = -nn
        h = np.array([nn[0], 0, nn[2]])
        h /= np.linalg.norm(h)
        d = float(np.dot(h, c))
        key = (round(np.degrees(np.arctan2(h[2], h[0])) / 3), round(d / 2.5))
        groups.setdefault(key, []).append((t, h, d, near))
    walls = []
    for key, items in groups.items():
        h = items[0][1]
        axis = np.array([-h[2], 0, h[0]])
        d = float(np.mean([it[2] for it in items]))
        # contiguous runs along the wall (a gap wider than GAP splits it)
        spans = sorted(((float((it[0] @ axis).min()), float((it[0] @ axis).max()), it) for it in items), key=lambda x: x[0])
        runs = []
        for a0, a1, it in spans:
            if runs and a0 <= runs[-1][1] + GAP:
                runs[-1][1] = max(runs[-1][1], a1); runs[-1][2].append(it)
            else:
                runs.append([a0, a1, [it]])
        for a0, a1, its in runs:
            y = np.concatenate([it[0][:, 1] for it in its])
            if a1 - a0 < 12 or y.max() - y.min() < 12:
                continue
            walls.append({'normal': h, 'axis': axis, 'd': d, 's': (a0, a1), 'y': (float(y.min()), float(y.max()))})
    return walls


def simplify(pts, tol):
    """Douglas-Peucker on xz"""
    if len(pts) < 3:
        return pts
    a, b = pts[0][[0, 2]], pts[-1][[0, 2]]
    ab = b - a
    L = np.linalg.norm(ab) or 1.0
    q = pts[:, [0, 2]] - a
    d = np.abs(ab[0] * q[:, 1] - ab[1] * q[:, 0]) / L
    i = int(np.argmax(d))
    if d[i] <= tol:
        return pts[[0, -1]]
    return np.concatenate([simplify(pts[:i + 1], tol)[:-1], simplify(pts[i:], tol)])


def point(w, s, y, out=0.21):
    p = w['axis'] * s + w['normal'] * (w['d'] + out)
    return [round(float(p[0]), 1), round(float(y), 1), round(float(p[2]), 1)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--track', default='TRACK4')
    ap.add_argument('--frames', default='0:800')
    ap.add_argument('--out', required=True)
    ap.add_argument('--png')
    a = ap.parse_args()
    lo, hi = map(int, a.frames.split(':'))
    frames = dp.parse(a.log)
    cams, tris = [], []
    for f in frames:
        if lo <= f['frame'] <= hi and len(f['tris']):
            cams.append(f['eye']); tris.append(f['tris'])
    cams = np.array(cams)
    tris = np.concatenate(tris)
    q = np.round(tris.reshape(len(tris), -1) * 2).astype(np.int64)
    _, uniq = np.unique(q, axis=0, return_index=True)
    tris = tris[np.sort(uniq)]
    walls = walls_of(tris, cams)
    def ground(w, s_):
        """the street's height beside wall w at s_: the nearest camera position's, less the camera's height"""
        p = w['axis'] * s_ + w['normal'] * w['d']
        k = np.argmin(((cams[:, [0, 2]] - p[[0, 2]]) ** 2).sum(1))
        return max(w['y'][0], float(cams[k][1]) - CAMERA_HEIGHT)

    def along_street(w):
        """a wall facing along the street (a cross street's wall ahead or behind) rather than across it"""
        mid = w['axis'] * (w['s'][0] + w['s'][1]) / 2 + w['normal'] * w['d']
        k = int(np.argmin(((cams[:, [0, 2]] - mid[[0, 2]]) ** 2).sum(1)))
        t = cams[min(k + 3, len(cams) - 1)] - cams[max(k - 3, 0)]
        t = np.array([t[0], 0, t[2]])
        near = float(np.sqrt(((cams[k] - mid)[[0, 2]] ** 2).sum()))
        return near > CROSS_WALL_NEAR and np.linalg.norm(t) > 1e-3 and abs(np.dot(t / np.linalg.norm(t), w['normal'])) > 0.7

    # the facades: street-facing walls big enough to be a building front, in order along the path
    path_len = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(cams[:, [0, 2]], axis=0), axis=1))])
    facades = []
    for w in walls:
        if along_street(w) or w['s'][1] - w['s'][0] < MIN_FACADE or w['y'][1] - w['y'][0] < 18:
            continue
        mid = w['axis'] * (w['s'][0] + w['s'][1]) / 2 + w['normal'] * w['d']
        k = int(np.argmin(((cams[:, [0, 2]] - mid[[0, 2]]) ** 2).sum(1)))
        w['at'] = float(path_len[k])
        facades.append(w)
    facades.sort(key=lambda w: w['at'])
    # a set dresser's choice: lit clusters with dark stretches between (CLUSTER feet lit, then GAP_DARK feet dark), at most a
    # quarter of the facades, one business each, its own one or two colours (no rooflines on this stretch)
    budget = max(1, len(facades) // 4)
    chosen, per_cluster = [], {}
    for w in sorted(facades, key=lambda w: -(w['s'][1] - w['s'][0])):   # the bigger fronts first within each cluster
        cl = int(w['at'] // (CLUSTER + GAP_DARK))
        if len(chosen) < budget and (w['at'] % (CLUSTER + GAP_DARK)) < CLUSTER and per_cluster.get(cl, 0) < PER_CLUSTER and \
                not any(abs(c['at'] - w['at']) < 15 and np.dot(c['normal'], w['normal']) > 0.5 for c in chosen):
            chosen.append(w)
            per_cluster[cl] = per_cluster.get(cl, 0) + 1
    chosen.sort(key=lambda w: w['at'])
    neon, signs = [], []
    scn = attach.Scenery(tris, cams, DRIVEN_WIDTH)
    for i, w in enumerate(chosen):
        biz = BUSINESSES[i % len(BUSINESSES)]
        w['business'] = biz
        s0, s1 = w['s'][0] + 0.5, w['s'][1] - 0.5
        y0, y1 = w['y']
        n = max(1, int((s1 - s0) / 20))
        ss = [s0 + (s1 - s0) * k / n for k in range(n + 1)]
        g = [ground(w, x) for x in ss]
        fit = np.polyfit(ss, g, 1) if len(ss) > 1 else (0.0, g[0])   # one slope per wall: the street rises evenly beside it
        bands = [max(y0, float(np.polyval(fit, x))) + STOREFRONT for x in ss]
        if biz.get('window'):   # the shop's window at street level: its lit interior, one shop wide, flush on the facade
            rt = np.cross(-w['normal'], np.array([0, 1.0, 0])); rt /= np.linalg.norm(rt)
            for wid in (22.0, 18.0, 14.0, 10.0):
                placed = False
                for frac in (0.5, 0.35, 0.65, 0.2, 0.8):
                    xs = s0 + (s1 - s0) * frac
                    gy = max(y0, float(np.polyval(fit, xs)))
                    c = attach.onto_facade(scn, point(w, xs, gy + 1.5 + 4.0, 0.0), w['normal'], 0.12)
                    if c is None:
                        continue
                    mounts = [c + rt * a_ * wid / 2 + np.array([0, b_ * 4.0, 0]) for a_, b_ in ((-1, -1), (1, -1), (1, 1), (-1, 1), (0, 0))]
                    if all(scn.distance(m) <= attach.ATTACH_TOLERANCE + 0.12 and not scn.over_road(m) for m in mounts):
                        signs.append({'why': f"shop window: {biz['name']} ({biz['kind']}), its lit interior", 'art': biz['window'],
                                      'centre': [round(float(x), 2) for x in c], 'offset': 0.12, 'normal': [round(float(x), 3) for x in w['normal']],
                                      'size': [wid, 8.0], 'intensity': 0.55, 'mount': [[round(float(v), 2) for v in m] for m in mounts]})
                        placed = True
                        break
                if placed:
                    break
        sc = (s0 + s1) / 2
        yb = max(y0, float(np.polyval(fit, sc))) + STOREFRONT
        if biz['sign'] in BLADE_ART:   # a blade sign: perpendicular to the wall, its inner edge mounted on it, above the door
            nrm = w['normal']
            side = w['axis']
            wall_pt = w['axis'] * (s0 + 6) + nrm * w['d'] + np.array([0, yb + 12, 0])
            wall_pt = np.array([wall_pt[0], yb + 12, wall_pt[2]])
            c = wall_pt + nrm * (2.5 + 0.15)
            signs.append({'why': f"blade sign: {biz['name']}", 'art': biz['sign'], 'centre': [round(float(x), 2) for x in c],
                          'normal': [round(float(x), 3) for x in side], 'size': [5.0, 20.0], 'intensity': 1.3, 'offset': 0.15,
                          'mount': [[round(float(v), 2) for v in wall_pt + nrm * 0.15 + np.array([0, dy, 0])] for dy in (-9.5, 0, 9.5)]})
        elif yb + 10 < y1:   # a flush sign above the storefront: the largest size and place along the facade where it sits on the wall
            board = biz['sign'] in BOARD_ART
            rt = np.cross(-w['normal'], np.array([0, 1.0, 0])); rt /= np.linalg.norm(rt)
            found = None
            for wid in (20.0, 16.0, 12.0, 9.0):
                hgt = wid / (2 if board else 4)
                for frac in (0.5, 0.35, 0.65, 0.2, 0.8):
                    for up in (1.5, 4.0, 7.0):
                        c = attach.onto_facade(scn, point(w, s0 + (s1 - s0) * frac, yb + hgt / 2 + up, 0.0), w['normal'], 0.15)
                        if c is None:
                            continue
                        mounts = [c + rt * a_ * wid / 2 + np.array([0, b_ * hgt / 2, 0]) for a_, b_ in ((-1, -1), (1, -1), (1, 1), (-1, 1), (0, 0))]
                        if all(scn.distance(m) <= attach.ATTACH_TOLERANCE + 0.15 and not scn.over_road(m) for m in mounts):
                            found = (wid, hgt, c, mounts)
                            break
                    if found: break
                if found: break
            if found:
                wid, hgt, c, mounts = found
                signs.append({'why': f"{'backlit board' if board else 'shop sign'}: {biz['name']}", 'art': biz['sign'],
                              'centre': [round(float(x), 2) for x in c], 'offset': 0.15, 'normal': [round(float(x), 3) for x in w['normal']],
                              'size': [wid, hgt], 'intensity': 0.9 if board else 1.3,
                              'mount': [[round(float(v), 2) for v in m] for m in mounts]})
                if not board:   # the sign's neon frame: a tube outline just outside the panel, in the business's colour
                    fw, fh = wid / 2 + 0.6, hgt / 2 + 0.6
                    corners = [c + rt * a_ * fw + np.array([0, b_ * fh, 0]) for a_, b_ in ((-1, -1), (1, -1), (1, 1), (-1, 1), (-1, -1))]
                    neon.append({'why': f"sign frame: {biz['name']}", 'sign': True, 'points': [[float(v) for v in q] for q in corners],
                                 'facing': w['normal'], 'colour': biz['colours'][-1], 'radius': 0.12, 'offset': 0.17})
    # keep only what runs along the scenery: each tube cut to its runs within the tolerance of a surface, nothing over the road
    clipped = []
    for t in neon:
        facing = np.asarray(t.pop('facing'))
        laid = [attach.onto_facade(scn, q, facing, t['offset']) for q in t['points']]
        if all(q is not None for q in laid):   # a frame stays whole on its wall, or is left out
            clipped.append(dict(t, points=[[round(float(v), 2) for v in q] for q in laid]))
    neon = clipped
    # flush signs: mounted at their four corners and centre (the renderer's quad: right = cross(-normal, up)); one that would overhang
    # its wall is left out
    kept = []
    for sg in signs:
        if 'mount' not in sg:
            nrm = np.array(sg['normal'])
            rt = np.cross(-nrm, np.array([0, 1.0, 0]))
            rt /= np.linalg.norm(rt)
            c = np.array(sg['centre'])
            hw, hh = sg['size'][0] / 2, sg['size'][1] / 2
            sg['mount'] = [[round(float(v), 2) for v in c + rt * a * hw + np.array([0, b * hh, 0])] for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1), (0, 0))]
        if all(scn.distance(np.array(q)) <= attach.ATTACH_TOLERANCE + sg['offset'] and not scn.over_road(np.array(q)) for q in sg['mount']):
            kept.append(sg)
    signs = kept
    # the road material along the path (the camera's path, a little behind the car)
    road = []
    pts = simplify(cams[:, [0, 1, 2]], 12.0)
    while len(pts) > 9:   # at most 8 segments (hle_dress.c HLE_DRESS_MAX_ROAD): drop the point whose removal moves the line least
        err = []
        for i in range(1, len(pts) - 1):
            u, w = (pts[i + 1] - pts[i - 1])[[0, 2]], (pts[i] - pts[i - 1])[[0, 2]]
            err.append(abs(u[0] * w[1] - u[1] * w[0]))
        pts = np.delete(pts, 1 + int(np.argmin(err)), axis=0)
    for p0, p1 in zip(pts[:-1], pts[1:]):
        if np.linalg.norm((p1 - p0)[[0, 2]]) > 4:
            road.append({'from': [round(float(p0[0]), 1), round(float(p0[2]), 1)], 'to': [round(float(p1[0]), 1), round(float(p1[2]), 1)],
                         'width': ROAD_WIDTH})
    out = {'track': a.track, 'note': 'generated by tools/dress/plan.py; edit by hand', 'road': road[:8],
           'neon': neon, 'signs': signs,
           'path': [[round(float(c[0])), round(float(c[1])), round(float(c[2]))] for c in cams[::4]]}
    bad = attach.check(scn, neon, signs)
    print('lit clusters (feet along the path):', {k * (CLUSTER + GAP_DARK): v for k, v in sorted(per_cluster.items())})
    print(f'{len(facades)} facades, {len(chosen)} dressed ({", ".join(w["business"]["name"] for w in chosen)}), {len(neon)} tube runs, {len(signs)} signs')
    print(f'placement check: '
          f'{"PASS" if not bad else str(len(bad)) + " violations"} (every point within {attach.ATTACH_TOLERANCE} ft of the scenery, none over the road)')
    for v in bad:
        print('  ' + v)
    if bad:
        sys.exit(1)
    json.dump(out, open(a.out, 'w'), indent=1)
    if a.png:
        from PIL import Image, ImageDraw
        allp = np.concatenate([tris.reshape(-1, 3), cams])
        mn, mx = allp[:, [0, 2]].min(0), allp[:, [0, 2]].max(0)
        S = 1600 / max(mx - mn)
        img = Image.new('RGB', (1600, 1600), 'black')
        dr = ImageDraw.Draw(img)
        P = lambda p: ((p[0] - mn[0]) * S, (p[2] - mn[1]) * S)
        for t in tris[::2]:
            dr.polygon([P(v) for v in t], outline=(50, 50, 50))
        for w in walls:
            dr.line([P(w['axis'] * w['s'][0] + w['normal'] * w['d']), P(w['axis'] * w['s'][1] + w['normal'] * w['d'])], fill=(0, 255, 255), width=3)
        dr.line([P(c) for c in cams], fill=(255, 0, 0), width=3)
        img.save(a.png)


if __name__ == '__main__':
    main()
