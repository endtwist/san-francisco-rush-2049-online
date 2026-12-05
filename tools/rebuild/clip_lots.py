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
                            and in_prism(c):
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
