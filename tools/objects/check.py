"""The geometry check (scene-spec.md section 5, item 1) for a hand-built object.

usage: Blender --background rebuild-assets/objects/<id>/<id>.blend --python tools/objects/check.py -- <id> [--report PATH]

Reads collection <id> (the object's parts; each carries a 'role': wall / feature / light) and collection <id>_context (the
original pieces around it: 'original', 'context_neighbour', 'context_ground'). Writes rebuild-assets/objects/<id>/check.json
and exits 1 when any test fails. Tests:
  closed        every part is closed: no boundary or non-manifold edges (each shell of each part)
  walls         'wall' faces that stand up (|nz| < 0.5) are vertical within 1 deg (record.json 'slope_ok' lists exceptions)
  grounded      the walls' foot meets the ground under the whole footprint: max gap <= 2 cm, max sink <= 0.3 m
  attached      every feature shell touches another shell (<= 1 cm) and none sits inside the wall mass (> 1 cm deep)
  lights        every light is in open air: not inside any part's closed volume and >= 2 cm from every surface
  self          no part intersects itself (triangle pairs of a part that cross, other than ones sharing a vertex)
  neighbours    no part penetrates a neighbouring original piece (> 2 cm), or the ground plane beyond the footing
  envelope      the object stays within the original's faces + 1.0 m outward (street-face projections) and its height
  drivable      no vertex inside the space the game's cars and chase camera use (tools/rebuild/keepout.py: the track's own
                road / collision resource -- the drivable course, 1.2 m beside it, up to the camera's eye); reports the clearance
                from the object's lowest 4 m to the course and to the keep-out space (the course and its margin, less the cells
                touching a game wall)"""
import json
import math
import os
import sys

import bmesh
import bpy
from mathutils import Vector
from mathutils.bvhtree import BVHTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:]
OID = argv[0]
REPORT = argv[argv.index('--report') + 1] if '--report' in argv else os.path.join(C.obj_dir(OID), 'check.json')
REC = C.load_record(OID)
TOL_ATTACH, TOL_INSIDE, TOL_NEIGH = 0.01, 0.01, 0.02
MAX_GAP, MAX_SINK = 0.02, 0.30

dg = bpy.context.evaluated_depsgraph_get()
parts = [o for o in bpy.data.collections[OID].objects if o.type == 'MESH']
lights = [o for o in bpy.data.collections[OID].objects if o.type == 'LIGHT']
ctx = list(bpy.data.collections[OID + '_context'].objects) if (OID + '_context') in bpy.data.collections else []


def world_bm(o):
    bm = bmesh.new()
    bm.from_mesh(o.data)
    bm.transform(o.matrix_world)
    bm.verts.ensure_lookup_table()
    bm.faces.ensure_lookup_table()
    return bm


def shells(bm):
    """lists of face indices, one per connected shell"""
    seen, out = set(), []
    for f in bm.faces:
        if f.index in seen:
            continue
        stack, sh = [f], []
        seen.add(f.index)
        while stack:
            g = stack.pop()
            sh.append(g.index)
            for e in g.edges:
                for h in e.link_faces:
                    if h.index not in seen:
                        seen.add(h.index)
                        stack.append(h)
        out.append(sh)
    return out


def bvh_of(bm, faces=None):
    fs = faces if faces is not None else range(len(bm.faces))
    verts = [v.co.copy() for v in bm.verts]
    polys = [[v.index for v in bm.faces[i].verts] for i in fs]
    return BVHTree.FromPolygons(verts, polys, all_triangles=False, epsilon=0.0)


RAY_DIRS = ((0.31, 0.17, 0.93), (-0.43, 0.61, 0.66), (0.72, -0.38, 0.58), (-0.27, -0.81, 0.52), (0.55, 0.47, -0.69),
            (-0.66, -0.29, -0.69), (0.13, -0.57, -0.81))


def inside(bvh, p, dirs=RAY_DIRS):
    """parity of ray hits in seven oblique directions (majority): inside a closed surface"""
    votes = 0
    for d in dirs:
        d = Vector(d).normalized()
        q, n_hit = p.copy(), 0
        for _ in range(200):
            hit = bvh.ray_cast(q, d)
            if hit[0] is None:
                break
            n_hit += 1
            q = hit[0] + d * 1e-4
        votes += n_hit % 2
    return votes * 2 > len(dirs)


R = {'id': OID, 'tests': {}, 'pass': True}


def result(name, ok, **kw):
    R['tests'][name] = dict(ok=bool(ok), **kw)
    if not ok:
        R['pass'] = False


BMS = {o.name: world_bm(o) for o in parts}
ROLE = {o.name: o.get('role', 'feature') for o in parts}
SHELLS = {n: shells(bm) for n, bm in BMS.items()}

# ---- closed
bad = {}
for n, bm in BMS.items():
    k = sum(1 for e in bm.edges if not e.is_manifold or e.is_boundary)
    if k:
        bad[n] = k
result('closed', not bad, non_manifold_edges=bad, parts=len(parts), shells=sum(len(s) for s in SHELLS.values()))

# ---- walls vertical
slope_ok = set(REC.get('slope_ok', []))
worst, nbad = 0.0, 0
for n, bm in BMS.items():
    if ROLE[n] != 'wall' or n in slope_ok:
        continue
    for f in bm.faces:
        nz = abs(f.normal.z)
        if nz < 0.5 and f.calc_area() > 1e-4:
            a = math.degrees(math.asin(min(1.0, nz)))
            worst = max(worst, a)
            if a > 1.0:
                nbad += 1
result('walls', nbad == 0, worst_deg=round(worst, 3), faces_over_1deg=nbad)

# ---- ground: the ground pieces' BVH; sample the wall mass's lowest ring of vertices
gpieces = [o for o in ctx if o.get('role') == 'context_ground' and o.type == 'MESH']
G_BMS = [world_bm(o) for o in gpieces]
G_BVH = [bvh_of(b) for b in G_BMS]


def _ground_at(x, y):
    best = None
    for b in G_BVH:
        hit = b.ray_cast(Vector((x, y, 200.0)), Vector((0, 0, -1)))
        if hit[0] is not None and (best is None or hit[0].z > best):
            best = hit[0].z
    return best


def ground_z(x, y, reach=6.0):
    """the drawn ground under (x, y); where the original draws none (under its own building) the nearest drawn ground within
    `reach` m (rings of 8 samples every 0.5 m)"""
    g = _ground_at(x, y)
    if g is not None:
        return g
    r = 0.5
    while r <= reach:
        hs = [h for h in (_ground_at(x + r * math.cos(a * math.pi / 4), y + r * math.sin(a * math.pi / 4)) for a in range(8))
              if h is not None]
        if hs:
            return max(hs)
        r += 0.5
    return None


walls = [n for n in BMS if ROLE[n] == 'wall']
gaps, sinks, samples, missing, nog = [], [], 0, 0, []
for n in walls:
    bm = BMS[n]
    zmin = min(v.co.z for v in bm.verts)
    foot = [v.co for v in bm.verts if v.co.z < zmin + 0.05]
    # sample along the foot's edges every 0.5 m
    pts = []
    for e in bm.edges:
        a, b = e.verts[0].co, e.verts[1].co
        if a.z < zmin + 0.05 and b.z < zmin + 0.05:
            L = (b - a).length
            k = max(1, int(L / 0.5))
            pts += [a.lerp(b, i / k) for i in range(k + 1)]
    for p in pts or foot:
        g = ground_z(p.x, p.y)
        samples += 1
        if g is None:
            missing += 1
            nog.append('(%.2f,%.2f)' % (p.x, p.y))
            continue
        d = p.z - g          # > 0: a gap under the wall; < 0: sunk
        (gaps if d > 0 else sinks).append(abs(d))
mg = max(gaps) if gaps else 0.0
ms = max(sinks) if sinks else 0.0
result('grounded', samples > 0 and mg <= MAX_GAP and ms <= MAX_SINK and missing <= samples * 0.02,
       max_gap=round(mg, 4), max_sink=round(ms, 4), samples=samples, no_ground=missing, no_ground_at=nog[:12])

# ---- self intersections, per part (triangle-triangle crossings; BVH overlap alone also reports touching faces)


def tri_list(bm, faces):
    out = []
    for i in faces:
        f = bm.faces[i]
        vs = [v.co for v in f.verts]
        for t in range(1, len(vs) - 1):
            out.append((vs[0], vs[t], vs[t + 1], i))
    return out


def _seg_dist(p, a, b):
    ab = b - a
    t = max(0.0, min(1.0, (p - a).dot(ab) / max(ab.dot(ab), 1e-12)))
    return (p - (a + ab * t)).length


def tri_tri_cross(a, b, eps=1e-4, edge_margin=0.0):
    """True when two triangles cross (an edge of one passes through the other's interior by more than eps)"""
    def edge_through(t, u):
        n = (t[1] - t[0]).cross(t[2] - t[0])
        if n.length < 1e-12:
            return False
        n.normalize()
        for i in range(3):
            p, q = u[i], u[(i + 1) % 3]
            dp, dq = (p - t[0]).dot(n), (q - t[0]).dot(n)
            if (dp > eps and dq < -eps) or (dp < -eps and dq > eps):
                x = p + (q - p) * (dp / (dp - dq))
                # strictly inside t (barycentric with margin)
                v0, v1, v2 = t[1] - t[0], t[2] - t[0], x - t[0]
                d00, d01, d11 = v0.dot(v0), v0.dot(v1), v1.dot(v1)
                d20, d21 = v2.dot(v0), v2.dot(v1)
                den = d00 * d11 - d01 * d01
                if abs(den) < 1e-14:
                    continue
                bv = (d11 * d20 - d01 * d21) / den
                bw = (d00 * d21 - d01 * d20) / den
                m = 1e-3
                if bv > m and bw > m and bv + bw < 1 - m:
                    if edge_margin and min(_seg_dist(x, t[0], t[1]), _seg_dist(x, t[1], t[2]), _seg_dist(x, t[2], t[0])) < edge_margin:
                        continue
                    return True
        return False
    return edge_through(a[:3], b[:3]) or edge_through(b[:3], a[:3])


self_bad = {}
for n, bm in BMS.items():
    sh_of = {}
    for si, sh in enumerate(SHELLS[n]):
        for i in sh:
            sh_of[i] = si
    b = bvh_of(bm)
    fv = [set(v.index for v in f.verts) for f in bm.faces]
    k = 0
    for i, j in b.overlap(b):
        if i >= j or fv[i] & fv[j]:
            continue
        ti, tj = tri_list(bm, [i]), tri_list(bm, [j])
        if any(tri_tri_cross(x, y) for x in ti for y in tj):
            k += 1
    if k:
        self_bad[n] = k
result('self', not self_bad, crossing_face_pairs=self_bad)

# ---- attached: each feature shell touches some other geometry and none is buried in the wall mass
all_verts = []
all_polys = []
owner = []
for n, bm in BMS.items():
    base = len(all_verts)
    all_verts += [v.co.copy() for v in bm.verts]
    for si, sh in enumerate(SHELLS[n]):
        for i in sh:
            all_polys.append([base + v.index for v in bm.faces[i].verts])
            owner.append((n, si))
ALL = BVHTree.FromPolygons(all_verts, all_polys, all_triangles=False)
mass_bvh = {n: bvh_of(BMS[n]) for n in walls}
floating, buried = [], []
for n, bm in BMS.items():
    if ROLE[n] == 'wall':
        continue
    for si, sh in enumerate(SHELLS[n]):
        vs = {v.index: v.co for i in sh for v in bm.faces[i].verts}
        best = 9e9
        for co in vs.values():
            # nearest surface of another shell: search outward a few times excluding own shell
            hits = ALL.find_nearest_range(co, TOL_ATTACH)
            for loc, nrm, idx, dist in hits:
                if owner[idx] != (n, si):
                    best = min(best, dist)
                    break
            if best <= TOL_ATTACH:
                break
        if best > TOL_ATTACH:
            c = sum(vs.values(), Vector()) / len(vs)
            floating.append('%s#%d@(%.2f,%.2f,%.2f)' % (n, si, c.x, c.y, c.z))
        # buried: shell vertices deeper than TOL_INSIDE inside the mass
        deep = 0
        for co in vs.values():
            for wn, wb in mass_bvh.items():
                near = wb.find_nearest(co)
                if near[0] is not None and near[3] > TOL_INSIDE and inside(wb, co):
                    deep += 1
                    break
        if deep:
            c = sum(vs.values(), Vector()) / len(vs)
            buried.append('%s#%d@(%.2f,%.2f,%.2f):%d' % (n, si, c.x, c.y, c.z, deep))
result('attached', not floating and not buried, floating=floating[:40], n_floating=len(floating), buried=buried[:40],
       n_buried=len(buried))

# ---- lights in open air
SHELL_BVH = []
for n, bm in BMS.items():
    for sh in SHELLS[n]:
        SHELL_BVH.append(bvh_of(bm, sh))
bad_l = []
for L in lights:
    p = L.matrix_world.translation.copy()
    near = ALL.find_nearest(p)
    d = near[3] if near[0] is not None else 9e9
    ins = any(inside(b, p) for b in SHELL_BVH)
    if ins or d < 0.02:
        bad_l.append('%s@(%.2f,%.2f,%.2f) inside=%s d=%.3f' % (L.name, p.x, p.y, p.z, ins, d))
result('lights', not bad_l, lights=len(lights), bad=bad_l)

# ---- neighbours: no part penetrates an original neighbour (their facades are open shells: test our triangles against
# theirs, and our vertices against their footprint boxes) or dips under the ground away from the footing
neigh = [o for o in ctx if o.get('role') == 'context_neighbour' and o.type == 'MESH']
pen = []
for o in neigh:
    nb = world_bm(o)
    nbvh = bvh_of(nb)
    lo = Vector((min(v.co.x for v in nb.verts), min(v.co.y for v in nb.verts), min(v.co.z for v in nb.verts)))
    hi = Vector((max(v.co.x for v in nb.verts), max(v.co.y for v in nb.verts), max(v.co.z for v in nb.verts)))
    # an original building facade (an open L of axis-aligned walls) stands for the box of its footprint; a free-standing wall
    # or sign (oblique faces, or a single plane) is tested by its triangles only
    axis = all(max(abs(f.normal.x), abs(f.normal.y), abs(f.normal.z)) > 0.99 for f in nb.faces)
    box_like = axis and (hi.x - lo.x) > 1.0 and (hi.y - lo.y) > 1.0 and (hi.z - lo.z) > 3.0
    for n, bm in BMS.items():
        b = bvh_of(bm)
        k = 0
        for i, j in b.overlap(nbvh):
            ti = tri_list(bm, [i])
            tj = tri_list(nb, [j])
            if any(tri_tri_cross(x, y, eps=TOL_NEIGH, edge_margin=TOL_NEIGH) for x in ti for y in tj):
                k += 1
        inbox = 0
        if box_like:
            for v in bm.verts:
                c = v.co
                if (lo.x + TOL_NEIGH < c.x < hi.x - TOL_NEIGH and lo.y + TOL_NEIGH < c.y < hi.y - TOL_NEIGH
                        and lo.z + TOL_NEIGH < c.z < hi.z - TOL_NEIGH):
                    inbox += 1
        if k or inbox:
            pen.append('%s x %s: %d crossing, %d inside its box' % (n, o.name, k, inbox))
under = 0
for n, bm in BMS.items():
    if ROLE[n] == 'wall':
        continue
    for v in bm.verts:
        g = ground_z(v.co.x, v.co.y)
        if g is not None and v.co.z < g - MAX_SINK:
            under += 1
result('neighbours', not pen and under == 0, penetrations=pen, feature_verts_under_ground=under)

# ---- envelope: within the original's faces + 1 m outward, and not above its top
orig = [o for o in ctx if o.get('role') == 'original' and o.type == 'MESH']
env = {}
if orig:
    ob = world_bm(orig[0])
    olo = Vector((min(v.co.x for v in ob.verts), min(v.co.y for v in ob.verts), min(v.co.z for v in ob.verts)))
    ohi = Vector((max(v.co.x for v in ob.verts), max(v.co.y for v in ob.verts), max(v.co.z for v in ob.verts)))
    lo = Vector((min(v.co.x for bm in BMS.values() for v in bm.verts), min(v.co.y for bm in BMS.values() for v in bm.verts),
                 min(v.co.z for bm in BMS.values() for v in bm.verts)))
    hi = Vector((max(v.co.x for bm in BMS.values() for v in bm.verts), max(v.co.y for bm in BMS.values() for v in bm.verts),
                 max(v.co.z for bm in BMS.values() for v in bm.verts)))
    out_lo = [round(max(0, olo[i] - lo[i]), 3) for i in range(3)]
    out_hi = [round(max(0, hi[i] - ohi[i]), 3) for i in range(3)]
    env = dict(original_lo=[round(c, 3) for c in olo], original_hi=[round(c, 3) for c in ohi], lo=[round(c, 3) for c in lo],
               hi=[round(c, 3) for c in hi], beyond_lo=out_lo, beyond_hi=out_hi)
    ok = max(out_lo[:2] + out_hi[:2]) <= 1.0 and out_hi[2] <= 0.01 and out_lo[2] <= MAX_SINK + 0.01
    result('envelope', ok, **env)

# ---- drivable: the keep-out space from the game's road / collision resource
try:
    import numpy as np
    sys.path.insert(0, os.path.join(C.WT, 'tools', 'rebuild'))
    import keepout as KO
    O = C._layout_origin()
    K = KO.KeepOut()
    pts = np.array([(O[0] - v.co.x / C.FT, O[1] + v.co.z / C.FT, O[2] - v.co.y / C.FT) for bm in BMS.values() for v in bm.verts])
    hit = K.intrudes(pts)
    # clearance in plan from the object's lowest 4 m to the course and to its margin (cells within 30 m)
    low = pts[pts[:, 1] < pts[:, 1].min() + 4.0 / C.FT]
    gi = ((low[:, 0] - K.x0) / KO.CELL).astype(int)
    gj = ((low[:, 2] - K.z0) / KO.CELL).astype(int)
    R30 = int(30 / C.FT)
    i0, i1 = max(gi.min() - R30, 0), min(gi.max() + R30, K.nx)
    j0, j1 = max(gj.min() - R30, 0), min(gj.max() + R30, K.nz)

    def clear(mask):
        jj, ii = np.nonzero(mask[j0:j1, i0:i1])
        if not len(ii):
            return None
        cx = K.x0 + (ii + i0 + 0.5) * KO.CELL
        cz = K.z0 + (jj + j0 + 0.5) * KO.CELL
        d = np.sqrt((low[:, 0:1] - cx[None]) ** 2 + (low[:, 2:3] - cz[None]) ** 2).min()
        return round(float(d) * C.FT, 2)
    result('drivable', not hit.any(), intruding_verts=int(hit.sum()), clearance_to_course_m=clear(K.course),
           clearance_to_keepout_m=clear(np.isfinite(K.hi)))
except Exception as ex:      # the road resource or numpy missing: say so, do not pass silently
    result('drivable', False, error=repr(ex))

R['tris'] = sum(sum(len(f.verts) - 2 for f in bm.faces) for bm in BMS.values())
os.makedirs(os.path.dirname(REPORT), exist_ok=True)
with open(REPORT, 'w') as f:
    json.dump(R, f, indent=1)
print('CHECK', OID, 'PASS' if R['pass'] else 'FAIL', ' '.join('%s=%s' % (k, 'ok' if v['ok'] else 'FAIL') for k, v in R['tests'].items()))
sys.stdout.flush()
os._exit(0 if R['pass'] else 1)
