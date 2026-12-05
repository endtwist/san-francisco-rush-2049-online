"""tools/contact/surface_check.py -- the render2 scene's drivable surfaces against the game's collision surface, without the game running.

  python3 -I tools/contact/surface_check.py SCENE_DIR [--n 20000] [--json OUT.json]

Per drivable material (road, paint, pavements, plaza, kerb, rails, slot, grass): random points on its up-facing triangles (by area)
where the game's wheel query finds drivable ground within 0.6 m; the collision height minus the drawn height there (cm), and how many
other surfaces that are not decals lie within 1.5 cm of the drawn one at that point (2+: a depth fight).
"""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))
import common as C  # noqa: E402

MATS = ['road_asphalt', 'cut_paint_yellow', 'pavement', 'pavement_b', 'plaza', 'kerb_stone', 'rail_steel', 'slot_dark', 'grass']


def main():
    d = sys.argv[1]
    n = int(sys.argv[sys.argv.index('--n') + 1]) if '--n' in sys.argv else 20000
    sc = C.Scene(d)
    L = C.layout()
    S = C.Space(L['origin'])
    g = json.load(open(os.path.join(d, 'track4_stretch.gltf')))
    decal_names = {m['name'] for m in g['materials'] if (m.get('alphaMode') == 'MASK' and m['name'].startswith(('cut_', 'road_')))
                   or (m.get('extras') or {}).get('r2_decal')}
    is_decal = np.isin(sc.material, list(decal_names))
    up = np.abs(sc.normal[:, 1]) > 0.5
    rng = np.random.default_rng(1)
    allsel = np.flatnonzero(up & np.isin(sc.material, MATS))
    grid = C.TriGrid(sc.tris[allsel], 1.0)
    out = {}
    for m in MATS:
        s = np.flatnonzero((sc.material == m) & up)
        if not len(s):
            continue
        A = sc.area[s]
        k = rng.choice(len(s), size=n, p=A / A.sum())
        u = rng.random((n, 2))
        f = u.sum(1) > 1
        u[f] = 1 - u[f]
        T = sc.tris[s[k]]
        Pt = T[:, 0] + u[:, :1] * (T[:, 1] - T[:, 0]) + u[:, 1:] * (T[:, 2] - T[:, 0])
        gp = S.game(Pt)
        q = C.game_ground(gp + np.array([0, 2.0, 0]))
        cy = S.gltf(np.c_[gp[:, 0], q['y'], gp[:, 2]])[:, 1]
        ok = q['hit'] & ~np.isin(q['surf'], [5, 6, 15]) & (np.abs(cy - Pt[:, 1]) < 0.6)
        dcm = (cy - Pt[:, 1]) * 100
        pi, ti, yy = grid.heights(Pt[:, [0, 2]])
        close = (np.abs(yy - Pt[pi, 1]) < 0.015) & ~is_decal[allsel[ti]]
        layers = np.bincount(pi[close], minlength=n)
        dd = dcm[ok]
        r = {'points': int(ok.sum()), 'over_collision': float(ok.mean()), 'p50_cm': float(np.median(dd)) if len(dd) else None,
             'abs_p95_cm': float(np.percentile(np.abs(dd), 95)) if len(dd) else None, 'abs_max_cm': float(np.abs(dd).max()) if len(dd) else None,
             'fight_points': int(((layers >= 2) & ok).sum()) if m not in decal_names else int(((layers >= 1) & ok & False).sum())}
        out[m] = r
        print(f"{m:18s} over collision {r['over_collision']:.2f}  coll-drawn cm p50 {r['p50_cm']:+.2f}  abs p95 {r['abs_p95_cm']:.2f}  "
              f"max {r['abs_max_cm']:.2f}  depth-fight points {r['fight_points']}")
    if '--json' in sys.argv:
        json.dump(out, open(sys.argv[sys.argv.index('--json') + 1], 'w'), indent=1)


if __name__ == '__main__':
    main()
