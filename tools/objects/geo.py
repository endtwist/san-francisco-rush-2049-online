"""Closed-shell geometry for the hand-built objects (Blender bmesh). Every helper adds one closed, outward-facing shell.

A Parts set collects shells per part (one Blender object each, with a 'role' property check.py reads):
  wall    the main mass (the building's closed volume, openings cut as pockets)
  trim    cornices, belts, sills, lintels, plinths       feature: must touch something
  bay     projecting bays (unioned into the mass before the cut)
  frame / glass / sash / blind / curtain / steel ...     features
Lights are added separately (light objects, checked to be in open air)."""
import math

import bmesh
import bpy
from mathutils import Vector


class Parts:
    def __init__(self, oid, coll):
        self.oid = oid
        self.coll = coll
        self.bms = {}       # part name -> (bmesh, role, [material names])

    def bm(self, name, role):
        if name not in self.bms:
            self.bms[name] = (bmesh.new(), role, [])
        return self.bms[name][0]

    def mat_index(self, name, mat):
        mats = self.bms[name][2]
        if mat not in mats:
            mats.append(mat)
        return mats.index(mat)

    def finish(self, materials):
        objs = {}
        for name, (bm, role, mats) in self.bms.items():
            me = bpy.data.meshes.new('%s_%s' % (self.oid, name))
            bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
            bm.normal_update()
            bm.to_mesh(me)
            bm.free()
            for m in mats:
                me.materials.append(materials[m])
            o = bpy.data.objects.new('%s_%s' % (self.oid, name), me)
            o['role'] = role
            self.coll.objects.link(o)
            objs[name] = o
        return objs


def hring(P, part, mat, x0, x1, y0, y1, w, z0, z1):
    """a horizontal rectangular annulus (parapet, coping): outer x0..x1 x y0..y1, member width w, from z0 to z1"""
    bm = P.bm(*part)
    mi = P.mat_index(part[0], mat)
    O = [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]
    I = [(x0 + w, y0 + w), (x1 - w, y0 + w), (x1 - w, y1 - w), (x0 + w, y1 - w)]
    V = {}
    for zi, z in enumerate((z0, z1)):
        for k in range(4):
            V['o', zi, k] = bm.verts.new((O[k][0], O[k][1], z))
            V['i', zi, k] = bm.verts.new((I[k][0], I[k][1], z))
    for k in range(4):
        j = (k + 1) % 4
        _face(bm, [V['o', 1, k], V['o', 1, j], V['i', 1, j], V['i', 1, k]], mi)
        _face(bm, [V['o', 0, j], V['o', 0, k], V['i', 0, k], V['i', 0, j]], mi)
        _face(bm, [V['o', 0, k], V['o', 0, j], V['o', 1, j], V['o', 1, k]], mi)
        _face(bm, [V['i', 0, j], V['i', 0, k], V['i', 1, k], V['i', 1, j]], mi)


def _face(bm, vs, mi):
    f = bm.faces.new(vs)
    f.material_index = mi
    return f


def prism(P, part, mat, poly, z0, z1, top_mat=None, bot_mat=None):
    """a vertical prism over a CCW (seen from above) polygon [(x, y)] from z0 to z1"""
    bm = P.bm(*part)
    mi = P.mat_index(part[0], mat)
    if _area(poly) < 0:
        poly = poly[::-1]
    lo = [bm.verts.new((x, y, z0)) for x, y in poly]
    hi = [bm.verts.new((x, y, z1)) for x, y in poly]
    n = len(poly)
    _face(bm, lo[::-1], P.mat_index(part[0], bot_mat or mat))
    _face(bm, hi, P.mat_index(part[0], top_mat or mat))
    for i in range(n):
        j = (i + 1) % n
        _face(bm, [lo[i], lo[j], hi[j], hi[i]], mi)


def frustum(P, part, mat, poly0, z0, poly1, z1):
    """a closed solid between two polygons with matching vertex order (poly0 at z0, poly1 at z1)"""
    bm = P.bm(*part)
    mi = P.mat_index(part[0], mat)
    if _area(poly0) < 0:
        poly0, poly1 = poly0[::-1], poly1[::-1]
    lo = [bm.verts.new((x, y, z0)) for x, y in poly0]
    hi = [bm.verts.new((x, y, z1)) for x, y in poly1]
    n = len(lo)
    _face(bm, lo[::-1], mi)
    _face(bm, hi, mi)
    for i in range(n):
        j = (i + 1) % n
        _face(bm, [lo[i], lo[j], hi[j], hi[i]], mi)


def _area(poly):
    return 0.5 * sum(poly[i][0] * poly[(i + 1) % len(poly)][1] - poly[(i + 1) % len(poly)][0] * poly[i][1] for i in range(len(poly)))


def obox(P, part, mat, c, t, n, w, h, d):
    """an oriented box: centre c, horizontal tangent t (width w), outward normal n (depth d), height h along +Z"""
    c, t, n = Vector(c), Vector(t).normalized(), Vector(n).normalized()
    z = Vector((0, 0, 1))
    bm = P.bm(*part)
    mi = P.mat_index(part[0], mat)
    vs = {}
    for i in (0, 1):
        for j in (0, 1):
            for k in (0, 1):
                vs[i, j, k] = bm.verts.new(c + t * (w * (i - .5)) + n * (d * (j - .5)) + z * (h * (k - .5)))
    # right-handed (t, n, z)? t x n = z for a CCW footprint
    flip = t.cross(n).dot(z) < 0
    quads = [((0, 0, 0), (0, 1, 0), (1, 1, 0), (1, 0, 0)),   # bottom
             ((0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)),   # top
             ((0, 0, 0), (1, 0, 0), (1, 0, 1), (0, 0, 1)),   # -n
             ((0, 1, 0), (0, 1, 1), (1, 1, 1), (1, 1, 0)),   # +n
             ((0, 0, 0), (0, 0, 1), (0, 1, 1), (0, 1, 0)),   # -t
             ((1, 0, 0), (1, 1, 0), (1, 1, 1), (1, 0, 1))]   # +t
    for q in quads:
        v = [vs[k] for k in q]
        _face(bm, v[::-1] if flip else v, mi)


def wall_box(P, part, mat, F, u0, u1, z0, z1, o0, o1):
    """a box on a facade frame F: u along the face, z up, o outward from the wall plane (o0 < o1)"""
    c = F.at((u0 + u1) / 2, (o0 + o1) / 2, (z0 + z1) / 2)
    obox(P, part, mat, c, F.t, F.n, u1 - u0, z1 - z0, o1 - o0)


def ring(P, part, mat, F, u0, u1, z0, z1, fw, o0, o1):
    """a rectangular frame (closed annulus prism) on facade frame F: outer u0..u1 x z0..z1, member width fw, depth o0..o1"""
    bm = P.bm(*part)
    mi = P.mat_index(part[0], mat)
    outer = [(u0, z0), (u1, z0), (u1, z1), (u0, z1)]
    inner = [(u0 + fw, z0 + fw), (u1 - fw, z0 + fw), (u1 - fw, z1 - fw), (u0 + fw, z1 - fw)]
    V = {}
    for oi, o in enumerate((o0, o1)):
        for k, (u, z) in enumerate(outer):
            V['o', oi, k] = bm.verts.new(F.at(u, o, z))
        for k, (u, z) in enumerate(inner):
            V['i', oi, k] = bm.verts.new(F.at(u, o, z))
    flip = F.flip
    def q(a, b, c, d):
        v = [a, b, c, d]
        _face(bm, v[::-1] if flip else v, mi)
    for k in range(4):
        j = (k + 1) % 4
        # front face (o1, outward) ring segment
        q(V['o', 1, k], V['o', 1, j], V['i', 1, j], V['i', 1, k])
        # back face (o0)
        q(V['o', 0, j], V['o', 0, k], V['i', 0, k], V['i', 0, j])
        # outer side
        q(V['o', 0, k], V['o', 0, j], V['o', 1, j], V['o', 1, k])
        # inner side (faces the hole)
        q(V['i', 0, j], V['i', 0, k], V['i', 1, k], V['i', 1, j])


def sweep(P, part, mat, prof, path, cap_mats=None, edge_mats=None):
    """extrude a closed profile [(o, z)] (o outward from the path's left-hand wall side) along a polyline path [(x, y)] on the
    ground plane, mitred at the joints; o > 0 is to the LEFT of travel (walk with the building on your right). Both ends capped.
    edge_mats: {k: material} for the faces swept from profile edge k (prof[k] -> prof[k + 1]); the others take mat"""
    bm = P.bm(*part)
    mi = P.mat_index(part[0], mat)
    n = len(prof)
    emi = [P.mat_index(part[0], (edge_mats or {}).get(k, mat)) for k in range(n)]
    if _area(prof) < 0:   # walk the profile CCW in (o, z): reversed, edge k becomes edge n - 2 - k (the closing edge stays)
        prof = prof[::-1]
        emi = [emi[n - 2 - k] for k in range(n - 1)] + [emi[n - 1]]
    pts = [Vector((x, y)) for x, y in path]
    dirs = [(pts[i + 1] - pts[i]).normalized() for i in range(len(pts) - 1)]
    rights = [Vector((-d.y, d.x)) for d in dirs]   # the outward side: left of travel
    rings = []
    for i, p in enumerate(pts):
        if i == 0:
            off = rights[0]
        elif i == len(pts) - 1:
            off = rights[-1]
        else:
            a, b = rights[i - 1], rights[i]
            m = (a + b).normalized()
            off = m / max(m.dot(a), 1e-3)
        rings.append([bm.verts.new((p.x + off.x * o, p.y + off.y * o, z)) for o, z in prof])
    for i in range(len(rings) - 1):
        a, b = rings[i], rings[i + 1]
        for k in range(n):
            j = (k + 1) % n
            _face(bm, [a[k], a[j], b[j], b[k]], emi[k])
    _face(bm, rings[0], mi)
    _face(bm, rings[-1][::-1], mi)


class Facade:
    """a wall plane: origin p0 (u = 0, at the wall plane, z absolute), horizontal tangent t (u increases along t), outward n"""
    def __init__(self, p0, t, n):
        self.p0 = Vector((p0[0], p0[1], 0.0))
        self.t = Vector((t[0], t[1], 0.0)).normalized()
        self.n = Vector((n[0], n[1], 0.0)).normalized()
        self.flip = self.t.cross(self.n).z < 0

    def at(self, u, o, z):
        p = self.p0 + self.t * u + self.n * o
        return Vector((p.x, p.y, z))


def boolean(target, cutter, op):
    m = target.modifiers.new('b', 'BOOLEAN')
    m.operation = op
    m.solver = 'EXACT'
    m.object = cutter
    try:
        m.use_self = True
        m.use_hole_tolerant = False
    except Exception:
        pass
    bpy.context.view_layer.objects.active = target
    dg = bpy.context.evaluated_depsgraph_get()
    oe = target.evaluated_get(dg)
    me = bpy.data.meshes.new_from_object(oe)
    target.modifiers.remove(m)
    old = target.data
    target.data = me
    bpy.data.meshes.remove(old)
