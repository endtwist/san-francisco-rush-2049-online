"""tools/contact/obstructions.py -- each sample where a grounded wheel found a surface drawn more than 10 cm over the game's collision under
it (tyre_gap.py's "obstruction" class): where, how high, and what it is. A list for the look lane (it fixes the geometry); nothing here
changes the scene.

  python3 -I tools/contact/obstructions.py RUN_DIR SCENE_DIR OUT.tsv

RUN_DIR     tools/contact/replay.sh r2: contacts.ndjson (render2_wheel_contacts; from 28 floats a wheel [20] the highest surface within
            reach before the game's road capped it and [21] its id: a world triangle, or -2 - the game track texture render2 numbered),
            track_textures.ndjson and track_textures/tex_<id>.png (each game track texture render2 was given)
SCENE_DIR   render2's scene (track4_stretch.gltf / .bin)
A sample is one wheel in one drawn frame (the lowest part drawn for each game tyre, grounded by the game's flag with the frame: [16] 0).
The surface is the highest one within reach ([20]; [14] for older logs); the collision is the game's own ground query under the wheel.
Per sample: field, car record, game tyre, the wheel's centre (glTF metres and game feet), the collision and surface heights, how far the
surface is over the collision (cm), where the surface came from (the rebuilt world: its node and material, found again in the glTF at
that point; the game's track: the texture's id, size, texel hash and its PNG in RUN_DIR/track_textures). A summary per object follows
on stdout.
"""
import json
import os
import sys

import warnings

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'rebuild'))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))   # (first: tools/parity/common, not tools/rebuild/common)
import common as C  # noqa: E402
import contact_fit as CF  # noqa: E402


def load(path):
    rows = []
    for line in open(path):
        r = json.loads(line)
        n = r.get('n', 16)
        w = np.array([np.nan if v is None else v for v in r['w']], float).reshape(-1, n)
        if n < 28:
            w = np.c_[w, np.full((len(w), 28 - n), np.nan)]
            w[:, 20] = w[:, 14]
            w[:, 21] = np.where(w[:, 8] == 2, -1e9, np.nan)
        for o in w:
            if n >= 19 and o[18] >= 1000:
                continue   # (a second part drawn for one game tyre)
            rows.append(np.r_[r['field'], o[:28]])
    return np.array(rows)


def main():
    warnings.filterwarnings("ignore", category=RuntimeWarning)
    run, scene, out = sys.argv[1], sys.argv[2], sys.argv[3]
    R = load(os.path.join(run, 'contacts.ndjson'))
    L = C.layout()
    S = C.Space(L['origin'])
    grounded = R[:, 17] == 0
    surf = R[:, 21]
    g = S.game(R[:, 2:5])
    q = C.game_ground(g + np.array([0, 1.5, 0]))
    coll = S.gltf(np.c_[g[:, 0], q['y'], g[:, 2]])[:, 1]
    ob = np.flatnonzero(grounded & q['hit'] & np.isfinite(surf) & (surf - coll > 0.10))
    print('obstruction samples', len(ob), 'of', int(grounded.sum()), 'grounded wheel samples')
    tex = {}
    tp = os.path.join(run, 'track_textures.ndjson')
    if os.path.exists(tp):
        for line in open(tp):
            t = json.loads(line)
            tex[t['id']] = t
    # the rebuilt world's surface at each sample: the triangle under the wheel's centre at the surface's height (within 3 cm)
    gl = json.load(open(os.path.join(scene, 'track4_stretch.gltf')))
    bins = [open(os.path.join(scene, b['uri']), 'rb').read() for b in gl['buffers']]
    Ms = CF.world_matrices(gl)
    pts = np.c_[R[ob, 2], surf[ob], R[ob, 4]]
    found = [None] * len(ob)
    best = np.full(len(ob), 0.03)
    world = np.flatnonzero(~(R[ob, 22] < 0) | np.isnan(R[ob, 22]))   # ([21] >= 0: a world triangle; NaN: older logs)
    if len(world):
        lo, hi = pts[world].min(0) - 0.5, pts[world].max(0) + 0.5
        for ni, n in enumerate(gl['nodes']):
            if 'mesh' not in n or ni not in Ms:
                continue
            for pi, p in enumerate(gl['meshes'][n['mesh']]['primitives']):
                pr = CF.Prim(gl, bins, ni, Ms[ni], n['mesh'], pi)
                T = pr.world[pr.idx]
                tmin, tmax = T.min(1), T.max(1)
                sel = np.flatnonzero((tmax[:, 0] > lo[0]) & (tmin[:, 0] < hi[0]) & (tmax[:, 2] > lo[2]) & (tmin[:, 2] < hi[2]) & (tmax[:, 1] > lo[1]) & (tmin[:, 1] < hi[1]))
                for t in sel:
                    tri = T[t]
                    for k in world:
                        x, y, z = pts[k]
                        if not (tmin[t, 0] <= x <= tmax[t, 0] and tmin[t, 2] <= z <= tmax[t, 2]):
                            continue
                        b = CF.bary(tri[:, [0, 2]], np.array([[x, z]]))[0]
                        if (b < -1e-5).any():
                            continue
                        h = float(b @ tri[:, 1])
                        if abs(h - y) < best[k]:
                            best[k] = abs(h - y)
                            found[k] = (n.get('name', str(ni)), pr.mat, int(t))
    gm = S.game(np.c_[R[ob, 2], surf[ob], R[ob, 4]])
    summary = {}
    with open(out, 'w') as f:
        f.write('field\tcar\tgame_tyre\tgltf_x\tgltf_y\tgltf_z\tgame_x_ft\tgame_y_ft\tgame_z_ft\tcollision_y_m\tsurface_y_m\tover_collision_cm\t'
                'source\tobject\tmaterial_or_texture\tdetail\n')
        for j, i in enumerate(ob):
            sid = R[i, 22]
            if np.isfinite(sid) and sid <= -2:
                tid = int(-2 - sid)
                t = tex.get(tid, {})
                src, obj, mat = 'game track', 'game track batch', f'tex_{tid}'
                detail = f"{t.get('w', '?')}x{t.get('h', '?')} fnv {t.get('fnv', '?')} (track_textures/tex_{tid}.png)"
            elif sid == -1e9:
                src, obj, mat, detail = 'game track', 'game track batch', '?', '(no texture id in this log)'
            else:
                fd = found[j]
                src = 'rebuilt'
                obj, mat = (fd[0], fd[1]) if fd else ('?', '?')
                detail = f'triangle {fd[2]}' if fd else 'not found again in the glTF'
            summary.setdefault((src, obj, mat), []).append(int(R[i, 0]))
            f.write(f"{int(R[i, 0])}\t{int(R[i, 1])}\t{int(R[i, 19])}\t{R[i, 2]:.2f}\t{surf[i]:.3f}\t{R[i, 4]:.2f}\t{gm[j, 0]:.1f}\t{gm[j, 1]:.1f}\t{gm[j, 2]:.1f}\t"
                    f"{coll[i]:.3f}\t{surf[i]:.3f}\t{(surf[i] - coll[i]) * 100:.1f}\t{src}\t{obj}\t{mat}\t{detail}\n")
    for (src, obj, mat), fs in sorted(summary.items(), key=lambda kv: -len(kv[1])):
        print(f'{len(fs):4d} samples  fields {min(fs)}..{max(fs)}  {src}: {obj} / {mat}')


if __name__ == '__main__':
    main()
