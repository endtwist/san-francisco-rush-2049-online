"""tools/contact/tyre_gap.py -- what the player sees: each grounded wheel's lowest drawn point against the surface drawn under it, in render2
and in the original renderer (the game's own track), over the recorded drive.

  python3 -I tools/contact/tyre_gap.py CONTACTS.ndjson WHEELS.tsv OUT_DIR [--label NAME] [--original]

CONTACTS.ndjson   tools/contact/replay.sh r2: every render2 frame's wheels as drawn (render2/src/r2_contact.c: the whole wheel model's lowest
                  point under its centre) and the highest visible surface under each
WHEELS.tsv        tools/parity/record.sh RECORD_WHEELS=1: the game's road codes per wheel (8: off the ground), matched by field and place
--original        the surface is the original renderer's instead: the N64 track's ground triangles (tools/rebuild/track4_layout.json
                  ground: the game's own road, pavement, plaza, grass as its renderer draws them), the game's track render2 drew where the
                  layout has none; the wheels as the game places them (record the contacts with render2's setting contact_settle 0)
Gap cm = the tyre's lowest point minus the surface (+ floating, - sunk); a surface more than 10 cm over the game's collision under the
wheel is scenery in the way (obstruction), counted apart. Writes tyre.tsv and tyre.md: p50, |gap| p95 and max per surface
class (the original's classes from the layout; render2's from the scene under it is not needed: one table, all grounded wheels).
"""
import argparse
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))
sys.path.insert(0, HERE)
import common as C  # noqa: E402
from gap import load_contacts  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('contacts')
    ap.add_argument('wheels')
    ap.add_argument('out')
    ap.add_argument('--label', default='')
    ap.add_argument('--original', action='store_true')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    L = C.layout()
    S = C.Space(L['origin'])
    R = load_contacts(a.contacts)
    G = np.loadtxt(a.wheels, skiprows=1)
    fields = np.unique(R[:, 0]).astype(int)
    G = G[np.isin(G[:, 0].astype(int), np.r_[fields, fields - 1, fields - 2, fields - 3, fields - 4, fields - 5, fields + 1])]
    byf = {int(f): G[G[:, 0] == f] for f in np.unique(G[:, 0])}
    cg = S.game(R[:, 2:5])
    grounded = np.zeros(len(R), bool)
    for i in range(len(R)):
        best = 1.2 / C.FT
        for ff in range(int(R[i, 0]) - 5, int(R[i, 0]) + 2):
            g = byf.get(ff)
            if g is None:
                continue
            d = np.hypot(g[:, 3] - cg[i, 0], g[:, 5] - cg[i, 2])
            k = int(np.argmin(d))
            if d[k] < best:
                best = d[k]
                grounded[i] = g[k, 7] != 8 and g[k, 6] >= 0
    # the game's own flag for the wheel, recorded with the frame render2 drew (render2_wheel_contacts [16]: the tyre's height over its road,
    # 0 on the ground; the game bridge carries it with the frame): where present it decides, the recorded drive's road codes (matched by
    # place over neighbouring fields: a field off at speed, so a takeoff or a landing can be taken for the other) only where it is not
    tsv_grounded = grounded.copy()
    if R.shape[1] > 17:
        have = np.isfinite(R[:, 17])
        grounded = np.where(have, R[:, 17] == 0, grounded)
        print(f'grounded by the frame\'s own flag: {int(have.sum())} of {len(R)} wheel samples; the flag and the recorded road codes disagree on '
              f'{int((have & (grounded != tsv_grounded)).sum())}')
    low = R[:, 5]
    surf = R[:, 15].copy()
    cls = np.where(R[:, 9] == 2, 'game track', 'rebuilt')
    if a.original:
        tris = np.array([g['v'] for g in L['ground']], float)
        names = np.array([g['class'] for g in L['ground']])
        T = S.gltf(tris.reshape(-1, 3)).reshape(-1, 3, 3)
        grid = C.TriGrid(T, 1.0)
        pi, ti, yy = grid.heights(R[:, [2, 4]])
        ok = yy <= low[pi] + 0.6
        top = np.full(len(R), np.nan)
        tc = np.full(len(R), '', object)
        for p_, t_, y in zip(pi[ok], ti[ok], yy[ok]):
            if not (y <= top[p_]):
                top[p_], tc[p_] = y, names[t_]
        have = np.isfinite(top)
        surf = np.where(have, top, R[:, 7])
        cls = np.where(have, tc, 'game track')
    gap = (low - surf) * 100
    # a surface drawn more than 10 cm over the game's collision under the wheel is not a road it stands on but something in its way (a
    # facade's ledge beside the start's grid, a hedge's base, the game's own smoke): counted apart (the parity judge's keep-out)
    q = C.game_ground(S.game(R[:, 2:5]) + np.array([0, 1.5, 0]))
    coll = S.gltf(np.c_[S.game(R[:, 2:5])[:, 0], q['y'], S.game(R[:, 2:5])[:, 2]])[:, 1]
    obstruction = grounded & q['hit'] & np.isfinite(surf) & (surf - coll > 0.10)
    cls = np.where(obstruction, 'obstruction', cls)
    # a second part drawn for one game tyre (render2_wheel_contacts [18] >= 1000: moved with the lowest part, the one that meets the road)
    second = (R[:, 19] >= 1000) if R.shape[1] > 19 else np.zeros(len(R), bool)
    valid = grounded & np.isfinite(gap) & ~obstruction & ~second
    with open(os.path.join(a.out, 'tyre.tsv'), 'w') as f:
        f.write('field\tcar\tclass\tgrounded\ttyre_low_y_m\tsurface_y_m\tgap_cm\n')
        for i in range(len(R)):
            f.write('%d\t%d\t%s\t%d\t%.4f\t%.4f\t%.2f\n' % (R[i, 0], R[i, 1], cls[i], grounded[i], low[i], surf[i], gap[i]))
    lines = [f'# Tyre to visible surface {a.label} ({"original renderer: the N64 track" if a.original else "render2"})', '',
             f'grounded wheel samples {int(valid.sum())} of {len(R)} (the game\'s flag with the frame, else its road codes); gap = the tyre\'s lowest drawn point minus the '
             'surface drawn under it (cm; + floating, - sunk)', '', '| surface | samples | p50 | abs p95 | abs max | gate (p95 <= 2, max <= 5) |', '|---|---|---|---|---|---|']
    res = {'label': a.label, 'original': a.original, 'classes': {}}
    res['obstruction_samples'] = int(obstruction.sum())
    for c in sorted(set(cls[valid])) + ['all']:
        m = valid & ((cls == c) if c != 'all' else True)
        g = gap[m]
        r = {'samples': int(m.sum()), 'p50': float(np.median(g)), 'abs_p95': float(np.percentile(np.abs(g), 95)), 'abs_max': float(np.abs(g).max())}
        r['pass'] = r['abs_p95'] <= 2 and r['abs_max'] <= 5
        res['classes'][c] = r
        lines.append(f"| {c} | {r['samples']} | {r['p50']:+.2f} | {r['abs_p95']:.2f} | {r['abs_max']:.2f} | {'pass' if r['pass'] else 'FAIL'} |")
    lines += ['', f"obstruction (a surface drawn more than 10 cm over the collision under a grounded wheel, not a road): {int(obstruction.sum())} samples"]
    json.dump(res, open(os.path.join(a.out, 'tyre.json'), 'w'), indent=1)
    open(os.path.join(a.out, 'tyre.md'), 'w').write('\n'.join(lines) + '\n')
    print('\n'.join(lines))


if __name__ == '__main__':
    main()
