"""tools/contact/intrusions.py -- scenery in the way of the wheels: every place where the rebuilt stretch's scenery (anything that is not
a surface the cars drive on) comes within 10 cm above a drivable surface where the wheels go. A list for the look lane (it fixes the
geometry); nothing here changes the scene.

  python3 -I tools/contact/intrusions.py SCENE_DIR WHEELS.tsv OUT.tsv [--clear 0.10] [--radius 0.12]

SCENE_DIR   render2's scene (track4_stretch.gltf / .bin: the scene as contact_fit.py left it)
WHEELS.tsv  tools/parity/record.sh RECORD_WHEELS=1: every car's tyre contact points over the drive (game feet); the grounded ones
            (road code not 8, compression >= 0) are where the wheels go, their height the drivable surface (the game's collision,
            which the drawn road is laid on)
A place: a 0.25 m cell of the wheels' tracks; scenery there is any triangle of a material the cars do not drive on (not the road, kerb,
pavements, plaza, grass, the paint, the rails, the start's platform) that reaches into the box over the cell from the surface up to
--clear (default 10 cm), the tyre's half width (--radius) around it. Rows group the cells by the scenery's node (its key: the export's
object name) and 2 m of track; per row: key, material, kind, the place (glTF metres and game feet), how far over the surface the scenery
comes down to there (negative: it reaches under the road surface, i.e. through it), the wheel samples and cars that pass there, the
first field.
"""
import argparse
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'rebuild'))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))   # (first: tools/parity/common, not tools/rebuild/common)
import common as C  # noqa: E402
import contact_fit as CF  # noqa: E402

CELL = 0.25
DRIVEN = set(CF.BASE) | {CF.PAINT} | set(CF.DECAL)


def kind_of(name, mat):
    s = (name + ' ' + mat).lower()
    for k, words in (('foliage', ('grass_card', 'leaves', 'hedge', 'bush', 'tree', 'bark')), ('facade', ('facade', 'ledge', 'wall', 'build', 'brick', 'window', 'door')),
                     ('street furniture', ('lamp', 'sign', 'bollard', 'rail', 'fence', 'chainlink', 'hazard', 'chevron', 'bench', 'hydrant', 'pole'))):
        if any(w in s for w in words):
            return k
    return 'other'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('scene')
    ap.add_argument('wheels')
    ap.add_argument('out')
    ap.add_argument('--clear', type=float, default=0.10)
    ap.add_argument('--radius', type=float, default=0.12)
    a = ap.parse_args()
    g = json.load(open(os.path.join(a.scene, 'track4_stretch.gltf')))
    bins = [open(os.path.join(a.scene, b['uri']), 'rb').read() for b in g['buffers']]
    origin = g['asset'].get('extras', {}).get('origin_game_feet') or C.layout()['origin']
    S = C.Space(origin)
    # the wheels' tracks: grounded tyre points, per 0.25 m cell the lowest and highest surface and who passes
    W = np.loadtxt(a.wheels, skiprows=1, usecols=range(8))
    W = W[(W[:, 7] != 8) & (W[:, 6] >= 0) & (np.abs(W[:, 3]) + np.abs(W[:, 5]) > 0)]
    P = S.gltf(W[:, 3:6])
    ij = np.floor(P[:, [0, 2]] / CELL).astype(np.int64)
    key = ij[:, 0] * 1000003 + ij[:, 1]
    order = np.argsort(key)
    key, P, W, ij = key[order], P[order], W[order], ij[order]
    uk, start = np.unique(key, return_index=True)
    end = np.r_[start[1:], len(key)]
    cells = {}
    for c, s0, s1 in zip(uk, start, end):
        cells[int(c)] = (ij[s0], P[s0:s1, 1].min(), P[s0:s1, 1].max(), s1 - s0, set(W[s0:s1, 1].astype(int).tolist()), int(W[s0:s1, 0].min()))
    print('wheel cells', len(cells), 'from', len(P), 'grounded tyre samples')
    lo_y = min(v[1] for v in cells.values()) - 0.05
    hi_y = max(v[2] for v in cells.values()) + a.clear
    Ms = CF.world_matrices(g)
    hits = {}   # (node, material, 2 m cell) -> [min clearance, cells, samples, cars, first field, sum xyz]
    for ni, n in enumerate(g['nodes']):
        if 'mesh' not in n or ni not in Ms:
            continue
        for pi, p in enumerate(g['meshes'][n['mesh']]['primitives']):
            mat = g['materials'][p['material']] if 'material' in p else {}
            mname = mat.get('name', '')
            if mname in DRIVEN or mname == 'kerb_stone' or mat.get('alphaMode') == 'BLEND':
                continue
            pr = CF.Prim(g, bins, ni, Ms[ni], n['mesh'], pi)
            T = pr.world[pr.idx]
            tmin, tmax = T.min(1), T.max(1)
            sel = np.flatnonzero((tmax[:, 1] > lo_y) & (tmin[:, 1] < hi_y))
            if not len(sel):
                continue
            # the start's platform and other faces contact_fit laid as ground: drivable (up-facing and on the collision) -- skipped
            # by the clearance test below only if they are flat at the surface; a flat face at the surface is ground, not scenery
            for t in sel:
                tri = T[t]
                b0 = np.floor((tri[:, [0, 2]].min(0) - a.radius) / CELL).astype(int)
                b1 = np.floor((tri[:, [0, 2]].max(0) + a.radius) / CELL).astype(int)
                if (b1 - b0).prod() > 4000:
                    continue   # (a huge face: a backdrop, a ground plane far off)
                nrm = np.cross(tri[1] - tri[0], tri[2] - tri[0])
                ln = np.linalg.norm(nrm)
                if ln < 1e-9:
                    continue
                nrm = nrm / ln
                for ci in range(b0[0], b1[0] + 1):
                    for cj in range(b0[1], b1[1] + 1):
                        c = cells.get(ci * 1000003 + cj)
                        if c is None:
                            continue
                        # the box over the cell: the tyre's patch around it, from the surface to the clearance
                        x0, z0 = ci * CELL - a.radius, cj * CELL - a.radius
                        x1, z1 = (ci + 1) * CELL + a.radius, (cj + 1) * CELL + a.radius
                        sq = np.array([[x0, z0], [x1, z0], [x1, z1], [x0, z1]])
                        if abs(nrm[1]) > 0.05:
                            poly = CF.clip_convex(CF.ccw(tri[:, [0, 2]].copy()), sq)
                            if not len(poly):
                                continue
                            ys = CF.tri_plane_y(tri, poly)
                        else:   # a vertical face: its edge-on line through the box, its heights there
                            pts = []
                            for u in np.linspace(0, 1, 9):
                                for v in np.linspace(0, 1 - u, max(2, int(9 * (1 - u)))):
                                    q = tri[0] + u * (tri[1] - tri[0]) + v * (tri[2] - tri[0])
                                    if x0 <= q[0] <= x1 and z0 <= q[2] <= z1:
                                        pts.append(q[1])
                            if not pts:
                                continue
                            ys = np.array(pts)
                        surf_lo, surf_hi = c[1], c[2]
                        bottom = ys.min()
                        if ys.max() < surf_lo or bottom > surf_hi + a.clear:
                            continue
                        # a flat face lying at the surface (within 2 cm) is ground drawn by another material, not in the way
                        if abs(nrm[1]) > 0.9 and abs(bottom - surf_lo) < 0.02 and abs(ys.max() - surf_hi) < 0.02:
                            continue
                        clear = bottom - surf_hi
                        cen = np.array([(ci + 0.5) * CELL, surf_hi, (cj + 0.5) * CELL])
                        k = (n.get('name', str(ni)), mname, int(cen[0] // 2), int(cen[2] // 2))
                        h = hits.setdefault(k, [np.inf, 0, 0, set(), 1 << 30, np.zeros(3)])
                        h[0] = min(h[0], clear)
                        h[1] += 1
                        h[2] += c[3]
                        h[3] |= c[4]
                        h[4] = min(h[4], c[5])
                        h[5] += cen
    rows = []
    for (name, mname, _, _), h in hits.items():
        cen = h[5] / h[1]
        gm = S.game(cen[None])[0]
        rows.append((name, mname, kind_of(name, mname), cen, gm, h[0], h[1], h[2], sorted(h[3]), h[4]))
    rows.sort(key=lambda r: (r[9], r[0]))
    with open(a.out, 'w') as f:
        f.write('key\tmaterial\tkind\tgltf_x\tgltf_y\tgltf_z\tgame_x_ft\tgame_y_ft\tgame_z_ft\tlowest_over_surface_cm\twheel_cells\twheel_samples\tcars\tfirst_field\n')
        for r in rows:
            f.write(f"{r[0]}\t{r[1]}\t{r[2]}\t{r[3][0]:.2f}\t{r[3][1]:.2f}\t{r[3][2]:.2f}\t{r[4][0]:.1f}\t{r[4][1]:.1f}\t{r[4][2]:.1f}\t{r[5] * 100:.1f}\t{r[6]}\t{r[7]}\t"
                    f"{','.join(map(str, r[8]))}\t{r[9]}\n")
    kinds = {}
    for r in rows:
        kinds.setdefault(r[2], [0, 0])
        kinds[r[2]][0] += 1
        kinds[r[2]][1] += r[7]
    print('places', len(rows), 'by kind (places, wheel samples):', kinds)


if __name__ == '__main__':
    main()
