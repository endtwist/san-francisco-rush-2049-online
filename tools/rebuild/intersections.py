"""tools/rebuild/intersections.py -- the scene's intersection and floating check (phase 1g), run in Blender on a phase folder's
remaster.blend:

  blender --background OUT/remaster.blend --python tools/rebuild/intersections.py -- OUT/structures.json OUT/intersections.tsv

Two checks over every rebuilt structure and prop (objects with facade_kind; game objects, which the game draws, are not rebuilt and
not checked):

  overlap   two structures pass through each other: a triangle of one crosses a triangle of the other with a vertex more than
            PEN metres on each side of the other's plane (walls that only meet at a corner or along a party line do not count)
  floating  a loose part of a structure that nothing holds up: the parts touching the ground (the venue's road, pavement, plaza and
            terrain pieces, the stand-in ground, kerbs, and the rebuilt ground props: plaza, bank, hedge, verges), or a part of
            another structure, are held; a part touching a held part of its own structure is held; whatever is left is floating

Writes one row per finding (kind, structure, other, count, where) and prints the totals: OVERLAP_PAIRS, OVERLAP_TRIS, FLOATING_PARTS

(phase 1h) importable: the build (oneframe.py) calls floating_parts() after the lot clip to delete the clip's leftover pieces, and
overlap_pairs() for what is left.
"""
import bpy
import json
import sys
from collections import defaultdict
from mathutils import Vector
from mathutils.bvhtree import BVHTree

PEN = 0.10      # m each side of the other's plane
TOUCH = 0.06    # m: parts this close are in contact
TOUCH_FINE = 0.02   # m: (phase 1h lane 4) the all-vertex contact test's tolerance
GROUND_GAP = 0.35   # m: a part's lowest point this close to the ground stands on it
NEAR_GROUND = 12.0  # m
FAR_GROUND = 50.0   # m: (phase 1h lane 4) with no ground within NEAR_GROUND, the lowest ground level within this
BURIED = 4.0        # m: a part whose lowest point is under the ground by up to this, and that comes up through it, stands
# (phase 1h lane 4) designed contact joins: one structure built into another on purpose, as the original's pieces meet -- reported as
# 'join' rows with the reason, not counted as overlaps. Each entry names what is built into what.
DESIGNED_JOINS = {
    frozenset(('B052', 'B055')): 'the guideway girder 59d7_s121 seated into the 5db7_s091 gantry beam',
    frozenset(('B052', 'B128')): 'the guideway girder 59d7_s121 seated on the bcdf_s026 gantry leg head',
    frozenset(('B055', 'B128')): 'the 5db7_s091 gantry beam framed into the bcdf_s026 leg',
    frozenset(('B053', 'B130')): 'the guideway girder 59d7_s122 seated on the bcdf_s028 gantry leg head',
    frozenset(('B053', 'B057')): 'the guideway girder 59d7_s122 seated into the 5db7_s093 gantry beam',
    frozenset(('B057', 'B130')): 'the 5db7_s093 gantry beam framed into the bcdf_s028 leg',
}
# (phase 1h) the rebuilt pieces that are ground themselves: what stands on them stands
GROUND_KINDS = ('prop_ground', 'prop_bank', 'prop_hedge', 'prop_verge', 'prop_flowers')


def sid_map(structs_path):
    sj = json.load(open(structs_path))['buildings']
    return {p: s['id'] for s in sj for p in s['pieces']}


def sid(ob, sid_of):
    r = ob.get('replaces', '')
    if r in sid_of:
        return sid_of[r]
    for p in (ob.get('replaces_all') or '').split(','):
        if p in sid_of:
            return sid_of[p]
    return 'P:' + (r or ob.name)


def world_mesh(o, dg=None):
    if dg is None:
        dg = bpy.context.evaluated_depsgraph_get()
    oe = o.evaluated_get(dg)
    me = oe.to_mesh()
    mw = o.matrix_world
    vs = [mw @ v.co for v in me.vertices]
    fs = [tuple(p.vertices) for p in me.polygons]
    oe.to_mesh_clear()
    return vs, fs


def built_objects():
    return [o for o in bpy.data.objects if o.type == 'MESH' and o.get('facade_kind') and not o.get('game_object')
            and o.data and len(o.data.polygons)]


def ground_tree(built, skip, dg=None):
    """the ground: the venue's own pieces that are not buildings, props or game objects (road, pavement, plaza, terrain, kerbs), the
    stand-in ground, v2's road, pavement and kerb meshes, and the rebuilt ground props (GROUND_KINDS)"""
    facade_src = {o.get('replaces') for o in built} | {p for o in built for p in (o.get('replaces_all') or '').split(',') if p}
    gv, gf = [], []

    def add(o):
        vs, fs = world_mesh(o, dg)
        b = len(gv)
        gv.extend(vs)
        gf.extend(tuple(b + i for i in f) for f in fs)
    for o in bpy.data.objects:
        if o.type != 'MESH' or not o.data or o.get('game_object'):
            continue
        if o.get('facade_kind'):
            if str(o['facade_kind']).startswith(GROUND_KINDS):
                add(o)
            continue
        if o.name in skip or o.name in facade_src or o.name.startswith('tree') or 'lamp' in o.name.lower():
            continue
        if o.name.startswith('n64_') or 'ground' in o.name or 'standin' in o.name or 'road' in o.name or 'kerb' in o.name \
                or 'sidewalk' in o.name or 'pave' in o.name or 'grass' in o.name:
            add(o)
    return (BVHTree.FromPolygons(gv, gf) if gf else None), len(gf)


def boxes(meshes):
    box = {}
    for n, (vs, fs) in meshes.items():
        lo = Vector((min(v.x for v in vs), min(v.y for v in vs), min(v.z for v in vs)))
        hi = Vector((max(v.x for v in vs), max(v.y for v in vs), max(v.z for v in vs)))
        box[n] = (lo, hi)
    return box


def overlap_pairs(meshes, sidn, bvh=None, box=None, tris=False):
    """{(sid a, sid b): [triangles, (where, obj a, obj b), {obj: set(face index)} if tris]}"""
    bvh = bvh or {n: BVHTree.FromPolygons(vs, fs) for n, (vs, fs) in meshes.items()}
    box = box or boxes(meshes)
    names = sorted(meshes)
    pairs = defaultdict(lambda: [0, None, defaultdict(set)])
    for i, a in enumerate(names):
        la, ha = box[a]
        for b in names[i + 1:]:
            if sidn[a] == sidn[b]:
                continue
            lb, hb = box[b]
            if any(la[k] > hb[k] + 0.01 or lb[k] > ha[k] + 0.01 for k in range(3)):
                continue
            va, fa = meshes[a]
            vb, fb = meshes[b]
            n = 0
            where = None
            key = tuple(sorted((sidn[a], sidn[b])))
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
                    if tris:
                        pairs[key][2][a].add(ia)
                        pairs[key][2][b].add(ib)
                    if where is None:
                        where = sum(ta, Vector()) / len(ta)
            if n:
                pairs[key][0] += n
                if pairs[key][1] is None:
                    pairs[key][1] = (where, a, b)
    return pairs


def _area(vs, f):
    a = 0.0
    for k in range(1, len(f) - 1):
        a += ((vs[f[k]] - vs[f[0]]).cross(vs[f[k + 1]] - vs[f[0]])).length / 2
    return a


def floating_parts(meshes, sidn, ground, bvh=None, box=None, min_area=0.05):
    """{object name: [(face indices, area, centre, lowest z)]} -- each object's loose parts nothing holds up (over min_area)"""
    bvh = bvh or {n: BVHTree.FromPolygons(vs, fs) for n, (vs, fs) in meshes.items()}
    box = box or boxes(meshes)
    out = {}
    for n_, (vs, fs) in meshes.items():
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
        others = [bvh[m] for m in meshes if m != n_ and sidn[m] != sidn[n_]
                  and not any(box[m][0][k] > box[n_][1][k] + 1 or box[n_][0][k] > box[m][1][k] + 1 for k in range(3))]
        pverts = []
        for r in plist:
            vi = sorted({k for fi in parts[r] for k in fs[fi]})
            step = max(1, len(vi) // 160)
            # (phase 1h lane 4: the part's lowest vertex always among the sample -- B138's carried walls' feet were stepped over)
            pverts.append([vs[k] for k in vi[::step]] + [vs[min(vi, key=lambda k: vs[k].z)]])
        def near_z_ok(low, pv):
            near_z = [co.z for (co, nr, fi, d) in ground.find_nearest_range(low, NEAR_GROUND) if abs(nr.z) > 0.5]
            return bool(near_z) and max(near_z) - BURIED <= low.z <= max(near_z) + GROUND_GAP and max(v.z for v in pv) > max(near_z)
        def lowest_ok(low, pv):
            # (phase 1h lane 4, the coordinator's ruling: with no ground anywhere under it, a part whose foot is
            # at the lowest ground level within FAR_GROUND (or under it by no more than BURIED), and that rises above it, stands --
            # the level its walls are carried down to)
            far = [co.z for (co, nr, fi, d) in ground.find_nearest_range(low, FAR_GROUND) if abs(nr.z) > 0.5]
            return bool(far) and min(far) - BURIED <= low.z <= min(far) + GROUND_GAP and max(v.z for v in pv) > min(far)
        for i, pv in enumerate(pverts):
            low = min(pv, key=lambda v: v.z)
            if ground:
                h = ground.ray_cast(low + Vector((0, 0, 0.05)), Vector((0, 0, -1)), GROUND_GAP + 0.05)
                if h[0] is not None or ground.find_nearest(low, GROUND_GAP)[0] is not None:
                    held[i] = True
                    continue
                # (phase 1h: a foot set into the ground, or standing where the original draws no ground under it (behind the
                # street, out of the game's sight) -- its lowest point at or under the ground's level beside it (the highest ground
                # within NEAR_GROUND, by no more than BURIED) -- stands)
                up_ = ground.ray_cast(low - Vector((0, 0, 0.01)), Vector((0, 0, 1)), BURIED)
                if up_[0] is not None and max(v.z for v in pv) > up_[0].z:
                    held[i] = True
                    continue
                if ground.ray_cast(low + Vector((0, 0, 0.05)), Vector((0, 0, -1)), 200.0)[0] is not None:
                    pass   # (ground under it, out of reach: it floats over it)
                elif near_z_ok(low, pv):
                    held[i] = True
                    continue
                elif lowest_ok(low, pv):
                    held[i] = True
                    continue
            for ob_ in others:
                if any(ob_.find_nearest(v, TOUCH)[0] is not None for v in pv[::4]):
                    held[i] = True
                    break
            if not held[i] and others:
                # (phase 1h lane 4: every vertex of the part, not a sample of them, against the others at TOUCH_FINE -- a contact at one
                # corner (B102's party wall on B069, 0.0 m) was missed by the sample)
                full = [vs[k] for k in sorted({k for fi in parts[plist[i]] for k in fs[fi]})]
                if any(ob_.find_nearest(v, TOUCH_FINE)[0] is not None for ob_ in others for v in full):
                    held[i] = True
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
        res = []
        for i in range(len(plist)):
            if held[i]:
                continue
            fl = parts[plist[i]]
            a = sum(_area(vs, fs[fi]) for fi in fl)
            if a > min_area:
                res.append((fl, a, sum(pverts[i], Vector()) / len(pverts[i]), min(v.z for v in pverts[i])))
        if res:
            out[n_] = res
    return out


def scene_meshes(structs_path, built=None):
    sid_of = sid_map(structs_path)
    built = built if built is not None else built_objects()
    dg = bpy.context.evaluated_depsgraph_get()
    meshes = {}
    for o in built:
        vs, fs = world_mesh(o, dg)
        if fs:
            meshes[o.name] = (vs, fs)
    obj = {o.name: o for o in built}
    sidn = {n: sid(obj[n], sid_of) for n in meshes}
    ground, ng = ground_tree(built, meshes, dg)
    return meshes, sidn, ground, ng


def main(structs_path, outp):
    meshes, sidn, ground, ng = scene_meshes(structs_path)
    print('GROUND triangles', ng)
    bvh = {n: BVHTree.FromPolygons(vs, fs) for n, (vs, fs) in meshes.items()}
    box = boxes(meshes)
    rows = []
    pairs = overlap_pairs(meshes, sidn, bvh, box)
    joins = {k: v for k, v in pairs.items() if frozenset(k) in DESIGNED_JOINS}
    pairs = {k: v for k, v in pairs.items() if frozenset(k) not in DESIGNED_JOINS}
    for (s1, s2), (n, (w, a, b), _) in sorted(pairs.items()):
        rows.append(('overlap', s1, s2, n, '%.1f,%.1f,%.1f' % tuple(w), a, b))
    for (s1, s2), (n, (w, a, b), _) in sorted(joins.items()):
        rows.append(('join', s1, s2, n, '%.1f,%.1f,%.1f' % tuple(w), a, b + '  (' + DESIGNED_JOINS[frozenset((s1, s2))] + ')'))
    fp = floating_parts(meshes, sidn, ground, bvh, box)
    nfloat = 0
    for n_, res in sorted(fp.items()):
        nfloat += len(res)
        rows.append(('floating', sidn[n_], n_, len(res), '%.1f,%.1f,%.1f' % tuple(res[0][2]), '%.2f m2' % sum(r[1] for r in res), ''))
    with open(outp, 'w') as f:
        f.write('kind\tstructure\tother\tcount\twhere\ta\tb\n')
        for r in rows:
            f.write('\t'.join(str(x) for x in r) + '\n')
    print('DESIGNED_JOINS', len(joins), 'JOIN_TRIS', sum(v[0] for v in joins.values()))
    print('OVERLAP_PAIRS', len(pairs), 'OVERLAP_TRIS', sum(v[0] for v in pairs.values()), 'FLOATING_PARTS', nfloat,
          'FLOATING_STRUCTS', len({r[1] for r in rows if r[0] == 'floating'}))
    return len(pairs), nfloat, fp


if __name__ == '__main__':
    argv = sys.argv[sys.argv.index('--') + 1:]
    main(argv[0], argv[1])
