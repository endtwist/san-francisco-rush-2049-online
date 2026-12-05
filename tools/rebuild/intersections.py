"""tools/rebuild/intersections.py -- the scene's intersection and floating check (phase 1g), run in Blender on a phase folder's
remaster.blend:

  blender --background OUT/remaster.blend --python tools/rebuild/intersections.py -- OUT/structures.json OUT/intersections.tsv

Two checks over every rebuilt structure and prop (objects with facade_kind; game objects, which the game draws, are not rebuilt and
not checked):

  overlap   two structures pass through each other: a triangle of one crosses a triangle of the other with a vertex more than
            PEN metres on each side of the other's plane (walls that only meet at a corner or along a party line do not count)
  floating  a loose part of a structure that nothing holds up: the parts touching the ground (the venue's road, pavement, plaza and
            terrain pieces, the stand-in ground, kerbs), or a part of another structure, are held; a part touching a held part of
            its own structure is held; whatever is left is floating

Writes one row per finding (kind, structure, other, count, where) and prints the totals: OVERLAP_PAIRS, OVERLAP_TRIS, FLOATING_PARTS
"""
import bpy
import bmesh
import json
import sys
from collections import defaultdict
from mathutils import Vector
from mathutils.bvhtree import BVHTree

argv = sys.argv[sys.argv.index('--') + 1:]
STRUCTS, OUTP = argv[0], argv[1]
PEN = 0.10      # m each side of the other's plane
TOUCH = 0.06    # m: parts this close are in contact
GROUND_GAP = 0.35   # m: a part's lowest point this close to the ground stands on it

sj = json.load(open(STRUCTS))['buildings']
sid_of = {}
for s in sj:
    for p in s['pieces']:
        sid_of[p] = s['id']


def sid(ob):
    r = ob.get('replaces', '')
    if r in sid_of:
        return sid_of[r]
    for p in (ob.get('replaces_all') or '').split(','):
        if p in sid_of:
            return sid_of[p]
    return 'P:' + (r or ob.name)


built = [o for o in bpy.data.objects if o.type == 'MESH' and o.get('facade_kind') and not o.get('game_object')
         and o.data and len(o.data.polygons)]
# (the context the drive sees: field 1429's scene and the stretch; the stand-ins and the original's hidden pieces are not judged)
dg = bpy.context.evaluated_depsgraph_get()


def world_mesh(o):
    oe = o.evaluated_get(dg)
    me = oe.to_mesh()
    mw = o.matrix_world
    vs = [mw @ v.co for v in me.vertices]
    fs = [tuple(p.vertices) for p in me.polygons]
    oe.to_mesh_clear()
    return vs, fs


meshes = {}
for o in built:
    vs, fs = world_mesh(o)
    if fs:
        meshes[o.name] = (vs, fs)

# ground: the venue's own pieces that are not buildings, props or game objects (road, pavement, plaza, terrain, kerbs), the stand-in
# ground and v2's road, pavement and kerb meshes
facade_src = {o.get('replaces') for o in built} | {p for o in built for p in (o.get('replaces_all') or '').split(',') if p}
gv, gf = [], []
for o in bpy.data.objects:
    if o.type != 'MESH' or o.name in meshes or o.get('game_object') or not o.data:
        continue
    if o.name in facade_src or o.name.startswith('tree') or 'lamp' in o.name.lower() or o.get('facade_kind'):
        continue
    if o.name.startswith('n64_') or 'ground' in o.name or 'standin' in o.name or 'road' in o.name or 'kerb' in o.name \
            or 'sidewalk' in o.name or 'pave' in o.name or 'grass' in o.name:
        vs, fs = world_mesh(o)
        b = len(gv)
        gv += vs
        gf += [tuple(b + i for i in f) for f in fs]
ground = BVHTree.FromPolygons(gv, gf) if gf else None
print('GROUND triangles', len(gf))

bvh = {n: BVHTree.FromPolygons(vs, fs) for n, (vs, fs) in meshes.items()}
box = {}
for n, (vs, fs) in meshes.items():
    lo = Vector((min(v.x for v in vs), min(v.y for v in vs), min(v.z for v in vs)))
    hi = Vector((max(v.x for v in vs), max(v.y for v in vs), max(v.z for v in vs)))
    box[n] = (lo, hi)
obj = {o.name: o for o in built}
rows = []

# ---- overlap
names = sorted(meshes)
pairs = defaultdict(lambda: [0, None])
for i, a in enumerate(names):
    la, ha = box[a]
    for b in names[i + 1:]:
        if sid(obj[a]) == sid(obj[b]):
            continue
        lb, hb = box[b]
        if any(la[k] > hb[k] + 0.01 or lb[k] > ha[k] + 0.01 for k in range(3)):
            continue
        va, fa = meshes[a]
        vb, fb = meshes[b]
        n = 0
        where = None
        for ia, ib in bvh[a].overlap(bvh[b]):
            ta = [va[k] for k in fa[ia]]
            tb = [vb[k] for k in fb[ib]]
            deep = False
            for (p, q) in ((ta, tb), (tb, ta)):
                nq = (q[1] - q[0]).cross(q[2] - q[0])
                if nq.length < 1e-9:
                    continue
                nq.normalize()
                d = [(v - q[0]).dot(nq) for v in p]
                if max(d) > PEN and min(d) < -PEN:
                    deep = True
                    break
            if deep:
                n += 1
                if where is None:
                    where = sum(ta, Vector()) / len(ta)
        if n:
            key = tuple(sorted((sid(obj[a]), sid(obj[b]))))
            pairs[key][0] += n
            if pairs[key][1] is None:
                pairs[key][1] = (where, a, b)
for (s1, s2), (n, (w, a, b)) in sorted(pairs.items()):
    rows.append(('overlap', s1, s2, n, '%.1f,%.1f,%.1f' % tuple(w), a, b))

# ---- floating: loose parts and what holds them
nfloat = 0
for n_, (vs, fs) in meshes.items():
    # loose parts by shared vertices
    par = list(range(len(vs)))

    def find(x):
        while par[x] != x:
            par[x] = par[par[x]]
            x = par[x]
        return x
    # (vertices at one place are one: the builder's parts are often separate quads that share corners)
    key = {}
    for i, v in enumerate(vs):
        k = (round(v.x * 50), round(v.y * 50), round(v.z * 50))
        if k in key:
            par[find(i)] = find(key[k])
        else:
            key[k] = i
    for f in fs:
        r = find(f[0])
        for k in f[1:]:
            par[find(k)] = r
    part_of_face = [find(f[0]) for f in fs]
    parts = defaultdict(list)
    for fi, r in enumerate(part_of_face):
        parts[r].append(fi)
    plist = list(parts)
    pidx = {r: i for i, r in enumerate(plist)}
    held = [False] * len(plist)
    others = [bvh[m] for m in meshes if m != n_ and sid(obj[m]) != sid(obj[n_])
              and not any(box[m][0][k] > box[n_][1][k] + 1 or box[n_][0][k] > box[m][1][k] + 1 for k in range(3))]
    pverts = []
    for r in plist:
        vi = sorted({k for fi in parts[r] for k in fs[fi]})
        step = max(1, len(vi) // 160)
        pverts.append([vs[k] for k in vi[::step]])
    for i, pv in enumerate(pverts):
        low = min(pv, key=lambda v: v.z)
        if ground:
            h = ground.ray_cast(low + Vector((0, 0, 0.05)), Vector((0, 0, -1)), GROUND_GAP + 0.05)
            if h[0] is not None or ground.find_nearest(low, GROUND_GAP)[0] is not None:
                held[i] = True
                continue
        for ob_ in others:
            if any(ob_.find_nearest(v, TOUCH)[0] is not None for v in pv[::4]):
                held[i] = True
                break
    # (contact inside the structure: a held part holds what touches it)
    own = bvh[n_]
    touch = [set() for _ in plist]
    for i, pv in enumerate(pverts):
        for v in pv:
            for (co, nr, fi, d) in own.find_nearest_range(v, TOUCH):
                j = pidx[part_of_face[fi]]
                if j != i:
                    touch[i].add(j)
                    touch[j].add(i)
    stack = [i for i in range(len(plist)) if held[i]]
    while stack:
        i = stack.pop()
        for j in touch[i]:
            if not held[j]:
                held[j] = True
                stack.append(j)
    fl = [i for i in range(len(plist)) if not held[i]]
    if fl:
        area = lambda i: sum((lambda t: ((t[1] - t[0]).cross(t[2] - t[0])).length / 2)([vs[k] for k in fs[fi][:3]]) for fi in parts[plist[i]])
        big = [i for i in fl if area(i) > 0.05]
        if big:
            nfloat += len(big)
            c = sum(pverts[big[0]], Vector()) / len(pverts[big[0]])
            rows.append(('floating', sid(obj[n_]), n_, len(big), '%.1f,%.1f,%.1f' % tuple(c), '%.2f m2' % sum(area(i) for i in big), ''))

with open(OUTP, 'w') as f:
    f.write('kind\tstructure\tother\tcount\twhere\ta\tb\n')
    for r in rows:
        f.write('\t'.join(str(x) for x in r) + '\n')
print('OVERLAP_PAIRS', len(pairs), 'OVERLAP_TRIS', sum(v[0] for v in pairs.values()), 'FLOATING_PARTS', nfloat,
      'FLOATING_STRUCTS', len({r[1] for r in rows if r[0] == 'floating'}))
