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
