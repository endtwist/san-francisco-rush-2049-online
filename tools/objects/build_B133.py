"""B133 (c360b1a8164d6808: base.blend's n64_c360b1a8164d6808_001, the export lane's _000), built by hand to
~/Downloads/rush-rebuild-review/phase1h/scene-spec.md from the original's own texture and geometry.

usage: Blender --background --factory-startup --python tools/objects/build_B133.py
writes rebuild-assets/objects/B133/B133.blend (collection B133: the object's parts; collection B133_context: the original
pieces around it, read from base.blend, for check.py -- never exported).

The original (viewer data/glb/B133_old.glb; base.blend): two textured walls, an L with no roof -- the west wall x = 25.45,
y -166.57..-151.33 (15.24 m) and the north wall y = -151.33, x 25.45..46.79 (21.34 m); foot z -37.41, top -14.55 (22.86 m).
Both are drawn with the pack texture C360B1A8164D6808 (32 x 128), sampled MIRRORED in U and V:
  west  U -0.035 (north end) -> 3.969 (south end): 4.0 tiles of 3.81 m
  north U  3.969 (west end)  -> -1.311 (east end): 5.28 tiles of 4.04 m
  both  V  1.004 (foot) -> -2.0 (top): 3 tiles of 7.62 m, the middle one flipped
One tile is half a bay column, two storeys tall. Mirrored in pairs, it gives a bay centred on every odd U and a plain wall
panel centred on every even U:
  columns 17-32  the bay's lights: a narrow side light (17-20), a mullion, the front light (25-32, its mirror the other half)
  columns 14-17  a dark pier either side of the bay (19, 18, 17)
  columns 0-13   the wall between bays, dark maroon (40, 32, 47) -- no window
  rows           grey sill and head bands (64, 63, 57) across bays and wall alike, dark teal bay aprons, and at the top a dentil
                 band (rows 113-127, the cornice)
Window rows (V mirrored): 0.9-2.75, 3.9-5.85, 9.4-11.3, 12.4-14.3, 16.1-18.0, 19.1-21.1 m: six storeys. The texture's lights
(151, 169, 135) are on in the second, third and sixth of them, in every bay; the rest are black.

What is built (record.json has the reasoning and the references): six storeys with the lights at the texture's own window
rows and the storey lines on its bands between them. Bowed bays (a
1.9 m front and two faceted cheeks, 3.24 m at the wall, 0.65 m out) at the texture's bay centres -- three on the north wall
from the ground to the cornice, two on the west wall above the neighbour's roof -- each with a sill and a dentil hood at
every storey, dark piers either side, maroon brick between with the texture's sill and head bands, a 0.75 m dentilled and
modillioned cornice, the texture's dentil band as a belt at 7.5 m, and the lit storeys lit in every bay. The west wall below 15.24 m is the party wall the neighbour B100
(8b83, kept as the original) stands against; its bays start above B100's roof, as the original reads from the road. The back
and east sides are plain lot-line brick; a flat roof inside a coped parapet; one recessed entry in the north wall's ground
storey (spec 2: entries recessed at street level). Nothing the texture does not show: no fire escapes, no shopfront."""
import math
import os
import random
import sys

import bpy
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402
import geo as G  # noqa: E402
import mats as M  # noqa: E402

OID = 'B133'
OUT = os.path.join(C.obj_dir(OID), OID + '.blend')
random.seed(1330)

# ------------------------------------------------------------------ the original's measurements (base.blend)
X0, X1 = 25.45, 46.79        # north wall x extent; the west wall at x = X0
YB, YF = -166.57, -151.33    # west wall y extent; the north wall at y = YF
ZG, ZT = -37.41, -14.55      # foot, top
B100 = dict(x1=25.45, y0=-165.05, y1=-152.86, ztop=-22.17)       # 8b83: stands against the west wall to 15.24 m
L_N, L_W = X1 - X0, YF - YB                                       # 21.34, 15.24

# the windows sit at the texture's own rows, not on an equal-storey grid: the texture (V mirrored, 16.8 rows per metre)
# puts the lights at 0.89-2.80, 3.93-5.89, 9.35-11.31, 12.44-14.35, 16.13-18.04 and 19.17-21.13 m, and the storey lines
# follow its bands between them. Per storey, relative to a reference SF[k] = sill - 0.70:
TEX_SILLS = [0.89, 3.93, 9.35, 12.44, 16.12, 19.17]   # storey 5: 16.13 in the texture; at 16.13 check.py's ray vote misread its sill as buried
SILL0, SILL1 = 0.62, 0.70     # the sill ledge
GZ0, GZ1 = 0.70, 2.65         # the lights (1.95 m, the texture's 1.91-1.96)
HOOD0, HOOD1 = 2.65, 2.95     # the dentil hood
SF = [ZG + s - GZ0 for s in TEX_SILLS]
# the texture's dentil band (rows 113-127, mirrored about 7.62 m: 6.73-8.5 m) -- a dentilled belt round the bays and across
# the wall, its crown at 7.47-7.77 m
F_BELT = ZG + 7.47 - HOOD0
CORN_H, CORN_P = 0.76, 0.75   # cornice: height, projection (spec 0.4-0.8)
Z_CORN0 = ZT - CORN_H
Z_ROOF = ZT - 0.90

# bays (u along the wall, o out of it): bowed -- the wall chord, a cheek facet, a second cheek facet, the front
BAY = dict(a=1.62, b=1.38, pb=0.45, c=0.95, p=0.65)
BAY_EAST = dict(a=1.15, b=0.93, pb=0.45, c=0.55, p=0.65)      # the east end bay: the wall ends 1.26 m past its centre
SKIN = 0.10                   # bay skin
ROOM_BACK = 0.25              # the bay room runs 0.25 m into the wall: 0.65 + 0.25 = 0.9 m deep behind the front light
PIER_GAP, PIER_W, PIER_P = 0.13, 0.45, 0.12

NORTH = G.Facade((X0, YF), (1, 0, 0), (0, 1, 0))       # u = x - X0, 0..21.34
WEST = G.Facade((X0, YF), (0, -1, 0), (-1, 0, 0))      # u = YF - y, 0..15.24

# bay centres: odd texture U.  north U(u) = 3.969 - u * 5.28 / 21.34;  west U(u) = -0.035 + u * 4.004 / 15.24
N_TILE = L_N / 5.28
W_TILE = L_W / 4.004
N_BAYS = [(3.969 - U) * N_TILE for U in (3, 1, -1)]          # 3.92, 12.00, 20.08
W_BAYS = [(U + 0.035) * W_TILE for U in (1, 3)]              # 3.94, 11.55
# the east bay keeps a 0.16 m end pier inside the wall: centre 19.90 (texture 20.08)
N_BAY_SPEC = [(N_BAYS[0], BAY), (N_BAYS[1], BAY), (L_N - 0.16 - PIER_GAP - BAY_EAST['a'], BAY_EAST)]
W_BAY_SPEC = [(W_BAYS[0], BAY), (W_BAYS[1], BAY)]
W_BAY_Z0 = B100['ztop'] - ZG          # 15.24: storeys 5 and 6 only (above B100's roof)
B100_STRIP = YF - B100['y1'] - 0.03   # 1.50: the west wall's exposed strip north of B100 (below its roof)
CHEV_U, CHEV_Z = 43.11 - X0, -31.26  # the chevron hoarding (41711 & co.) meets the north wall here, 6.15 m tall

# lit plan: the texture's lights are on in storeys 2, 3 and 6 (1-based), every bay, both walls
LIT_STOREYS = {2, 3, 6}
TEMPS = [2700, 2800, 2900, 3000]
# the lit rooms' brightness follows the original's: the game's vertex tint darkens the facade toward the top (linear
# (1.0, 0.88, 0.70) at the foot, (0.53, 0.45, 0.25) at the top), and GL's lit storeys measure about half as bright at the sixth
# storey as at the second and third (lum.py, fields 1381 / 1387): GAIN_OF scales the lit rooms per level
TAGS = ['%s_%d' % (g, t) for g in ('lo', 'hi') for t in TEMPS]
GAIN_OF = {'lo': 0.5, 'hi': 0.155}
GLB_GLOW = {'lo': 1.0, 'hi': 0.8}
# the lights' colour: the texture's lit panes (151, 169, 135) under the tint -- linear (0.31, 0.35, 0.17) low on the wall, (0.16,
# 0.18, 0.06) at the top: a warm yellow-green, normalised; the four lamp temperatures vary it a little
LIT_HUE = {'lo': (0.86, 1.0, 0.40), 'hi': (0.86, 1.0, 0.28)}


def lit_hue(lev, t):
    k = M.kelvin(t)
    h = LIT_HUE[lev]
    c = [h[i] * (0.85 + 0.15 * k[i]) for i in range(3)]
    mx = max(c)
    return tuple(v / mx for v in c)
ENTRY_U, ENTRY_W, ENTRY_H, ENTRY_D = 7.96, 1.50, 2.70, 0.90   # north wall, the wall panel at U = 2


def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def glow(mat, rgb):
    """the GLB's glow colour for a lit material (linear, <= 1; export.py uses it as the emissive factor)"""
    g = dict(mat['gltf'].to_dict())
    g['emissive_glb'] = [min(1.0, v) for v in rgb]
    mat['gltf'] = g
    return mat


def materials():
    """colours: the texture's own, under the street's warm vertex tint, raised to real albedos; weathered (brick mottled and
    streaked, paint dirty and chipped)"""
    m = {}
    m['brick'] = M.brick('B133_brick', M.srgb((104, 64, 50)), M.srgb((76, 66, 58)), grime=0.35, var=0.30,
                         mottle=0.15)                                                                  # wall (40, 32, 47)
    m['brick_pier'] = M.brick('B133_brick_pier', M.srgb((46, 38, 32)), M.srgb((56, 50, 44)), grime=0.3, var=0.25,
                              mottle=0.15)                                                             # piers (19, 18, 17)
    m['brick_lot'] = M.brick('B133_brick_lot', M.srgb((92, 60, 50)), M.srgb((72, 64, 58)), grime=0.3, var=0.28,
                             mottle=0.18)
    m['trim'] = M.paint('B133_trim', M.srgb((112, 104, 88)), rough=0.5, grime=0.45, chips=0.08, var=0.15, dirt=0.25,
                        under=M.srgb((64, 64, 62)))                                                   # bands (64, 63, 57)
    m['bay'] = M.paint('B133_baypaint', M.srgb((76, 72, 62)), rough=0.5, grime=0.45, chips=0.06, var=0.15, dirt=0.25,
                       under=M.srgb((60, 62, 60)))                                   # bay frames and rails (57-106 grey)
    m['bay_panel'] = M.paint('B133_baypanel', M.srgb((36, 62, 50)), rough=0.5, grime=0.4, chips=0.05, var=0.15,
                             dirt=0.2, under=M.srgb((70, 70, 66)))                   # the aprons' teal panels (8-16, 36-40, 41)
    m['frame'] = M.paint('B133_frame', M.srgb((70, 66, 56)), rough=0.55, grime=0.3, chips=0.1, var=0.15, dirt=0.2,
                         under=M.srgb((110, 100, 80)))
    m['door'] = M.paint('B133_door', M.srgb((40, 30, 24)), rough=0.45, grime=0.3, var=0.15, dirt=0.2)
    m['glass'] = M.glass('B133_glass', spec_level=0.03, ior=1.08)
    m['roof'] = M.roof('B133_roof')
    m['room_dark'] = M.plain('B133_room_dark', M.srgb((30, 27, 24)), 0.9)
    m['ceil_dark'] = M.plain('B133_ceil_dark', M.srgb((38, 35, 31)), 0.9)
    m['curtain_dark'] = M.curtain('B133_curtain_dark', M.srgb((52, 44, 36)))
    m['blind_dark'] = M.plain('B133_blind_dark', M.srgb((58, 54, 46)), 0.6)
    m['furniture'] = M.plain('B133_furniture', M.srgb((34, 24, 18)), 0.6)
    m['vestibule'] = M.plain('B133_vestibule', M.srgb((70, 62, 54)), 0.85)
    for tag in TAGS:
        lev, t = tag.split('_')[0], int(tag.split('_')[1])
        g = GAIN_OF[lev]
        k = lit_hue(lev, t)
        gl = GLB_GLOW[lev]
        m['room_' + tag] = glow(M.room_wall('B133_room_' + tag, M.srgb((224, 216, 176)), k, 0.09 * g),
                                [v * 0.45 * gl for v in k])
        m['ceil_' + tag] = glow(M.plain('B133_ceil_' + tag, M.srgb((232, 226, 200)), 0.9, emit=k, emit_strength=0.11 * g),
                                [v * 0.65 * gl for v in k])
        m['curtain_' + tag] = glow(M.curtain('B133_curtain_' + tag, M.srgb((216, 200, 150)), strength=0.07 * g),
                                   [v * 0.35 * gl for v in k])
        m['shade_' + tag] = glow(M.plain('B133_shade_' + tag, M.srgb((240, 232, 190)), 0.7, emit=k, emit_strength=1.8 * g),
                                 [v * 1.0 for v in k])
    return m


def context_pieces(coll):
    """the original pieces around B133 (read only, from base.blend), for check.py: neighbours, ground, the chevron wall"""
    names = ['n64_c360b1a8164d6808_001', 'n64_8b8345bfae5d6daa_005', 'n64_24bf94243e9083f5_004',
             'n64_41711a7a961379d0_002', 'n64_49e34e91ae84d792_002', 'n64_707571ccecbb7523_002', 'n64_e5e55af3a9b651dd_002',
             'n64_3c5a401bc051ffc4_002', 'n64_9d23a7c879f00371_000', 'n64_d9cdd6c7882e5d82_001', 'n64_12496cbe854befb4_000',
             'n64_1da770802cfb5786_001', 'n64_83630aab62d7ebab_004', 'n64_6eec96ecd6d79fea_003']
    with bpy.data.libraries.load(C.BASE_BLEND, link=False) as (src, dst):
        dst.objects = [n for n in names if n in src.objects]
    roles = {'n64_c360b1a8164d6808_001': 'original'}
    for o in dst.objects:
        if o is None:
            continue
        coll.objects.link(o)
        bb = [o.matrix_world @ Vector(c) for c in o.bound_box]
        hgt = max(v.z for v in bb) - min(v.z for v in bb)
        o['role'] = roles.get(o.name, 'context_ground' if hgt < 0.3 else 'context_neighbour')
        o.hide_render = True


# ------------------------------------------------------------------ plan helpers ((u, o) on a facade -> world)
def W2(F, u, o):
    p = F.at(u, o, 0.0)
    return (p.x, p.y)


def path_on(F, uo):
    """a sweep path along a facade: G.sweep puts the profile's o on the LEFT of travel, so walk so that left is outward"""
    pts = [W2(F, u, o) for u, o in uo]
    return pts[::-1] if F.flip else pts


def bay_outline(uc, B):
    a, b, pb, c, p = B['a'], B['b'], B['pb'], B['c'], B['p']
    return [(uc - a, 0.0), (uc - b, pb), (uc - c, p), (uc + c, p), (uc + b, pb), (uc + a, 0.0)]


def _isect(p, d, q, e):
    """intersection of the lines p + s d and q + t e (2D)"""
    den = d[0] * e[1] - d[1] * e[0]
    s = ((q[0] - p[0]) * e[1] - (q[1] - p[1]) * e[0]) / den
    return (p[0] + s * d[0], p[1] + s * d[1])


def inner_outline(pts, s):
    """the bay outline offset inward (to the right of travel in +u) by s; it ends on the wall plane o = 0"""
    segs = []
    for i in range(len(pts) - 1):
        (u0, o0), (u1, o1) = pts[i], pts[i + 1]
        L = math.hypot(u1 - u0, o1 - o0)
        d = ((u1 - u0) / L, (o1 - o0) / L)
        r = (d[1], -d[0])
        segs.append(((u0 + r[0] * s, o0 + r[1] * s), d))
    out = [_isect(segs[0][0], segs[0][1], (0.0, 0.0), (1.0, 0.0))]
    for i in range(len(segs) - 1):
        out.append(_isect(segs[i][0], segs[i][1], segs[i + 1][0], segs[i + 1][1]))
    out.append(_isect(segs[-1][0], segs[-1][1], (0.0, 0.0), (1.0, 0.0)))
    return out


def facet_frames(F, pts):
    """one facade frame per bay facet (origin at its middle, t along it in +u order, n outward) and its length"""
    out = []
    for i in range(len(pts) - 1):
        (u0, o0), (u1, o1) = pts[i], pts[i + 1]
        a, b = Vector(W2(F, u0, o0) + (0,)), Vector(W2(F, u1, o1) + (0,))
        t = (b - a).normalized()
        L = (b - a).length
        du, do = (u1 - u0) / L, (o1 - o0) / L
        n = F.t * (-do) + F.n * du          # the facet's left in (u, o): outward
        mid = (a + b) / 2
        out.append((G.Facade((mid.x, mid.y), (t.x, t.y, 0), (n.x, n.y, 0)), L))
    return out


# ------------------------------------------------------------------ the build
def build():
    reset()
    sc = bpy.context.scene
    coll = bpy.data.collections.new(OID)
    sc.collection.children.link(coll)
    ctx = bpy.data.collections.new(OID + '_context')
    sc.collection.children.link(ctx)
    MAT = materials()
    P = G.Parts(OID, coll)
    base = G.Parts(OID + 'cut', coll)
    add = G.Parts(OID + 'add', coll)
    cutters = G.Parts(OID + 'cutters', coll)
    rooms = []       # bay rooms, for the materials
    lights = []

    # ---- the mass (a 0.15 m footing below the pavement) to the roof deck, the parapet unioned on
    G.prism(base, ('mass', 'wall'), 'brick', [(X0, YB), (X1, YB), (X1, YF), (X0, YF)], ZG - 0.15, Z_ROOF)
    G.hring(add, ('add', 'wall'), 'brick', X0, X1, YB, YF, 0.30, Z_ROOF - 0.10, ZT - 0.06)

    bays = [(NORTH, uc, B, ZG - 0.15, range(6)) for uc, B in N_BAY_SPEC]
    bays += [(WEST, uc, B, ZG + W_BAY_Z0 + 0.05, range(4, 6)) for uc, B in W_BAY_SPEC]
    for F, uc, B, zb, _ in bays:
        pts = bay_outline(uc, B)
        poly = [W2(F, pts[0][0], -0.05)] + [W2(F, u, o) for u, o in pts] + [W2(F, pts[-1][0], -0.05)]
        G.prism(add, ('add', 'wall'), 'bay', poly, zb, Z_CORN0)

    add_objs = add.finish(MAT)
    mass = base.finish(MAT)['mass']
    mass.name = OID + '_mass'
    mass['role'] = 'wall'
    G.boolean(mass, add_objs['add'], 'UNION')
    bpy.data.objects.remove(add_objs['add'])

    # ---- each bay, each storey: the lights cut through the skin, the room behind, frames, glass, dressing, sill, hood
    S = lambda part, mat, prof, path: G.sweep(P, (part, 'feature'), mat, prof, path)
    for F, uc, B, zb, storeys in bays:
        pts = bay_outline(uc, B)
        inner = inner_outline(pts, SKIN)
        room_uo = [(inner[0][0], -ROOM_BACK)] + inner + [(inner[-1][0], -ROOM_BACK)]
        room_poly = [W2(F, u, o) for u, o in room_uo]
        frames = facet_frames(F, pts)
        for k in storeys:
            f = SF[k]
            z0, z1 = f + GZ0, f + GZ1
            lit = (k + 1) in LIT_STOREYS
            t_ = random.choice(TEMPS)
            temp = '%s_%d' % ('hi' if k + 1 == 6 else 'lo', t_)
            zr0, zr1 = z0 - 0.25, z1 + 0.30
            G.prism(cutters, ('c', 'cut'), 'brick', room_poly, zr0, zr1)
            rooms.append(dict(z0=zr0 - 0.002, z1=zr1 + 0.002, lit=lit, temp=temp,
                              inner=[W2(F, u, o) for u, o in [(inner[0][0], -ROOM_BACK - 0.01)] + inner +
                                     [(inner[-1][0], -ROOM_BACK - 0.01)]]))
            for i, (Ff, L) in enumerate(frames):
                spans = [(-L / 2 + 0.06, L / 2 - 0.06)]
                if i == 2:      # the front: two lights either side of a 0.10 m mullion
                    spans = [(-L / 2 + 0.06, -0.05), (0.05, L / 2 - 0.06)]
                for u0, u1 in spans:
                    G.wall_box(cutters, ('c', 'cut'), 'brick', Ff, u0, u1, z0, z1, -SKIN - 0.06, 0.30)
                    sash(P, Ff, u0, u1, z0, z1)
            # the room seen through the front lights: lamp, furniture, at most a partial curtain or blind
            dress(P, frames[2][0], -(B['p'] + ROOM_BACK), -SKIN, min(frames[2][1] / 2, 0.92), zr0, zr1, lit, temp, lights)
            # the sill ledge and the dentil hood, swept round the bay
            path = path_on(F, pts)
            S('sills', 'trim', [(0.0, f + SILL0), (0.06, f + SILL0), (0.06, f + SILL1), (0.0, f + SILL1)], path)
            S('hoods', 'trim', [(0.0, f + HOOD0), (0.03, f + HOOD0), (0.03, f + HOOD0 + 0.18), (0.10, f + HOOD0 + 0.18),
                                (0.10, f + HOOD1), (0.0, f + HOOD1)], path)
            for Ff, L in frames:          # dentils: 5 x 8 cm blocks every 11 cm under the hood's crown
                n = int((L - 0.16) / 0.11)
                for j in range(n + 1):
                    u = -(n * 0.11) / 2 + j * 0.11
                    G.wall_box(P, ('dentils', 'feature'), 'trim', Ff, u - 0.025, u + 0.025, f + HOOD0 + 0.10,
                               f + HOOD0 + 0.18, 0.03, 0.075)
        # the aprons: a teal panel on every facet in each solid band of the bay (between a hood and the next sill, and the
        # dentil belt), inset 0.10 m (the texture's teal strips in the grey bay bands)
        solid, start = [], zb
        for k in storeys:
            solid.append((start, SF[k] + SILL0))
            start = SF[k] + HOOD1
        solid.append((start, Z_CORN0))
        bz0, bz1 = F_BELT + HOOD0, F_BELT + HOOD1
        cut_belt = []
        for lo, hi in solid:
            if lo < bz0 < hi:
                cut_belt += [(lo, bz0), (bz1, hi)]
            else:
                cut_belt.append((lo, hi))
        for lo, hi in cut_belt:
            if hi - lo < 0.40:
                continue
            for Ff, L in frames:
                G.wall_box(P, ('baypanels', 'feature'), 'bay_panel', Ff, -L / 2 + 0.07, L / 2 - 0.07, lo + 0.10, hi - 0.10,
                           0.0, 0.015)
        if zb < F_BELT + HOOD0:           # the dentil belt round the bay (north bays; the west ones start higher)
            f = F_BELT
            S('belt', 'trim', [(0.0, f + HOOD0), (0.03, f + HOOD0), (0.03, f + HOOD0 + 0.18), (0.10, f + HOOD0 + 0.18),
                               (0.10, f + HOOD1), (0.0, f + HOOD1)], path_on(F, pts))
            for Ff, L in frames:
                n = int((L - 0.16) / 0.11)
                for j in range(n + 1):
                    u = -(n * 0.11) / 2 + j * 0.11
                    G.wall_box(P, ('dentils', 'feature'), 'trim', Ff, u - 0.025, u + 0.025, f + HOOD0 + 0.10,
                               f + HOOD0 + 0.18, 0.03, 0.075)

    # ---- the entry: recessed 0.9 m in the north wall panel at U = 2, a panelled door with a transom light
    eu0, eu1 = ENTRY_U - ENTRY_W / 2, ENTRY_U + ENTRY_W / 2
    ez1 = ZG + ENTRY_H
    G.wall_box(cutters, ('c', 'cut'), 'brick', NORTH, eu0, eu1, ZG + 0.02, ez1, -ENTRY_D, 0.30)
    entry = dict(F=NORTH, u0=eu0 - 0.002, u1=eu1 + 0.002, z0=ZG, z1=ez1 + 0.002, o0=-ENTRY_D - 0.002, o1=-0.001)
    G.ring(P, ('door', 'feature'), 'frame', NORTH, eu0 + 0.002, eu1 - 0.002, ZG + 0.022, ez1 - 0.002, 0.10, -ENTRY_D + 0.002,
           -ENTRY_D + 0.10)
    dz1 = ez1 - 0.55
    G.wall_box(P, ('doorrail', 'feature'), 'frame', NORTH, eu0 + 0.104, eu1 - 0.104, dz1 - 0.04, dz1 + 0.04, -ENTRY_D + 0.012,
               -ENTRY_D + 0.09)
    G.wall_box(P, ('doorleaf', 'feature'), 'door', NORTH, eu0 + 0.104, eu1 - 0.104, ZG + 0.124, dz1 - 0.042,
               -ENTRY_D + 0.03, -ENTRY_D + 0.075)
    G.wall_box(P, ('glass', 'feature'), 'glass', NORTH, eu0 + 0.104, eu1 - 0.104, dz1 + 0.042, ez1 - 0.104,
               -ENTRY_D + 0.047, -ENTRY_D + 0.053)

    cut_objs = cutters.finish(MAT)
    G.boolean(mass, cut_objs['c'], 'DIFFERENCE')
    bpy.data.objects.remove(cut_objs['c'])

    # ---- piers: dark brick either side of every bay, 0.45 m wide, 0.12 m out, from the ground (west: B100's roof) to the cornice
    piers = []
    for F, uc, B, zb, storeys in bays:
        L_face = L_N if F is NORTH else L_W
        zp0 = ZG - 0.15 if F is NORTH else ZG + W_BAY_Z0
        for s_ in (-1, 1):
            e = uc + s_ * (B['a'] + PIER_GAP)
            u0, u1 = sorted((e, e + s_ * PIER_W))
            u0, u1 = max(u0, 0.0), min(u1, L_face)
            G.wall_box(P, ('piers', 'trim'), 'brick_pier', F, u0, u1, zp0, Z_CORN0, 0.0, PIER_P)
            piers.append((F, u0, u1))

    # ---- the texture's sill and head bands across the wall panels (between the piers; round the north-west corner)
    def panels(F):
        """the plain wall between piers (not the bay zones between a bay's own two piers)"""
        L_face = L_N if F is NORTH else L_W
        ps = sorted((a, b) for FF, a, b in piers if FF is F)
        centres = [uc for FF, uc, B, zb, st in bays if FF is F]
        out, u = [], 0.0
        for a, b in ps:
            if a - u > 0.05 and not any(u < c < a for c in centres):
                out.append((u, a))
            u = b
        if L_face - u > 0.05:
            out.append((u, L_face))
        return out

    def chevron_split(a, b, z):
        """the chevron hoarding meets the north wall at u = CHEV_U up to CHEV_Z: bands below its top stop either side"""
        if z < CHEV_Z and a < CHEV_U < b:
            return [(a, CHEV_U - 0.06), (CHEV_U + 0.04, b)]
        return [(a, b)]

    n_pan, w_pan = panels(NORTH), panels(WEST)
    runs = [(k, SF[k], zb0, zb1, bo, False) for k in range(6)
            for zb0, zb1, bo in ((SILL0 - 0.04, SILL1, 0.05), (HOOD0 + 0.13, HOOD1, 0.07))]
    runs.append((None, F_BELT, HOOD0, HOOD1, 0.10, True))
    for k, f, zb0, zb1, bo, belt in runs:
        upper = f + GZ0 >= ZG + W_BAY_Z0
        west_end = w_pan[0][1] if upper else B100_STRIP
        prof = [(0.0, f + zb0), (bo, f + zb0), (bo, f + zb1), (0.0, f + zb1)]
        if belt:
            prof = [(0.0, f + HOOD0), (0.03, f + HOOD0), (0.03, f + HOOD0 + 0.18), (0.10, f + HOOD0 + 0.18),
                    (0.10, f + HOOD1), (0.0, f + HOOD1)]
        spans = [(WEST, 0.0, west_end, None)]       # (facade, u0, u1, extra) -- the corner piece is swept round
        S('bands', 'trim', prof, [W2(WEST, west_end, 0.0), (X0, YF), W2(NORTH, n_pan[0][1], 0.0)])
        spans.append((NORTH, 0.0, n_pan[0][1], None))
        for a, b in n_pan[1:]:
            if k == 0 and zb1 < 1.0 and a < ENTRY_U < b:     # the sill band breaks for the entry
                cuts = [(a, eu0), (eu1, b)]
            else:
                cuts = chevron_split(a, b, f + zb0)
            for c0, c1 in cuts:
                spans.append((NORTH, c0, c1, 'box'))
        if upper:
            spans += [(WEST, a, b, 'box') for a, b in w_pan[1:]]
        for F, c0, c1, kind in spans:
            if kind == 'box':
                if belt:
                    S('bands', 'trim', prof, path_on(F, [(c0, 0.0), (c1, 0.0)]))
                else:
                    G.wall_box(P, ('bands', 'feature'), 'trim', F, c0, c1, f + zb0, f + zb1, 0.0, bo)
            if belt:
                a0, a1 = c0 + (0.12 if c0 < 0.01 else 0.04), c1 - 0.04
                n = int((a1 - a0) / 0.11)
                for j in range(n + 1):
                    u = a0 + 0.025 + j * (a1 - a0 - 0.05) / max(n, 1)
                    G.wall_box(P, ('dentils', 'feature'), 'trim', F, u - 0.025, u + 0.025, f + HOOD0 + 0.10,
                               f + HOOD0 + 0.18, 0.03, 0.075)

    # ---- cornice (sheet metal, 0.75 m out): fascia, dentils, bed mould, modillions under the corona, cymatium; west and north
    prof = [(0.0, ZT - CORN_H), (0.12, ZT - CORN_H), (0.12, ZT - 0.56), (0.20, ZT - 0.50), (0.20, ZT - 0.36), (0.68, ZT - 0.36),
            (0.68, ZT - 0.20), (0.75, ZT - 0.14), (0.75, ZT), (0.0, ZT)]
    S('cornice', 'trim', prof, [(X0, YB), (X0, YF), (X1, YF)])
    for F, L_face in ((NORTH, L_N), (WEST, L_W)):
        u = 0.95
        while u < L_face - 0.35:
            G.wall_box(P, ('modillions', 'feature'), 'trim', F, u - 0.07, u + 0.07, ZT - 0.50, ZT - 0.362, 0.202, 0.60)
            u += 0.60
        u = 0.30
        while u < L_face - 0.2:
            G.wall_box(P, ('corn_dentils', 'feature'), 'trim', F, u - 0.03, u + 0.03, ZT - 0.66, ZT - 0.562, 0.12, 0.17)
            u += 0.12
    G.hring(P, ('coping', 'feature'), 'trim', X0, X1, YB, YF, 0.30, ZT - 0.06, ZT)

    P.finish(MAT)
    assign_mass_materials(mass, MAT, rooms, entry)
    add_lights(coll, lights)
    context_pieces(ctx)
    for o in list(coll.objects):
        if o.name.startswith(OID + 'cut') or o.name.startswith(OID + 'add'):
            bpy.data.objects.remove(o)
    uv_world(coll)
    sc['oid'] = OID
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    bpy.context.preferences.filepaths.save_version = 0      # no .blend1 backups beside the object
    bpy.ops.wm.save_as_mainfile(filepath=OUT, compress=True)
    print('BUILD_DONE', OUT, sum(len(o.data.polygons) for o in coll.objects if o.type == 'MESH'), 'faces', len(lights), 'lights')


def dress(P, Fr, o_back, o_front, hw, zr0, zr1, lit, temp, lights):
    """a stage-set room behind a window: frame Fr (u across the window, o out of it), back wall at o_back, the glass's
    inner face at o_front, half-width hw, floor zr0 and ceiling zr1. Lit: a pendant lamp with a glowing shade (the point
    light just under it), curtains tied back at the edges; dark: at most a part-drawn curtain or a blind part-way down.
    Both: a dark piece of furniture against the back wall, so the room reads deep"""
    om = (o_back + o_front) / 2
    fu = random.uniform(-hw + 0.1, hw - 1.1)
    G.wall_box(P, ('furniture', 'feature'), 'furniture', Fr, fu, fu + 1.0, zr0 + 0.002, zr0 + random.uniform(0.75, 0.95),
               o_back + 0.002, o_back + 0.45)
    if lit:
        for s_ in (-1, 1):
            a_, b_ = sorted((s_ * (hw - 0.22), s_ * (hw - 0.02)))
            G.wall_box(P, ('curtains', 'feature'), 'curtain_' + temp, Fr, a_, b_, zr0 + 0.002, zr1 - 0.002,
                       o_front - 0.05, o_front - 0.02)
        lu = random.uniform(-0.3, 0.3)
        c = Fr.at(lu, om, 0.0)
        G.wall_box(P, ('lampcords', 'feature'), 'frame', Fr, lu - 0.006, lu + 0.006, zr1 - 0.34, zr1 - 0.002, om - 0.006,
                   om + 0.006)
        oct_ = lambda r: [(c.x + r * math.cos(a * math.pi / 4), c.y + r * math.sin(a * math.pi / 4)) for a in range(8)]
        G.frustum(P, ('lampfitters', 'feature'), 'frame', oct_(0.12), zr1 - 0.40, oct_(0.009), zr1 - 0.34)
        G.frustum(P, ('lampshades', 'feature'), 'shade_' + temp, oct_(0.22), zr1 - 0.62, oct_(0.12), zr1 - 0.40)
        lev = temp.split('_')[0]
        lights.append((Fr.at(lu, om, zr1 - 0.72), lit_hue(lev, int(temp.split('_')[1])), 3.5 * GAIN_OF[lev]))
    else:
        r = random.random()
        if r < 0.45:
            side = random.choice((-1, 1))
            a_, b_ = sorted((side * (hw - 0.02), side * (hw - 0.02 - random.uniform(0.3, 0.5))))
            G.wall_box(P, ('curtains', 'feature'), 'curtain_dark', Fr, a_, b_, zr0 + 0.002, zr1 - 0.002,
                       o_front - 0.05, o_front - 0.02)
        elif r < 0.75:
            G.wall_box(P, ('blinds', 'feature'), 'blind_dark', Fr, -hw + 0.02, hw - 0.02, zr1 - random.uniform(0.6, 0.9),
                       zr1 - 0.002, o_front - 0.03, o_front - 0.02)


def sash(P, F, u0, u1, z0, z1):
    """a one-over-one sash in a bay light's opening: frame ring through the skin, the meeting rail, two panes of glass"""
    fo1, fo0 = -0.012, -SKIN + 0.008
    gz = (fo0 + fo1) / 2
    G.ring(P, ('frames', 'feature'), 'frame', F, u0, u1, z0, z1, 0.055, fo0, fo1)
    zm = (z0 + z1) / 2 + 0.08
    ui0, ui1 = u0 + 0.057, u1 - 0.057
    G.wall_box(P, ('sashes', 'feature'), 'frame', F, ui0, ui1, zm - 0.028, zm + 0.028, fo0 + 0.015, fo1 - 0.015)
    G.wall_box(P, ('glass', 'feature'), 'glass', F, ui0, ui1, z0 + 0.057, zm - 0.03, gz - 0.003, gz + 0.003)
    G.wall_box(P, ('glass', 'feature'), 'glass', F, ui0, ui1, zm + 0.03, z1 - 0.057, gz - 0.003, gz + 0.003)


def assign_mass_materials(mass, MAT, rooms, entry):
    me = mass.data
    names = ['brick', 'brick_lot', 'bay', 'roof', 'room_dark', 'ceil_dark', 'vestibule', 'door'] + \
        ['room_' + t for t in TAGS] + ['ceil_' + t for t in TAGS]
    me.materials.clear()
    for n in names:
        me.materials.append(MAT[n])
    idx = {n: i for i, n in enumerate(names)}

    def in_room(c):
        for r in rooms:
            if r['z0'] <= c.z <= r['z1'] and _inside_poly((c.x, c.y), r['inner']):
                return r
        return None

    eF = entry['F']
    for poly in me.polygons:
        c, n = poly.center, poly.normal
        r = in_room(c)
        if r is not None:
            ceil = n.z < -0.5
            if r['lit']:
                m = ('ceil_' if ceil else 'room_') + r['temp']
            else:
                m = 'ceil_dark' if ceil else 'room_dark'
            poly.material_index = idx[m]
            continue
        d = c - Vector((eF.p0.x, eF.p0.y, 0))
        u, o = d.dot(eF.t), d.dot(eF.n)
        if entry['u0'] <= u <= entry['u1'] and entry['z0'] <= c.z <= entry['z1'] and entry['o0'] <= o <= entry['o1']:
            poly.material_index = idx['door' if (o < entry['o0'] + 0.01 and abs(n.z) < 0.5) else 'vestibule']
            continue
        if n.z > 0.9 and c.z < ZT - 0.5 and X0 + 0.29 < c.x < X1 - 0.29 and YB + 0.29 < c.y < YF - 0.29:
            m = 'roof'
        elif c.y > YF + 0.02 or c.x < X0 - 0.02:
            m = 'bay'                                       # the bays' skins, soffits and tops
        elif abs(c.y - YF) < 0.01 and n.y > 0.9:
            m = 'brick'                                     # north wall
        elif abs(c.x - X0) < 0.01 and n.x < -0.9:
            m = 'brick'                                     # west (the party wall below B100's roof too)
        elif abs(c.y - YB) < 0.01 or abs(c.x - X1) < 0.01:
            m = 'brick_lot'
        else:
            m = 'brick'
        poly.material_index = idx[m]


def _inside_poly(pt, poly):
    x, y = pt
    ins = False
    for i in range(len(poly)):
        x1, y1 = poly[i]
        x2, y2 = poly[(i + 1) % len(poly)]
        if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1 + 1e-12) + x1:
            ins = not ins
    return ins


def add_lights(coll, lights):
    for i, (pos, col, w) in enumerate(lights):
        ld = bpy.data.lights.new('%s_lamp_%03d' % (OID, i), 'POINT')
        ld.energy = w
        ld.color = col
        ld.shadow_soft_size = 0.08
        o = bpy.data.objects.new(ld.name, ld)
        o.location = pos
        o['role'] = 'light'
        coll.objects.link(o)


def uv_world(coll):
    """a UV map in world metres (u = x + y, v = z on walls; x, y on flat faces): the export scales it by each material's tile"""
    for o in coll.objects:
        if o.type != 'MESH':
            continue
        me = o.data
        uv = me.uv_layers.new(name='UVMap') if not me.uv_layers else me.uv_layers[0]
        for poly in me.polygons:
            horiz = abs(poly.normal.z) > 0.7
            for li in poly.loop_indices:
                v = me.vertices[me.loops[li].vertex_index].co
                uv.data[li].uv = (v.x, v.y) if horiz else (v.x + v.y, v.z)


if __name__ == '__main__':
    build()
