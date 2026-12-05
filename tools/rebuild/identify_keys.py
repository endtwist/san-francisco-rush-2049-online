"""tools/rebuild/identify_keys.py -- the facts for identifying each facade / prop key of the stretch (before building anything):
where every piece using it is, how big, which way it faces, how far from the drive's path, and the drive's frames that see it best.

  Blender --background --disable-autoexec PHASE1B/remaster.blend --python tools/rebuild/identify_keys.py -- OUT.json

Every piece of n64_base (v2's scene and the stretch's pieces phase 1b added): its middle in game feet and metres, its width and
height (m), its facing (the compass bearing of its largest face's normal, game axes), its distance from the drive's camera path
(tools/rebuild/ingame_eyes.json, every 15th field); and for each drive capture (rebuild-assets/ingame/captures/r2/r2_f*.json, the
original's GL and LQ frames share its camera) the piece's box on the 1920x1080 frame, its share of the frame and its distance.
Each view also gets the share of the piece's sample points the camera actually sees (a ray from the eye against every piece of
the original's base: the first thing it meets is this piece), so the sheets pick views where the piece is in plain sight.
"""
import glob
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

out = sys.argv[sys.argv.index('--') + 1]
FT = C.FT
S = C.Space(C.load_layout())
ROOT = os.path.dirname(os.path.dirname(HERE))
ref = json.load(open(os.path.join(HERE, 'oneframe_camera_f1429.json')))
cap1429 = json.load(open(os.path.join(ROOT, 'rebuild-assets/ingame/captures/r2/r2_f001429.json')))
OFF = [a - b for a, b in zip(ref['eye'], cap1429['eye'])]
r2g = lambda p: (-p[0] / FT, p[1] / FT, p[2] / FT)
cams = []
for p in sorted(glob.glob(os.path.join(ROOT, 'rebuild-assets/ingame/captures/r2/r2_f*.json'))):
    c = json.load(open(p))
    eye = Vector(S.b(r2g([a + b for a, b in zip(c['eye'], OFF)])))
    f, u = c['forward'], c['up']
    fwd = Vector((f[0], -f[2], f[1])).normalized()
    up = Vector((u[0], -u[2], u[1])).normalized()
    right = fwd.cross(up).normalized()
    up = right.cross(fwd)
    cams.append((c['field'], eye, fwd, up, right, math.tan(c['fovY'] / 2)))
eyes = [Vector(S.b(tuple(e['eye_game_ft']))) for e in json.load(open(os.path.join(HERE, 'ingame_eyes.json')))['eyes']]
from mathutils.bvhtree import BVHTree
allv, alltri, owner = [], [], []
for o in bpy.data.collections['n64_base'].objects:
    mw = o.matrix_world
    b = len(allv)
    allv += [mw @ v.co for v in o.data.vertices]
    for p in o.data.polygons:
        alltri.append(tuple(b + vi for vi in p.vertices))
        owner.append(o.name)
bvh = BVHTree.FromPolygons(allv, alltri)
keys = {'%016x' % k for k in list(F2.STRUCT) + list(F2.PROPS)} | {'88860846c4b67f2d'}
res = {}
for o in bpy.data.collections['n64_base'].objects:
    k = o['n64_tex']
    if k not in keys:
        continue
    vs = [o.matrix_world @ v.co for v in o.data.vertices]
    c = sum(vs, Vector()) / len(vs)
    polys = sorted(o.data.polygons, key=lambda p: -p.area)
    n = (o.matrix_world.to_3x3() @ polys[0].normal).normalized()
    hz = Vector((n.x, n.y, 0))
    lo = min(vs, key=lambda v: v.z).z
    hi = max(vs, key=lambda v: v.z).z
    xs = [v.x for v in vs]
    ys = [v.y for v in vs]
    w = max(max(xs) - min(xs), max(ys) - min(ys))
    g = S.game(tuple(c))
    dpath = min(Vector((c.x - e.x, c.y - e.y, 0)).length for e in eyes)
    views = []
    for field, eye, fwd, up, right, t in cams:
        pts = []
        for v in vs:
            d = v - eye
            z = d.dot(fwd)
            if z < 0.5:
                continue
            pts.append(((d.dot(right) / (z * t * 1920 / 1080) + 1) / 2 * 1920, (1 - d.dot(up) / (z * t)) / 2 * 1080, z))
        if len(pts) < 2:
            continue
        x0, x1 = max(0, min(p[0] for p in pts)), min(1920, max(p[0] for p in pts))
        y0, y1 = max(0, min(p[1] for p in pts)), min(1080, max(p[1] for p in pts))
        if x1 - x0 < 8 or y1 - y0 < 8:
            continue
        samp = [p_.center for p_ in o.data.polygons][:40]
        samp = [o.matrix_world @ q for q in samp]
        seen = tot = 0
        for q in samp:
            d = q - eye
            if d.dot(fwd) < 0.5:
                continue
            tot += 1
            hit = bvh.ray_cast(eye, d.normalized(), d.length + 0.5)
            if hit[0] is not None and owner[hit[2]] == o.name:
                seen += 1
        vis = seen / max(1, tot)
        views.append({'field': field, 'box': [round(x0), round(y0), round(x1), round(y1)], 'share': round((x1 - x0) * (y1 - y0) / (1920 * 1080), 4),
                      'dist_m': round(min(p[2] for p in pts), 1), 'in_front': len(pts) == len(vs), 'visible': round(vis, 2)})
    res.setdefault(k, []).append({'piece': o.name, 'stretch_only': bool(o.get('stretch_only')), 'game_ft': [round(x, 1) for x in g],
                                  'blender_m': [round(c.x, 1), round(c.y, 1), round(c.z, 1)], 'width_m': round(w, 1), 'height_m': round(hi - lo, 1),
                                  'foot_z_m': round(lo, 1), 'facing_deg': round(math.degrees(math.atan2(hz.x, hz.y)) % 360) if hz.length > 0.3 else None,
                                  'flat': hz.length <= 0.3, 'dist_path_m': round(dpath, 1), 'views': views})
json.dump(res, open(out, 'w'), indent=0)
print('IDENTIFY', len(res), 'keys', sum(len(v) for v in res.values()), 'pieces')
