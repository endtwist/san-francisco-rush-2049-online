"""tools/contact/gap.py -- each game wheel against the ground render2 draws under it, over the recorded drive: floating, sunk, flicker.

  python3 -I tools/contact/gap.py CONTACTS.ndjson WHEELS.tsv SCENE_DIR OUT_DIR [--label NAME]

CONTACTS.ndjson   tools/contact/replay.sh r2 (RUSH_CONTACT_LOG=1): every render2 frame of the game, each game wheel near the eye as
                  render2 placed it and the highest visible surface under its centre (render2/src/r2_contact.c: the rebuilt world's
                  up-facing triangles and that frame's game track triangles), with how many non-decal surfaces lie within 1.5 cm of it
WHEELS.tsv        tools/parity/record.sh with RECORD_WHEELS=1: the game's own state per field, car and wheel (the physics' tyre contact
                  point TIRERWR, its compression, its road codes: 8 off the ground)
SCENE_DIR         the render2 scene (track4_stretch.gltf): which surface lies under the wheel (its material's class)

Per render2 wheel: matched to the game's wheel at that field (the nearest tyre contact point within 1.2 m, fields f-3 .. f+1: the
drawn frame can trail the physics); off the ground in the game (road code 8, or compression < 0) it is left out (the original shows the
car above its road there too). Its contact point is the game's tyre point; the collision surface under it the game's own wheel query
(tools/parity/common.game_ground). Gaps, cm, positive floating, negative sunk:
  gap       the collision surface minus the visible surface at the contact (what a car stands on against what is drawn there)
  tyre      the drawn wheel's lowest point minus the visible surface (the game's own wheel sits a few cm into its road: the same in
            the original)
  fight     2+ non-decal surfaces within 1.5 cm of the visible top at the contact (a depth fight), or the top alternating between the
            rebuilt world and the game's track at under 3 cm between neighbouring frames of the same wheel
Writes gap.tsv (every wheel sample), gap.json and gap.md (p50 / p95 / max per surface class, the worst spots with their track position).
"""
import argparse
import json
import os
import sys

import numpy as np
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))
import common as C  # noqa: E402

CLASSES = [('road_', 'road'), ('cut_paint', 'paint'), ('rail_', 'rails'), ('slot_', 'rails'), ('kerb', 'kerb'), ('pavement', 'sidewalk'),
           ('plaza', 'sidewalk'), ('grass', 'other'), ('', 'other')]
DRIVABLE = ('road', 'paint', 'rails', 'kerb', 'sidewalk', 'other', 'n64')


def surface_class(name):
    for pre, cls in CLASSES:
        if name.startswith(pre):
            return cls
    return 'other'


def paint_alpha(scene_dir, pts_xz):
    """the road paint's alpha (its base colour texture's, at its uv) under x, z points; nan where no paint triangle lies"""
    from PIL import Image
    g = json.load(open(os.path.join(scene_dir, 'track4_stretch.gltf')))
    bins = [open(os.path.join(scene_dir, b['uri']), 'rb').read() for b in g['buffers']]
    tris, uvs, imgs, owner = [], [], [], []
    M = {}
    stack = [(i, np.eye(4)) for i in g['scenes'][g.get('scene', 0)]['nodes']]
    while stack:
        i, Pm = stack.pop()
        n = g['nodes'][i]
        W = Pm @ C._trs(n)
        M[i] = W
        stack += [(c, W) for c in n.get('children', [])]
    cache = {}
    for i, W in M.items():
        n = g['nodes'][i]
        if 'mesh' not in n:
            continue
        for p in g['meshes'][n['mesh']]['primitives']:
            mat = g['materials'][p['material']]
            if not mat['name'].startswith('cut_paint'):
                continue
            tex = mat['pbrMetallicRoughness'].get('baseColorTexture')
            if tex is None:
                continue
            uri = g['images'][g['textures'][tex['index']]['source']]['uri']
            if uri not in cache:
                cache[uri] = np.asarray(Image.open(os.path.join(scene_dir, uri)).convert('RGBA'))[:, :, 3] / 255.0
            pos = C._accessor(g, bins, p['attributes']['POSITION'])
            uv = C._accessor(g, bins, p['attributes']['TEXCOORD_' + str(tex.get('texCoord', 0))])
            idx = C._accessor(g, bins, p['indices']).astype(np.int64).reshape(-1, 3)
            w = (np.c_[pos, np.ones(len(pos))] @ W.T)[:, :3]
            tris.append(w[idx]); uvs.append(uv[idx]); owner += [uri] * len(idx)
    if not tris:
        return np.full(len(pts_xz), np.nan)
    T, U = np.concatenate(tris), np.concatenate(uvs)
    grid = C.TriGrid(T, 1.0)
    pi, ti, _ = grid.heights(pts_xz)
    out = np.full(len(pts_xz), np.nan)
    for p_, t_ in zip(pi, ti):
        a, b, c = T[t_][:, [0, 2]]
        v0, v1, w_ = b - a, c - a, pts_xz[p_] - a
        d = v0[0] * v1[1] - v0[1] * v1[0]
        if abs(d) < 1e-12:
            continue
        l1 = (w_[0] * v1[1] - w_[1] * v1[0]) / d
        l2 = (v0[0] * w_[1] - v0[1] * w_[0]) / d
        uv = (1 - l1 - l2) * U[t_][0] + l1 * U[t_][1] + l2 * U[t_][2]
        im = cache[owner[t_]]
        h, wd = im.shape
        x = int(np.floor((uv[0] % 1.0) * wd)) % wd
        y = int(np.floor((uv[1] % 1.0) * h)) % h
        out[p_] = max(out[p_], im[y, x]) if np.isfinite(out[p_]) else im[y, x]
    return out


def load_contacts(path):
    rows = []
    for line in open(path):
        r = json.loads(line)
        w = np.array([np.nan if v is None else v for v in r['w']], np.float64).reshape(-1, r.get('n', 16))[:, :19]
        seen = []
        for k in range(len(w)):
            c = w[k, 1:4]
            if any(np.linalg.norm(c - s) < 0.2 for s in seen):   # (a wheel drawn in two parts: rim and tyre)
                continue
            seen.append(c)
            rows.append(np.r_[r['field'], w[k]])
    return np.array(rows)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('contacts')
    ap.add_argument('wheels')
    ap.add_argument('scene')
    ap.add_argument('out')
    ap.add_argument('--label', default='')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    L = C.layout()
    S = C.Space(L['origin'])
    R = load_contacts(a.contacts)
    print('[gap] render2 wheel samples', len(R), 'frames', len(np.unique(R[:, 0])))
    # the game's wheels, by field
    G = np.loadtxt(a.wheels, skiprows=1)
    fields = np.unique(R[:, 0]).astype(int)
    G = G[np.isin(G[:, 0].astype(int), np.r_[fields, fields - 1, fields - 2, fields - 3, fields + 1])]
    byf = {}
    for f in np.unique(G[:, 0]).astype(int):
        byf[f] = G[G[:, 0] == f]
    centre_game = S.game(R[:, 2:5])
    match = np.full(len(R), -1, np.int64)
    gw = np.full((len(R), G.shape[1]), np.nan)
    for i in range(len(R)):
        f = int(R[i, 0])
        best = 1.2 / C.FT
        for ff in (f, f - 1, f - 2, f - 3, f + 1):
            g = byf.get(ff)
            if g is None:
                continue
            d = np.hypot(g[:, 3] - centre_game[i, 0], g[:, 5] - centre_game[i, 2])
            k = int(np.argmin(d))
            if d[k] < best:
                best = d[k]
                gw[i] = g[k]
                match[i] = k
    matched = match >= 0
    grounded = matched & (gw[:, 7] != 8) & (gw[:, 6] >= 0)
    print('[gap] matched to a game wheel', int(matched.sum()), 'grounded', int(grounded.sum()))
    # the contact: the game's tyre point (xz) on its collision surface (the game's own wheel query)
    cp = gw[:, 3:6].copy()
    cp[~matched] = centre_game[~matched]
    gq = C.game_ground(cp + np.array([0, 1.5, 0]))
    col_y = np.where(gq['hit'] & ~np.isin(gq['surf'], [5, 6, 15]), gq['y'], np.nan)
    contact_gl = S.gltf(np.c_[cp[:, 0], np.where(np.isfinite(col_y), col_y, cp[:, 1]), cp[:, 2]])
    # the visible surface at the contact: the rebuilt world's highest up-facing triangle (decals too: the paint is what shows) within
    # 0.6 m over the contact, or the game's track top render2 found under the drawn wheel when higher
    scene = C.Scene(a.scene)
    up = (scene.normal[:, 1] > 0.5) | (scene.normal[:, 1] < -0.5)
    near = cKDTree(contact_gl[:, [0, 2]]).query(scene.tris.mean(1)[:, [0, 2]], distance_upper_bound=8.0)[0] < 8.0
    sel = np.flatnonzero(up & near & (scene.area > 1e-8))
    grid = C.TriGrid(scene.tris[sel], 1.0)
    pi, ti, yy = grid.heights(contact_gl[:, [0, 2]])
    ok = yy <= contact_gl[pi, 1] + 0.6
    pi, ti, yy = pi[ok], ti[ok], yy[ok]
    o = np.lexsort((yy, pi))
    pi, ti, yy = pi[o], ti[o], yy[o]
    last = np.r_[pi[1:] != pi[:-1], True] if len(pi) else np.zeros(0, bool)
    vis_y = np.full(len(R), np.nan)
    vis_t = np.full(len(R), -1)
    vis_y[pi[last]] = yy[last]
    vis_t[pi[last]] = sel[ti[last]]
    # the glTF's own coincident surfaces at the top (not counting a decal over what it lies on)
    mats = scene.material
    gj = json.load(open(os.path.join(a.scene, 'track4_stretch.gltf')))
    decal_names = {m['name'] for m in gj['materials'] if (m.get('alphaMode') == 'MASK' and m['name'].startswith(('cut_', 'road_')))
                   or (m.get('extras') or {}).get('r2_decal')}
    is_decal = np.isin(scene.material, list(decal_names))
    top_of = np.full(len(R), np.nan)
    top_of[pi[last]] = yy[last]
    close = np.abs(yy - top_of[pi]) < 0.015
    nd = np.bincount(pi[close & ~is_decal[sel[ti]]], minlength=len(R))
    # the drawn wheel's centre against where the game's tyre is (the drawn frame's lag)
    track_top = R[:, 7]
    use_track = np.isfinite(track_top) & (~np.isfinite(vis_y) | (track_top > vis_y + 0.005))
    # (the runtime top is under the drawn wheel's centre; the contact's own height is used where the world's is absent)
    vis = np.where(use_track, track_top, vis_y)
    cls = np.array([surface_class(mats[t]) if t >= 0 else 'none' for t in vis_t], object)
    # the paint layer covers the whole road (alpha cut out): paint where its texel shows, else the road under it
    pa = paint_alpha(a.scene, contact_gl[:, [0, 2]])
    cls[(cls == 'paint') & ~(pa >= 0.5)] = 'road'
    cls[use_track] = 'n64'
    col_gl = contact_gl[:, 1]
    # something that is not a drivable surface over the contact, more than 10 cm over the ground (a tree's branch, a facade's ledge,
    # a lamp): not the road the tyre meets but scenery in the car's way (the parity judge's keep-out): counted apart
    drivable_mat = np.array([surface_class(mats[t]) != 'other' or mats[t].startswith('grass') if t >= 0 else False for t in vis_t])
    obstruction = ~use_track & (vis_t >= 0) & ~drivable_mat & (vis - col_gl > 0.10)
    # the game's own draws over the wheel more than 10 cm over the ground (its sparks and dust as the car scrapes a wall, a sign's
    # base): not a road it stands on either
    obstruction_track = use_track & (vis - col_gl > 0.10)
    obstruction |= obstruction_track
    cls[obstruction] = 'obstruction'
    gap = (col_gl - vis) * 100
    tyre = (R[:, 5] - np.where(use_track, track_top, R[:, 15])) * 100
    near_rt = R[:, 8]
    fight = (near_rt >= 2) | (nd >= 2)
    # alternation: the same wheel (car, rounded slot) in neighbouring frames switching source with the two tops under 3 cm apart
    src = R[:, 9]
    alt = np.zeros(len(R), bool)
    key = R[:, 1] * 10 + np.where(matched, gw[:, 2], -1)
    order = np.lexsort((R[:, 0], key))
    for i0, i1 in zip(order[:-1], order[1:]):
        if key[i0] == key[i1] and R[i1, 0] - R[i0, 0] <= 3 and src[i0] != src[i1] and src[i0] > 0 and src[i1] > 0:
            if np.isfinite(R[i1, 6]) and np.isfinite(R[i1, 7]) and abs(R[i1, 6] - R[i1, 7]) < 0.03:
                alt[i0] = alt[i1] = True
    fight |= alt
    # the track position: arc length along the stretch's centre line (ft) and the side offset
    st = L['stations']
    cen = np.array([p['centre'] for p in st])
    ss = np.array([p['s'] for p in st])
    _, k = cKDTree(cen[:, [0, 2]]).query(cp[:, [0, 2]])
    s_ft = ss[k]
    valid = grounded & np.isfinite(gap) & np.isfinite(col_y)
    with open(os.path.join(a.out, 'gap.tsv'), 'w') as f:
        f.write('field\tcar\twheel\tgame_x\tgame_y\tgame_z\ts_ft\tclass\tcollision_y_m\tvisible_y_m\tgap_cm\ttyre_cm\tgrounded\tfight\tnear\tsource\tgltf_x\tgltf_z\tsuscomp_ft\n')
        for i in range(len(R)):
            f.write('%d\t%d\t%d\t%.2f\t%.3f\t%.2f\t%.0f\t%s\t%.4f\t%.4f\t%.2f\t%.2f\t%d\t%d\t%d\t%d\t%.2f\t%.2f\t%.4f\n' % (
                R[i, 0], R[i, 1], gw[i, 2] if matched[i] else -1, cp[i, 0], cp[i, 1], cp[i, 2], s_ft[i], cls[i], col_gl[i], vis[i],
                gap[i], tyre[i], grounded[i], fight[i], near_rt[i] if np.isfinite(near_rt[i]) else -1, src[i] if np.isfinite(src[i]) else -1,
                contact_gl[i, 0], contact_gl[i, 2], gw[i, 6]))
    res = {'label': a.label, 'contacts': a.contacts, 'scene': os.path.abspath(a.scene), 'samples': int(len(R)), 'frames': int(len(fields)),
           'matched': int(matched.sum()), 'grounded': int(grounded.sum()), 'measured': int(valid.sum()),
           'no_visible_surface': int((grounded & ~np.isfinite(vis)).sum()), 'classes': {}, 'worst': []}
    res['obstruction'] = {'samples': int((grounded & obstruction).sum()), 'materials': sorted({mats[t] for t in vis_t[grounded & obstruction & ~obstruction_track]}
                                                                                       | ({'the game\'s own draws (sparks, dust)'} if (grounded & obstruction_track).any() else set()))}
    lines = [f'# Wheel contact gaps {a.label}', '', f'render2 wheel samples {len(R)} in {len(fields)} frames; matched to the game\'s wheels '
             f'{int(matched.sum())}; on the ground (the game\'s road code and compression) {int(grounded.sum())}; measured {int(valid.sum())}; '
             f'no visible surface under a grounded wheel: {res["no_visible_surface"]}', '',
             'gap = the game\'s collision surface minus the visible surface at the tyre\'s contact (cm; + floating, - sunk). tyre = the drawn '
             'wheel\'s lowest point minus the visible surface. fight = depth fight or alternating surfaces at the contact.', '',
             '| class | samples | gap p50 | abs p95 | abs max | tyre p50 | tyre p95 abs | fights | gate (p95 <= 2, max <= 5, no fight) |', '|---|---|---|---|---|---|---|---|---|']
    gate = True
    for c in DRIVABLE:
        m = valid & (cls == c)
        if not m.any():
            continue
        g = gap[m]
        t = tyre[m][np.isfinite(tyre[m])]
        row = {'samples': int(m.sum()), 'gap_p50': float(np.median(g)), 'abs_p95': float(np.percentile(np.abs(g), 95)), 'abs_max': float(np.abs(g).max()),
               'tyre_p50': float(np.median(t)) if len(t) else None, 'tyre_abs_p95': float(np.percentile(np.abs(t), 95)) if len(t) else None,
               'fights': int((fight & m).sum())}
        row['pass'] = row['abs_p95'] <= 2.0 and row['abs_max'] <= 5.0 and row['fights'] == 0
        gate &= row['pass']
        res['classes'][c] = row
        lines.append(f"| {c} | {row['samples']} | {row['gap_p50']:+.2f} | {row['abs_p95']:.2f} | {row['abs_max']:.2f} | "
                     f"{row['tyre_p50'] if row['tyre_p50'] is None else format(row['tyre_p50'], '+.2f')} | "
                     f"{row['tyre_abs_p95'] if row['tyre_abs_p95'] is None else format(row['tyre_abs_p95'], '.2f')} | {row['fights']} | "
                     f"{'pass' if row['pass'] else 'FAIL'} |")
    m = valid & np.isin(cls, list(DRIVABLE))
    res['all'] = {'abs_p95': float(np.percentile(np.abs(gap[m]), 95)) if m.any() else None, 'abs_max': float(np.abs(gap[m]).max()) if m.any() else None,
                  'fights': int((fight & m).sum())}
    res['pass'] = bool(gate)
    if res['obstruction']['samples']:
        lines += ['', f"obstruction (scenery over a grounded wheel, more than 10 cm over the ground; not a surface it meets): "
                  f"{res['obstruction']['samples']} samples, {', '.join(res['obstruction']['materials'])}"]
    lines += ['', f"all: abs p95 {res['all']['abs_p95']:.2f} cm, abs max {res['all']['abs_max']:.2f} cm, fights {res['all']['fights']}; gate: "
              f"{'PASS' if gate else 'FAIL'}", '', '## Worst spots (by |gap|, one per 20 ft of track)', '',
              '| field | car | wheel | s (ft) | class | gap cm | tyre cm | fight | glTF x, z |', '|---|---|---|---|---|---|---|---|---|']
    idx = np.flatnonzero(valid & np.isin(cls, list(DRIVABLE)))
    idx = idx[np.argsort(-np.abs(gap[idx]))]
    used = []
    for i in idx:
        if any(abs(s_ft[i] - u) < 20 for u in used):
            continue
        used.append(s_ft[i])
        w = {'field': int(R[i, 0]), 'car': int(R[i, 1]), 'wheel': int(gw[i, 2]), 's_ft': float(s_ft[i]), 'class': cls[i], 'gap_cm': float(gap[i]),
             'tyre_cm': float(tyre[i]) if np.isfinite(tyre[i]) else None, 'fight': bool(fight[i]), 'gltf': [float(contact_gl[i, 0]), float(contact_gl[i, 2])]}
        res['worst'].append(w)
        lines.append(f"| {w['field']} | {w['car']} | {w['wheel']} | {w['s_ft']:.0f} | {w['class']} | {w['gap_cm']:+.2f} | "
                     f"{'' if w['tyre_cm'] is None else format(w['tyre_cm'], '+.2f')} | {'yes' if w['fight'] else ''} | {w['gltf'][0]:.1f}, {w['gltf'][1]:.1f} |")
        if len(used) >= 15:
            break
    fi = np.flatnonzero(valid & fight)
    if len(fi):
        lines += ['', f'## Fights ({len(fi)} samples)', '', '| field | car | s (ft) | class | near | source |', '|---|---|---|---|---|---|']
        for i in fi[:: max(1, len(fi) // 15)][:15]:
            lines.append(f'| {int(R[i, 0])} | {int(R[i, 1])} | {s_ft[i]:.0f} | {cls[i]} | {int(near_rt[i]) if np.isfinite(near_rt[i]) else -1} | {int(src[i])} |')
    json.dump(res, open(os.path.join(a.out, 'gap.json'), 'w'), indent=1)
    open(os.path.join(a.out, 'gap.md'), 'w').write('\n'.join(lines) + '\n')
    print('\n'.join(lines[:20 + len(res['classes'])]))


if __name__ == '__main__':
    main()
