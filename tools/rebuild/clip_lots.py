"""tools/rebuild/clip_lots.py -- (phase 1g) each building owns the space behind its own facades.

The original's pieces are flat: two buildings meet along a line, or one stands behind another's side, and nothing of either passes
through the other. The rebuild gives each face depth -- bays, cornices, rooms behind the windows, sign boxes -- and that depth ran
into the neighbours (the audit's diagonal wedges and slabs, the 558c row through 33e8, houses through the 71fc wall, the guideway
through houses). Here every rebuilt structure or prop is cut at each other building's original faces: what of it lies behind
another building's face (inside that building, within its face's outline and its depth) is removed, the cut made on the face's
plane. A building's depth behind a face is its own extent behind that face, at least MIN_DEPTH (a building the original draws as
one front: the house behind it) and at most MAX_DEPTH.

clip(objs, owners): objs the built objects; owners {built object name: [(source piece object, structure id)]}. Game objects are never
passed here (the game draws them)."""
import bmesh
from mathutils import Vector
from mathutils.bvhtree import BVHTree

MIN_DEPTH = 4.0
MAX_DEPTH = 10.0
FRONT = 1.2   # m: a main facade's own relief zone in front of it (its bays, cornice, sign boxes)
EPS = 0.04


def _faces_of(src):
    """the source piece's vertical triangles in world space: (verts, outward normal); the winding is the outside (the game culls
    back faces)"""
    mw = src.matrix_world
    out = []
    for p in src.data.polygons:
        vs = [mw @ src.data.vertices[i].co for i in p.vertices]
        n = (vs[1] - vs[0]).cross(vs[2] - vs[0])
        if n.length < 1e-6:
            continue
        n.normalize()
        if abs(n.z) > 0.7:
            continue
        out.append((vs, n))
    return out


def _inside_tri(p, tri, n):
    """p (on the triangle's plane) inside the triangle, with a small margin inward"""
    for i in range(3):
        a, b = tri[i], tri[(i + 1) % 3]
        e = b - a
        if e.cross(p - a).dot(n) < -EPS * e.length:
            return False
    return True


def _box(vs):
    return (Vector((min(v.x for v in vs), min(v.y for v in vs), min(v.z for v in vs))),
            Vector((max(v.x for v in vs), max(v.y for v in vs), max(v.z for v in vs))))


def clip(objs, owners, log=print, mains=None, structs=None):
    """mains: {source piece name: [outward normals of its main-facade faces]} (structures.json); structs: the built objects that are
    buildings (cut in the main facades' front zone as well as behind them; props only behind)"""
    # each structure's cutting faces, with its depth behind each
    by_struct = {}
    for ob in objs:
        for src, sid in owners.get(ob.name, []):
            by_struct.setdefault(sid, {})[src.name] = src
    cutters = {}
    for sid, srcs in by_struct.items():
        allv = [s.matrix_world @ v.co for s in srcs.values() for v in s.data.vertices]
        fl = []
        for s in srcs.values():
            for vs, n in _faces_of(s):
                ext = max(0.0, max((vs[0] - v).dot(n) for v in allv))
                main = any(n.dot(Vector(m)) > 0.98 for m in (mains or {}).get(s.name, []))
                fl.append((vs, n, min(MAX_DEPTH, max(MIN_DEPTH, ext)), main))
        cutters[sid] = fl
    total = 0
    for ob in objs:
        mine = {sid for _, sid in owners.get(ob.name, [])}
        if not mine or ob.type != 'MESH':
            continue
        if str(ob.get('facade_kind', '')).startswith('prop_banner') or ob.get('facade_kind') == 'banner':
            # (phase 1h lane 8: a print is the original's flat board where the game draws it, never cut -- the POWER MUSIK fascia's
            # first 11 m (u -0.58..0.52: "POWER") lay behind a neighbour's face here and was cut away, so it read "MUSIK KISUM REWOP")
            continue
        mw = ob.matrix_world
        mi = mw.inverted()
        lo, hi = _box([mw @ v.co for v in ob.data.vertices]) if len(ob.data.vertices) else (None, None)
        if lo is None:
            continue
        bm = bmesh.new()
        bm.from_mesh(ob.data)
        removed = 0
        # (its own walls -- the faces on its own original faces' planes -- are never cut: the original's walls do not pass through
        # one another; only what the rebuild stood out of them or set behind them is)
        own = [(mi @ vs[0], (mi.to_3x3().inverted().transposed() @ n).normalized())
               for src, _ in owners.get(ob.name, []) for vs, n in _faces_of(src)]

        def on_own(c):
            return any(abs((c - p0).dot(nn)) < 0.03 for p0, nn in own)
        for sid, fl in cutters.items():
            if sid in mine:
                continue
            for tri, n, depth, main in fl:
                front = FRONT if (main and structs is not None and ob.name in structs) else -EPS
                tl, th = _box(tri + [v - n * depth for v in tri] + [v + n * max(front, 0) for v in tri])
                if any(tl[k] > hi[k] + 0.01 or lo[k] > th[k] + 0.01 for k in range(3)):
                    continue
                # (in the object's space: the plane and the prism)
                tri_l = [mi @ v for v in tri]
                n_l = (mi.to_3x3().inverted().transposed() @ n).normalized()
                ext = depth * (mi.to_3x3() @ n).length

                def depth_of(p):
                    return -(p - tri_l[0]).dot(n_l)

                fr = front * (mi.to_3x3() @ n).length

                def in_prism(p):
                    d = depth_of(p)
                    if d < -fr or d > ext:
                        return False
                    return _inside_tri(p + n_l * d, tri_l, n_l)
                ll, lh = _box([mi @ v for v in tri + [v - n * depth for v in tri] + [v + n * max(front, 0) for v in tri]])
                cand = [v for v in bm.verts if ll.x - 0.01 <= v.co.x <= lh.x + 0.01 and ll.y - 0.01 <= v.co.y <= lh.y + 0.01
                        and ll.z - 0.01 <= v.co.z <= lh.z + 0.01 and in_prism(v.co)]
                near = list({f for v in cand for f in v.link_faces})
                if not near:
                    continue
                # cut what crosses the face's plane, then remove what lies behind it within the outline
                geom = list({e for f in near for e in f.edges}) + near + list({v for f in near for v in f.verts})
                bmesh.ops.bisect_plane(bm, geom=geom, dist=1e-4, plane_co=tri_l[0] + n_l * max(fr, 0), plane_no=n_l)
                bm.faces.ensure_lookup_table()
                dead = []
                for f in bm.faces:
                    c = f.calc_center_median()
                    if ll.x - 0.01 <= c.x <= lh.x + 0.01 and ll.y - 0.01 <= c.y <= lh.y + 0.01 and ll.z - 0.01 <= c.z <= lh.z + 0.01 \
                            and in_prism(c) and not (abs(f.normal.dot(n_l)) > 0.98 and on_own(c)):
                        dead.append(f)
                if dead:
                    removed += len(dead)
                    bmesh.ops.delete(bm, geom=dead, context='FACES')
        if removed:
            loose = [v for v in bm.verts if not v.link_faces]
            if loose:
                bmesh.ops.delete(bm, geom=loose, context='VERTS')
            bm.to_mesh(ob.data)
            ob.data.update()
            total += removed
        bm.free()
    log('CLIP faces removed behind other buildings\' faces: %d' % total)
    return total


CLEAR = 0.10   # m: nothing rebuilt within this of a drivable surface, above it or in it


def clear_road(objs, road_objs, log=print):
    """(phase 1g, the contact lane's scenery intrusions) the rebuilt structures and props kept off the drivable surfaces: a face of
    theirs whose middle, or any corner, lies within CLEAR above the road (or under its surface, inside it) where a ray straight
    down (or up) meets the road is removed. Only the rebuild's own objects are passed: v2's grass, trees, lamps and fence are
    not touched here (the owner's protected set)."""
    vs, fs = [], []
    for o in road_objs:
        mw = o.matrix_world
        b = len(vs)
        vs += [mw @ v.co for v in o.data.vertices]
        fs += [tuple(b + i for i in p.vertices) for p in o.data.polygons]
    if not fs:
        return 0
    road = BVHTree.FromPolygons(vs, fs)
    rl, rh = _box(vs)
    down, up = Vector((0, 0, -1)), Vector((0, 0, 1))

    def near(p):
        h = road.ray_cast(p + up * 0.001, down, CLEAR)
        if h[0] is not None:
            return True
        h = road.ray_cast(p, up, 0.6)   # (under the road: inside it)
        return h[0] is not None and h[1].z > 0.5
    total = 0
    for ob in objs:
        if ob.type != 'MESH' or not len(ob.data.vertices):
            continue
        mw = ob.matrix_world
        lo, hi = _box([mw @ v.co for v in ob.data.vertices])
        if any(lo[k] > rh[k] + 0.2 or rl[k] > hi[k] + 0.2 for k in range(2)) or lo.z > rh.z + 0.2:
            continue
        bm = bmesh.new()
        bm.from_mesh(ob.data)
        dead = []
        for f in bm.faces:
            c = mw @ f.calc_center_median()
            if c.z > rh.z + 0.2:
                continue
            if near(c) and all(near(mw @ v.co) for v in f.verts):
                dead.append(f)
        if dead:
            bmesh.ops.delete(bm, geom=dead, context='FACES')
            bm.to_mesh(ob.data)
            ob.data.update()
            total += len(dead)
        bm.free()
    log('ROADCLEAR faces removed on or in a drivable surface: %d' % total)
    return total


LEFTOVER_MAX = 60.0   # m2: a loose part this small that nothing holds up is a leftover of the clip (or of a dropped bay), removed


def prune_floating(objs, structs_path, log=print):
    """(phase 1h) the clip's leftovers: each rebuilt object's loose parts nothing holds up (tools/rebuild/intersections.py's
    floating rule: not on the ground, not touching another structure, not touching a held part of its own) up to LEFTOVER_MAX are
    removed. Larger ones are reported (PRUNE_KEPT): a building's whole face that floats is the builder's to fix, not to delete.
    Objects with modifiers are measured on their evaluated mesh and only reported."""
    import intersections as I
    objs = [o for o in objs if o.type == 'MESH' and o.data and len(o.data.polygons) and not o.get('game_object')]
    for rnd in range(3):   # (removing a part can leave another loose: again until none goes)
        meshes, sidn, ground, _ = I.scene_meshes(structs_path, objs)
        fp = I.floating_parts(meshes, sidn, ground, min_area=0.0)
        removed = kept = 0
        for o in objs:
            res = fp.get(o.name)
            if not res:
                continue
            if len(o.modifiers):
                for fl, a, c, z in res:
                    log('PRUNE_KEPT %s %s %.1f m2 at %.1f,%.1f,%.1f (modifiers)' % (sidn[o.name], o.name, a, c.x, c.y, c.z))
                kept += len(res)
                continue
            dead = set()
            total_a = sum(p_.area for p_ in o.data.polygons)
            for fl, a, c, z in res:
                # (never the object itself: a banner, or a part that is most of its object, floats as a whole -- reported for
                # its own fix, not deleted)
                if str(o.get('facade_kind', '')).startswith('prop_banner') or a > 0.5 * total_a:
                    if rnd == 0:
                        log('PRUNE_KEPT %s %s %.1f m2 at %.1f,%.1f,%.1f (the object itself)' % (sidn[o.name], o.name, a, c.x, c.y, c.z))
                        kept += 1
                    continue
                if a <= LEFTOVER_MAX:
                    dead.update(fl)
                elif rnd == 0:
                    log('PRUNE_KEPT %s %s %.1f m2 at %.1f,%.1f,%.1f' % (sidn[o.name], o.name, a, c.x, c.y, c.z))
                    kept += 1
            if dead:
                bm = bmesh.new()
                bm.from_mesh(o.data)
                bm.faces.ensure_lookup_table()
                bmesh.ops.delete(bm, geom=[bm.faces[i] for i in dead if i < len(bm.faces)], context='FACES')
                loose = [v for v in bm.verts if not v.link_faces]
                if loose:
                    bmesh.ops.delete(bm, geom=loose, context='VERTS')
                bm.to_mesh(o.data)
                o.data.update()
                bm.free()
                removed += len(dead)
        log('PRUNE round %d: %d faces of floating leftovers removed; %d larger floating parts kept' % (rnd, removed, kept))
        if not removed:
            break


BURY_MARGIN = 1.0   # m: how far below the lowest ground round it a building's wall still runs (its foot set into the ground; past a slope's dips between the samples)
BURY_REACH = 1.5    # m: how far out from the building's footprint the ground round it is read


def trim_buried(objs, structs_path, log=print):
    """(phase 1h) the wall the original's face carries below the street (8b83's wedges under B000 and B104: a face's corner run 7 m
    down past the pavement, buried in the game, a bare wedge on the sheets and from any open side): each rebuilt structure is cut
    BURY_MARGIN below the lowest ground round its footprint (read BURY_REACH outside its bounds, down from above). A structure with
    no ground round it, or none of it below that level, is left as it is. Objects with modifiers are skipped."""
    import bpy
    import intersections as I
    objs = [o for o in objs if o.type == 'MESH' and o.data and len(o.data.polygons) and not o.get('game_object')
            and not str(o.get('facade_kind', '')).startswith('prop_') and not len(o.modifiers)]
    ground, _ = I.ground_tree(objs, set())
    if ground is None:
        return 0
    n_cut = 0
    before = {}
    for o in objs:
        mw = o.matrix_world
        vs = [mw @ v.co for v in o.data.vertices]
        x0, x1 = min(v.x for v in vs) - BURY_REACH, max(v.x for v in vs) + BURY_REACH
        y0, y1 = min(v.y for v in vs) - BURY_REACH, max(v.y for v in vs) + BURY_REACH
        zmin, zmax = min(v.z for v in vs), max(v.z for v in vs)
        hits = []
        pts = []
        for k in range(9):
            t = k / 8
            pts += [(x0 + (x1 - x0) * t, y0), (x0 + (x1 - x0) * t, y1), (x0, y0 + (y1 - y0) * t), (x1, y0 + (y1 - y0) * t)]
            pts += [(x0 + (x1 - x0) * t, y0 + (y1 - y0) * j / 8) for j in range(1, 8)]   # (and under it: ground it stands over)
        for x, y in pts:
            h = ground.ray_cast(Vector((x, y, zmax + 30)), Vector((0, 0, -1)))
            if h[0] is not None and h[0].z < zmax:
                hits.append(h[0].z)
        if not hits:
            continue
        cut = min(hits) - BURY_MARGIN
        if zmin > cut - 0.2:
            continue
        before[o.name] = o.data.copy()
        mi = mw.inverted()
        co = mi @ Vector((0, 0, cut))
        no = (mi.to_3x3() @ Vector((0, 0, 1))).normalized()
        bm = bmesh.new()
        bm.from_mesh(o.data)
        bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], plane_co=co, plane_no=no, clear_inner=True)
        bm.to_mesh(o.data)
        bm.free()
        o.data.update()
        n_cut += 1
        log('BURIED_TRIM %s: below %.2f (ground %.2f..%.2f round it; its foot was %.2f)' % (o.name, cut, min(hits), max(hits), zmin))
    # (a cut that leaves the structure floating -- the buried wall was what held it, against a neighbour or the ground beside it --
    # is undone: B102's party wall)
    if before:
        meshes, sidn, ground_, _ = I.scene_meshes(structs_path, objs)
        fp = I.floating_parts(meshes, sidn, ground_, min_area=0.05)
        for nm, me0 in before.items():
            o = bpy.data.objects[nm]
            if fp.get(nm):
                me1 = o.data
                o.data = me0
                bpy.data.meshes.remove(me1)
                n_cut -= 1
                log('BURIED_TRIM_UNDONE %s: the cut left it floating' % nm)
            else:
                bpy.data.meshes.remove(me0)
    log('BURIED_TRIMMED', n_cut)
    return n_cut


CARRY_REACH = 12.0     # m: how far below a floating part the surface it is carried down to is looked for
CARRY_FALLBACK = 50.0  # m: with none that close, it goes down to the lowest ground level within this
CARRY_EMBED = 0.05     # m: how far into that surface the carried wall runs
SEAT_REACH = 0.6       # m: a mounted piece (banner, blade sign, panel) this close to a structure is seated on it
SEAT_NEAR = 0.3        # m: any floating part this close to a structure (or a held part of its own) is seated on it


def carry_down(objs, structs_path, log=print):
    """(phase 1h lane 4; the coordinator's ruling on the floating whole objects, no invented plinths) a structure part nothing holds up
    has its own walls carried straight down -- each bottom edge of its upright faces extruded, in that face's own material, its uv
    continued at the face's own texel rate -- to the nearest surface vertically below it (the ground, or a structure it stands over),
    within CARRY_REACH; with none that close, to the lowest ground level within CARRY_FALLBACK. A mounted piece (a banner's board,
    blade sign or panel) within SEAT_REACH of a structure is seated on it instead (moved onto it). What the carried walls take below
    the ground round them is then cut by trim_buried's rule. Objects with modifiers are skipped (reported)."""
    import bpy
    import numpy as np
    import intersections as I
    objs = [o for o in objs if o.type == 'MESH' and o.data and len(o.data.polygons) and not o.get('game_object')]
    carried = []
    done = {}   # (objects whose walls were carried down: their face count before -- a part with carried strips is not carried again)
    for rnd in range(4):   # (one part per object a round, the lowest first: what stood on it may then be held by it)
        meshes, sidn, ground, _ = I.scene_meshes(structs_path, objs)
        fp = I.floating_parts(meshes, sidn, ground, min_area=0.05)
        log('CARRY round %d: %d floating parts in %d objects' % (rnd, sum(len(v) for v in fp.values()), len(fp)))
        if not fp:
            break
        bvh = {n: BVHTree.FromPolygons(vs, fs) for n, (vs, fs) in meshes.items()}
        n_done = len(carried)
        for nm, parts in fp.items():
            o = bpy.data.objects[nm]
            if nm in done:
                parts = [p_ for p_ in parts if max(p_[0]) < done[nm]]
                if not parts:
                    log('CARRY_AGAIN_SKIPPED %s %s: still floating after its walls were carried down' % (sidn[nm], nm))
                    continue
            if len(o.modifiers):
                log('CARRY_SKIPPED %s %s (modifiers)' % (sidn[nm], nm))
                continue
            vs, fs = meshes[nm]
            mi = o.matrix_world.inverted()
            others = [m for m in meshes if sidn[m] != sidn[nm]]
            mounted = str(o.get('facade_kind', '')).startswith('prop_banner') or o.get('facade_kind') == 'banner'
            flo = {fi for fl_, a_, c_, z_ in parts for fi in fl_}   # (the object's floating faces: nothing to stand on)
            held_rest = [f for i, f in enumerate(fs) if i not in flo]
            rest_tree = BVHTree.FromPolygons(vs, held_rest) if held_rest else None
            for fl, area, c, lowz in sorted(parts, key=lambda p_: p_[3])[:1]:
                fset = set(fl)
                pvi = sorted({k for fi in fl for k in fs[fi]})
                # (a part that misses a structure, or a held part of its own object, by a hair (B034's upper block, 0.25 m off its own
                # block and B134), or a mounted piece close to one: seated on it -- moved the shortest way onto it)
                best = None
                reach = SEAT_REACH if mounted else SEAT_NEAR
                cands = [(bvh[m], m) for m in others] + ([(rest_tree, nm)] if rest_tree else [])
                for t, m in cands:
                    for k in pvi:
                        h = t.find_nearest(vs[k], reach)
                        if h[0] is not None and (best is None or h[3] < best[0]):
                            best = (h[3], h[0] - vs[k], m)
                if best is not None:
                    d, mv, m = best
                    mv = mv * ((d - 0.01) / d) if d > 0.01 else mv * 0
                    lm = mi.to_3x3() @ mv
                    for k in pvi:
                        o.data.vertices[k].co += lm
                    o.data.update()
                    log('CARRY_SEATED %s %s %.1f m2 moved %.3f m onto %s %s' % (sidn[nm], nm, area, mv.length, sidn.get(m, sidn[nm]), m))
                    carried.append(o)
                    continue
                # (what lies under it: the ground, the other structures, the rest of its own object)
                trees = [ground] + [bvh[m] for m in others] + ([rest_tree] if rest_tree else [])
                trees = [t for t in trees if t is not None]

                def down(p):
                    hz = None
                    for t in trees:
                        h = t.ray_cast(p - Vector((0, 0, 0.01)), Vector((0, 0, -1)), CARRY_REACH)
                        if h[0] is not None and (hz is None or h[0].z > hz):
                            hz = h[0].z
                    return hz
                own = BVHTree.FromPolygons(vs, [fs[i] for i in fl])
                edges = []   # (face index, a, b): the bottom edges of the part's upright faces, nothing of the part under them
                for fi in fl:
                    f = fs[fi]
                    n_ = (vs[f[1]] - vs[f[0]]).cross(vs[f[2]] - vs[f[0]])
                    if n_.length < 1e-9 or abs(n_.normalized().z) > 0.3:
                        continue
                    zf = min(vs[k].z for k in f)
                    for a, b in zip(f, f[1:] + f[:1]):
                        if vs[a].z > zf + 0.02 or vs[b].z > zf + 0.02 or (vs[a] - vs[b]).length < 0.02:
                            continue
                        mid = (vs[a] + vs[b]) / 2
                        h = own.ray_cast(mid - Vector((0, 0, 0.02)), Vector((0, 0, -1)), 0.5)
                        if h[0] is None:
                            edges.append((fi, a, b))
                if not edges:
                    log('CARRY_NO_EDGES %s %s %.1f m2' % (sidn[nm], nm, area))
                    continue
                tgt = {}
                for fi, a, b in edges:
                    for k in (a, b):
                        if k not in tgt:
                            tgt[k] = down(vs[k])
                hits = [z for z in tgt.values() if z is not None]
                if hits:
                    fall = min(hits)
                    how = 'onto the surface under it (%d of %d corners over one)' % (len(hits), len(tgt))
                else:
                    near = [co.z for (co, nr, fi_, d) in (ground.find_nearest_range(Vector((c.x, c.y, lowz)), CARRY_FALLBACK) if ground else []) if abs(nr.z) > 0.5]
                    if not near:
                        log('CARRY_NO_GROUND %s %s %.1f m2' % (sidn[nm], nm, area))
                        continue
                    fall = min(near)
                    how = 'to the lowest ground within %.0f m' % CARRY_FALLBACK
                me = o.data
                done.setdefault(nm, len(me.polygons))
                bm = bmesh.new()
                bm.from_mesh(me)
                bm.verts.ensure_lookup_table()
                bm.faces.ensure_lookup_table()
                uvb = bm.loops.layers.uv.active
                BV, BF = list(bm.verts), list(bm.faces)
                added = 0
                for fi, a, b in edges:
                    ta = tgt[a] if tgt[a] is not None else fall
                    tb = tgt[b] if tgt[b] is not None else fall
                    ta, tb = ta - CARRY_EMBED, tb - CARRY_EMBED
                    if ta >= vs[a].z - 0.01 and tb >= vs[b].z - 0.01:
                        continue
                    ta, tb = min(ta, vs[a].z), min(tb, vs[b].z)
                    face = BF[fi]
                    # (the face's uv as a plane over (along the edge, height): continued down at its own rate)
                    ex = (vs[b] - vs[a]).normalized()
                    fu = None
                    if uvb is not None:
                        A_ = []
                        U_ = []
                        for lp in face.loops:
                            w = o.matrix_world @ lp.vert.co
                            A_.append(((w - vs[a]).dot(ex), w.z, 1.0))
                            U_.append(tuple(lp[uvb].uv))
                        try:
                            fu = np.linalg.lstsq(np.array(A_), np.array(U_), rcond=None)[0]
                        except Exception:
                            fu = None
                    pa, pb = vs[a], vs[b]
                    qa, qb = Vector((pa.x, pa.y, ta)), Vector((pb.x, pb.y, tb))
                    # (wound as the face is: the new quad faces the way its face does)
                    order = (pb, pa, qa, qb)
                    ia, ib = list(face.verts).index(BV[a]), list(face.verts).index(BV[b])
                    if (ib - ia) % len(face.verts) == 1:
                        order = (pb, pa, qa, qb)
                    else:
                        order = (pa, pb, qb, qa)
                    nv = [bm.verts.new(mi @ p) for p in order]
                    try:
                        nf = bm.faces.new(nv)
                    except ValueError:
                        continue
                    nf.material_index = face.material_index
                    nf.smooth = face.smooth
                    if fu is not None:
                        for lp, p in zip(nf.loops, order):
                            lp[uvb].uv = tuple(np.array(((p - vs[a]).dot(ex), p.z, 1.0)) @ fu)
                    added += 1
                bm.to_mesh(me)
                bm.free()
                me.update()
                log('CARRY_DOWN %s %s %.1f m2 (foot %.2f): %d wall strips %s, down to %.2f..%.2f' % (
                    sidn[nm], nm, area, lowz, added, how, min((t if t is not None else fall) for t in tgt.values()) - CARRY_EMBED,
                    max((t if t is not None else fall) for t in tgt.values()) - CARRY_EMBED))
                carried.append(o)
        if len(carried) == n_done:
            break
    carried = list({o.name: o for o in carried}.values())
    if carried:
        trim_buried([o for o in carried if not str(o.get('facade_kind', '')).startswith('prop_')], structs_path, log=log)
    return len(carried)


RESOLVE_FACE_MAX = 4.0    # m2: a face this large or larger is never cut away (a wall's own quad: a hole, not a trim)
RESOLVE_SIDE_MAX = 15.0   # m2: at most this much of one object cut away at one contact
RESOLVE_SIDE_FRAC = 0.3   # and at most this share of the object


def resolve_overlaps(objs, structs_path, log=print):
    """(phase 1h lane 4) what the lot clip leaves of one structure passing through another (a cornice or bay end through the
    neighbour's corner, the hedge through the brick front, a sign box into a wall): at each overlapping pair (intersections.py's
    rule), the faces of the side that passes through less -- small faces, a small share of its object -- are cut away where they
    cross the other; what of them is left loose behind the other's face is then pruned as a leftover. The designed contact joins
    (intersections.DESIGNED_JOINS) are left as they are. Objects with modifiers are never cut."""
    import bpy
    import intersections as I
    objs = [o for o in objs if o.type == 'MESH' and o.data and len(o.data.polygons) and not o.get('game_object')]
    byname = {o.name: o for o in objs}
    total = 0
    for rnd in range(3):
        meshes, sidn, ground, _ = I.scene_meshes(structs_path, objs)
        pairs = I.overlap_pairs(meshes, sidn, tris=True)
        dead = {}
        left = 0
        for key, (n, wab, fsets) in sorted(pairs.items()):
            if frozenset(key) in I.DESIGNED_JOINS:
                continue
            best = None
            banner_pair = any(str(byname[nm].get('facade_kind', '')).startswith('prop_banner') for nm in fsets if nm in byname)
            for nm, fl in fsets.items():
                o = byname.get(nm)
                if o is None or len(o.modifiers):
                    continue
                if banner_pair and not str(o.get('facade_kind', '')).startswith('prop_banner'):
                    continue   # (a board seated on a building: never the building cut for it)
                vs, fs = meshes[nm]
                ar = [I._area(vs, fs[fi]) for fi in fl]
                tot = sum(I._area(vs, f) for f in fs)
                if max(ar) >= RESOLVE_FACE_MAX or sum(ar) > RESOLVE_SIDE_MAX or sum(ar) > RESOLVE_SIDE_FRAC * tot:
                    continue
                if best is None or sum(ar) < best[0]:
                    best = (sum(ar), nm, fl)
            if best is None:
                left += 1
                if rnd == 0:
                    log('RESOLVE_LEFT %s/%s %d triangles (no side small enough to cut)' % (key[0], key[1], n))
                continue
            dead.setdefault(best[1], set()).update(best[2])
            if rnd == 0:
                log('RESOLVE %s/%s %d triangles: %.1f m2 of %s cut' % (key[0], key[1], n, best[0], best[1]))
        if not dead:
            break
        for nm, fl in dead.items():
            o = byname[nm]
            bm = bmesh.new()
            bm.from_mesh(o.data)
            bm.faces.ensure_lookup_table()
            bmesh.ops.delete(bm, geom=[bm.faces[i] for i in fl if i < len(bm.faces)], context='FACES')
            loose = [v for v in bm.verts if not v.link_faces]
            if loose:
                bmesh.ops.delete(bm, geom=loose, context='VERTS')
            bm.to_mesh(o.data)
            bm.free()
            o.data.update()
            total += len(fl)
        log('RESOLVE round %d: %d faces cut in %d objects; %d pairs left to their own fix' % (rnd, sum(len(v) for v in dead.values()), len(dead), left))
    prune_floating(objs, structs_path, log=log)
    return total
