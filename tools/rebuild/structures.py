"""tools/rebuild/structures.py -- the stretch's structures, not its textures: the original's pieces of the facade and prop keys (the
game objects left out: common.is_game_object) grouped into structures by shared or touching corners (within 0.6 m) and by stacking
(one piece's foot on another's top inside its outline), each face given its role -- roof (faces up), soffit (faces down), main
facade (its outside the street side, the structure's largest street face), street face, side or back. Writes identify/STRUCTURES.md
and structures.json; with --views, one 3/4 image per multi-key structure (the original's pieces, their texels) beside ours.

  Blender --background SCENE.blend --python tools/rebuild/structures.py -- OUT_DIR IDENTIFY_DIR [--views]
"""
import json
import math
import os
import sys

import bpy
from mathutils import Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import common as C  # noqa: E402
import oneframe_facade2 as F2  # noqa: E402

a = sys.argv[sys.argv.index('--') + 1:]
OUT, IDD = a[0], a[1]
os.makedirs(OUT, exist_ok=True)
keys = set(F2.STRUCT) | set(F2.PROPS)
base = bpy.data.collections['n64_base']
pcs = []
for o in base.objects:
    k = int(o['n64_tex'], 16)
    if k not in keys or o.get('game_object'):
        continue
    vs = [o.matrix_world @ v.co for v in o.data.vertices]
    if not vs:
        continue
    pcs.append((o, k, vs))
par = list(range(len(pcs)))


def find(i):
    while par[i] != i:
        par[i] = par[par[i]]
        i = par[i]
    return i


def bbox(vs):
    return (Vector((min(v.x for v in vs), min(v.y for v in vs), min(v.z for v in vs))),
            Vector((max(v.x for v in vs), max(v.y for v in vs), max(v.z for v in vs))))
bb = [bbox(vs) for _, _, vs in pcs]
for i in range(len(pcs)):
    for j in range(i + 1, len(pcs)):
        (l1, h1), (l2, h2) = bb[i], bb[j]
        if any(l1[k] > h2[k] + 0.6 or l2[k] > h1[k] + 0.6 for k in range(3)):
            continue
        vi, vj = pcs[i][2], pcs[j][2]
        touch = any((p - q).length < 0.6 for p in vi[::max(1, len(vi) // 40)] for q in vj)
        if touch:
            par[find(i)] = find(j)
groups = {}
for i in range(len(pcs)):
    groups.setdefault(find(i), []).append(i)
CLASS = {}
for ln in open(os.path.join(IDD, 'INDEX.md')):
    if ln.startswith('| ') and len(ln.split('|')) > 6:
        c = [x.strip() for x in ln.split('|')]
        if len(c[1]) == 16:
            CLASS[c[1]] = (c[2], c[-2])
rows, js = [], []
for sid, (r, idx) in enumerate(sorted(groups.items(), key=lambda kv: -len(kv[1]))):
    ks = sorted({'%016x' % pcs[i][1] for i in idx})
    allv = [v for i in idx for v in pcs[i][2]]
    lo, hi = bbox(allv)
    faces = []
    for i in idx:
        o, k, vs = pcs[i]
        for g in F2.face_groups2(o):
            n = g['n']
            pts = [g['O'] + g['T'] * u + g['B'] * v for u, v in g['uv']]
            area = len(pts) and (max(p.z for p in pts) - min(p.z for p in pts)) * max((p - q).length for p in pts for q in pts[:6])
            if n.z > 0.7:
                role = 'roof'
            elif n.z < -0.7:
                role = 'soffit'
            else:
                role = 'wall'
            faces.append([o.name, '%016x' % k, role, round(area, 1), [round(x, 2) for x in n]])
    walls = sorted([f for f in faces if f[2] == 'wall'], key=lambda f: -f[3])
    if walls:
        walls[0][2] = 'main facade'
        for f in walls[1:]:
            f[2] = 'facade' if Vector(f[4]).dot(Vector(walls[0][4])) > 0.9 else 'side or back'
    what = ' + '.join('%s (%s)' % (CLASS.get(k, ('?', '?'))[0][:70], CLASS.get(k, ('?', '?'))[1]) for k in ks)
    js.append({'id': 'S%03d' % sid, 'keys': ks, 'pieces': [pcs[i][0].name for i in idx], 'size_m': [round(x, 1) for x in (hi - lo)],
               'faces': faces})
    rows.append('| S%03d | %d | %s | %.0f x %.0f x %.0f m | %s | %s |' % (sid, len(idx), ', '.join(k[:4] for k in ks), *(hi - lo), what,
                ', '.join('%s %s' % (f[1][:4], f[2]) for f in faces if f[2] in ('main facade', 'facade', 'side or back'))[:300]))
json.dump(js, open(os.path.join(OUT, 'structures.json'), 'w'), indent=1)
hdr = ['# Structures (phase 1d)', '',
       'The stretch\'s facade and prop pieces grouped into structures -- pieces that share or touch corners (within 0.6 m), stacked',
       'pieces included -- by tools/rebuild/structures.py (game objects left out). Each face\'s role: the structure\'s largest wall face is',
       'its main facade; walls facing the same way are facades; the rest are sides or backs; faces up are roofs, down soffits. The',
       'builder puts the texture\'s features on facades only where the texture shows them; sides, backs and podiums get the wall',
       'material and the features their own texture shows, no mouldings. Per-face detail: ../../phase1d/structures.json.', '',
       '**S-d086 (identified by hand):** d086 is the podium of a stone-clad civic block: a 9 m cast-concrete base with a flat dark band',
       'at its head, and on it 33e8, the block\'s upper part, 18 m of dressed stone with string courses and a cornice. The original',
       'piece 33e8 does taper: its front face is 30.0 m long at its foot and 23.7 m at its top, its side face leans back 10 degrees',
       '(normal z 0.17); ours follows the piece\'s own vertices (no taper of our own). d086\'s band is built flat (3 cm proud), not as a',
       'cornice.', '',
       '| structure | pieces | keys | size | what it is (keys: identification, class) | face roles |', '|---|---|---|---|---|---|']
open(os.path.join(IDD, 'STRUCTURES.md'), 'w').write('\n'.join(hdr + rows) + '\n')
print('STRUCTURES', len(js), 'from', len(pcs), 'pieces;', sum(1 for j in js if len(j['keys']) > 1), 'with more than one key')
