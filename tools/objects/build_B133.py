"""B133 (c360b1a8164d6808 piece _000 in the export lane's list; base.blend's n64_c360b1a8164d6808_001), built by hand to
~/Downloads/rush-rebuild-review/phase1h/scene-spec.md.

usage: Blender --background --factory-startup --python tools/objects/build_B133.py
writes rebuild-assets/objects/B133/B133.blend (collection B133: the object's parts; collection B133_context: the original
pieces around it, read from base.blend, for check.py -- never exported).

The original: two textured faces, an L -- the left (west, -X) face x = 25.45, y -166.57..-151.33 (15.24 m = 50 ft) and the
front (north, +Y) face y = -151.33, x 25.45..46.79 (21.34 m = 70 ft); foot z -37.41, top -14.55 (22.86 m = 75 ft). GL draws the
key with the Dreamcast pack's 24BF94243E9083F5 (oneframe_facade2.DRAWN_AS) under the street's warm vertex tint
(255, 224, 178), black at the foot. The texture repeats 3x up the height and 4.0x / 5.3x along the faces (a 3.8-4.0 m x 7.62 m
tile, mirrored in pairs): a canted bay with a fire escape beside it, its front light amber behind slatted blinds at the top
of each tile and the bay's three lights pale at the foot of each tile, olive-brown wall between belt courses.

What is built (record.json has the reasoning and the references):
  Edwardian apartment block of the post-1906 brick type: brown brick, a rusticated cast-stone shop storey (4.6 m) and five
  3.45 m residential storeys; on the front a canted galvanized-iron bay per texture tile (five, 2.4 m wide, 0.6 m out),
  corbelled out over the shop storey, rising to the cornice, and a balcony-and-ladder fire escape in each gap; a bracketed
  sheet-metal cornice (0.86 m out) on both street faces; the left face is a party wall where the neighbour (8b83, 15.2 m)
  stands against it and has punched windows above it; the back and right sides are plain lot-line brick; flat roof inside a
  coped parapet."""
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
random.seed(133)

# ------------------------------------------------------------------ the original's measurements (base.blend)
X0, X1 = 25.45, 46.79        # front face x extent; the left face at x = X0
YB, YF = -166.57, -151.33    # left face y extent; the front face at y = YF
ZG, ZT = -37.41, -14.55      # foot, top
NB_8B83 = dict(x1=25.45, y0=-165.05, y1=-152.86, ztop=-22.17)   # the neighbour against the left face
NB_24BF = dict(x0=46.79, y0=-158.95, y1=-149.81, ztop=-19.12)   # the neighbour against the right side
CHEVRON_X, CHEVRON_TOP = 43.11, -31.27                           # the chevron wall meets the front face here
FRONT_LOW_END = 42.95        # trims below the chevron wall's top stop short of it

H_SHOP, H_ST = 4.60, 3.45
ZF = {1: ZG, 2: ZG + H_SHOP}
for k in range(3, 8):
    ZF[k] = ZF[k - 1] + H_ST         # ZF[7] = storey 6's ceiling = ZT - 1.01
Z_ROOF = ZF[7]                        # roof deck
CORNICE_H = 1.25
Z_CORN0 = ZT - CORNICE_H

SILL, HEAD = 0.80, 2.65               # residential windows: sill and head above the floor (1.85 m tall)
W_MAIN, W_SIDE, W_GAP = 0.92, 0.50, 0.85
REVEAL, ROOM = 0.18, 0.75             # the frame sits in an 18 cm reveal; a 0.75 m room behind (stage-set depth)
BAY_W, BAY_P, BAY_FRONT = 2.40, 0.60, 1.20
BAY_SKIN = 0.12                       # bay wall thickness (galvanized iron on studs)

FRONT = G.Facade((X0, YF), (1, 0, 0), (0, 1, 0))
LEFT = G.Facade((X0, YF), (0, -1, 0), (-1, 0, 0))

# texture tiles along each face (the original's U): front U 3.97 at X0 -> -1.31 at X1; left U -0.04 at YF -> 3.97 at YB
TILE_F = (X1 - X0) / 5.28
TILE_L = (YF - YB) / 4.01
BAY_U = [(3.97 - (k + 0.5)) * TILE_F for k in (3, 2, 1, 0, -1)]          # 1.90, 5.94, 9.98, 14.02, 18.06
GAP_U = [(BAY_U[i] + BAY_U[i + 1]) / 2 for i in range(4)] + [(BAY_U[4] + BAY_W / 2 + (X1 - X0)) / 2]
BAY_START = [2, 2, 2, 2, 3]           # the bay over the chevron wall's junction corbels out a storey higher

# ------------------------------------------------------------------ lit plan (from the texture: record.json 'lit_plan')
#   as GL shows it (the texture's lights under the vertex tint, which darkens all but the top): mostly dark, the top row lit
#   on the left (west) face -- two windows, one in each of the texture's mirrored pairs -- and a few lit on the front: one
#   amber bay front in storeys 5 and 6, two bays and a gap window in storey 4, one bay in storey 3; one shop lit low
LIT_FRONT = {   # storey -> per bay: 'amber' (front lit, sides blinded dark), 'full' (all three lit), None (dark)
    2: [None, None, None, None, None],
    3: [None, None, 'full', None, None],
    4: ['full', None, None, 'full', None],
    5: [None, None, None, None, 'amber'],
    6: [None, 'amber', None, None, None],
}
LIT_GAP = {4: [False, False, False, False, True]}
TEMPS = [2700, 2800, 2900, 3000]

LEFT_WIN_U = []
for k in range(4):
    b = (k - 0.04 + 0.04) * TILE_L + 0.04 * TILE_L
    LEFT_WIN_U += [b + 0.30 * TILE_L, b + 0.70 * TILE_L]
# mirrored pairs: the lit windows meet at the tile boundaries U = 1 and U = 3 -> windows 1,2 and 5,6
LIT_LEFT = {6: [None, 'amber', None, None, None, 'amber', None, None],
            5: [None, None, None, None, None, None, None, None]}


def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def materials():
    tint = (1.0, 224 / 255, 178 / 255)
    m = {}
    # colours: the pack texture's wall (56, 50, 34) sRGB under the vertex tint, raised to a real brick's albedo
    m['brick'] = M.brick('B133_brick', M.srgb((110, 81, 59)), M.srgb((94, 85, 74)))
    m['brick_lot'] = M.brick('B133_brick_lot', M.srgb((88, 64, 48)), M.srgb((80, 72, 64)), grime=0.5)
    m['stone'] = M.stone('B133_caststone', M.srgb((128, 110, 88)))
    m['rustic'] = M.stone('B133_rustic', M.srgb((110, 92, 72)), rust_course=0.38, grime=0.5)
    m['metal'] = M.paint('B133_sheetmetal', M.srgb((130, 110, 82)), rough=0.5, grime=0.45, chips=0.06,
                         under=M.srgb((60, 62, 60)))
    m['bay'] = M.paint('B133_baypaint', M.srgb((80, 66, 46)), rough=0.5, grime=0.4, chips=0.05,
                       under=M.srgb((60, 62, 60)))
    m['frame'] = M.paint('B133_frame', M.srgb((52, 40, 30)), rough=0.55, grime=0.2, chips=0.1,
                         under=M.srgb((120, 100, 70)))
    m['shopframe'] = M.paint('B133_bronze', M.srgb((58, 44, 30)), rough=0.35, grime=0.15)
    m['door'] = M.paint('B133_door', M.srgb((44, 30, 22)), rough=0.45, grime=0.2)
    m['glass'] = M.glass('B133_glass')
    m['steel'] = M.steel('B133_steel')
    m['roof'] = M.roof('B133_roof')
    m['room_dark'] = M.plain('B133_room_dark', M.srgb((48, 44, 40)), 0.9)
    m['ceil_dark'] = M.plain('B133_ceil_dark', M.srgb((70, 66, 60)), 0.9)
    m['reveal'] = M.plain('B133_reveal', M.srgb((120, 104, 84)), 0.85)
    m['curtain_dark'] = M.curtain('B133_curtain_dark', M.srgb((70, 60, 52)))
    m['blind_dark'] = M.plain('B133_blind_dark', M.srgb((96, 90, 78)), 0.6)
    # amber: the texture's top light (148, 138, 90) under the tint -> a 2700 K lamp behind cream slats
    amber = M.kelvin(2600)
    m['blind_amber'] = M.blind('B133_blind_amber', M.srgb((236, 200, 130)), amber, 0.30)
    m['room_amber'] = M.room_wall('B133_room_amber', M.srgb((200, 160, 105)), amber, 0.24)
    m['ceil_amber'] = M.plain('B133_ceil_amber', M.srgb((220, 200, 170)), 0.9, emit=tuple(v * 0.6 for v in amber),
                              emit_strength=0.15)
    for t in TEMPS:
        k = M.kelvin(t)
        m['room_%d' % t] = M.room_wall('B133_room_%d' % t, M.srgb((226, 212, 180)), k, 0.22)
        m['ceil_%d' % t] = M.plain('B133_ceil_%d' % t, M.srgb((230, 222, 205)), 0.9, emit=k, emit_strength=0.15)
        m['curtain_%d' % t] = M.curtain('B133_curtain_%d' % t, M.srgb((214, 190, 150)), strength=0.12)
    m['shop_lit'] = M.room_wall('B133_shop_lit', M.srgb((190, 170, 140)), M.kelvin(3000), 0.5)
    m['shop_ceil'] = M.plain('B133_shop_ceil', M.srgb((200, 195, 185)), 0.9, emit=M.kelvin(3000), emit_strength=0.3)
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
    cut = G.Parts(OID + 'cut', coll)     # the pockets (rooms, reveals, entries)
    add = G.Parts(OID + 'add', coll)     # unioned into the mass: parapet, bays, corbels
    pockets = []                          # (facade, u0, u1, z0, z1, o_front, o_back, reveal_o, kind, lit) for face materials
    lights = []

    # ---- the mass (sunk 0.15 m: a footing below the pavement), roof deck at Z_ROOF
    G.prism(cut, ('mass', 'wall'), 'brick', [(X0, YB), (X1, YB), (X1, YF), (X0, YF)], ZG - 0.15, Z_ROOF)
    # parapet (0.30 m), its foot overlapping the mass
    G.hring(add, ('add', 'wall'), 'brick', X0, X1, YB, YF, 0.30, Z_ROOF - 0.10, ZT - 0.08)

    # ---- bays (front): canted, 2.4 m at the wall, 1.2 m front, 0.6 m out; corbel 0.6 m below the first bay storey
    def bay_poly(uc, p, overlap=0.05, inset=0.0):
        hw, hf = BAY_W / 2 - inset * 1.4142, BAY_FRONT / 2 - inset * 0.4142
        pts = [(uc - hw, -overlap), (uc + hw, -overlap), (uc + hw, 0.0), (uc + hf, p - inset), (uc - hf, p - inset), (uc - hw, 0.0)]
        return [(X0 + u, YF + o) for u, o in pts]

    corb = []
    for i, uc in enumerate(BAY_U):
        zb = ZF[BAY_START[i]]
        G.prism(add, ('add', 'wall'), 'bay', bay_poly(uc, BAY_P), zb, Z_CORN0)
        corb.append((uc, zb))
    add_objs = add.finish(MAT)
    cut_mass = cut.finish(MAT)['mass']
    mass = cut_mass
    mass.name = OID + '_mass'
    mass['role'] = 'wall'
    G.boolean(mass, add_objs['add'], 'UNION')
    bpy.data.objects.remove(add_objs['add'])

    cutters = G.Parts(OID + 'cutters', coll)

    def pocket(F, uc, w, z0, z1, kind, lit, reveal=REVEAL, room=ROOM, widen=0.25, up=0.35, down=0.30, o_face=0.0,
               room_poly=None):
        """a window's reveal (its size, `reveal` deep) and the room behind it (wider, `room` deep), cut into the mass"""
        u0, u1 = uc - w / 2, uc + w / 2
        G.wall_box(cutters, ('c', 'cut'), 'brick', F, u0, u1, z0, z1, o_face - reveal - 0.01, o_face + 0.3)
        if room_poly is None:
            G.wall_box(cutters, ('c', 'cut'), 'brick', F, u0 - widen, u1 + widen, z0 - down, z1 + up,
                       o_face - reveal - room, o_face - reveal)
        pockets.append(dict(F=F, u0=u0 - widen - 0.002, u1=u1 + widen + 0.002, z0=z0 - down - 0.002, z1=z1 + up + 0.002,
                            o0=o_face - reveal - room - 0.002, o1=o_face - 0.001, reveal_o=o_face - reveal + 0.001,
                            kind=kind, lit=lit))

    def window(F, uc, w, z0, z1, lit, kind='sash', o_face=0.0, sill=True, lintel=True, blinds_dark=False, temp=None,
               dressing=True, widen=0.25):
        """frame ring, two sashes' glass with the meeting rail, sill, lintel; blind or curtains and a lamp behind"""
        u0, u1 = uc - w / 2, uc + w / 2
        # a sash window sits in the masonry reveal; a bay's lights in its 12 cm skin
        fo1, fo0 = (o_face - 0.012, o_face - 0.112) if kind == 'bay' else (o_face - 0.06, o_face - 0.16)
        gz = (fo0 + fo1) / 2
        G.ring(P, ('frames', 'feature'), 'frame', F, u0, u1, z0, z1, 0.065, fo0, fo1)
        zm = (z0 + z1) / 2 + 0.05
        ui0, ui1 = u0 + 0.065 + 0.002, u1 - 0.065 - 0.002
        G.wall_box(P, ('sashes', 'feature'), 'frame', F, ui0, ui1, zm - 0.03, zm + 0.03, fo0 + 0.02, fo1 - 0.02)
        G.wall_box(P, ('glass', 'feature'), 'glass', F, ui0, ui1, z0 + 0.065 + 0.002, zm - 0.032, gz - 0.003, gz + 0.003)
        G.wall_box(P, ('glass', 'feature'), 'glass', F, ui0, ui1, zm + 0.032, z1 - 0.065 - 0.002, gz - 0.003, gz + 0.003)
        if sill:
            G.wall_box(P, ('sills', 'feature'), 'stone' if kind != 'bay' else 'bay', F, u0 - 0.08, u1 + 0.08,
                       z0 - 0.09, z0 - 0.002, o_face, o_face + 0.07)
        if lintel:
            G.wall_box(P, ('sills', 'feature'), 'stone', F, u0 - 0.10, u1 + 0.10, z1 + 0.002, z1 + 0.20, o_face, o_face + 0.03)
        ob = o_face - REVEAL                      # the room's front plane (behind the reveal)
        if not dressing:
            pass
        elif lit == 'amber' or (lit is None and blinds_dark):
            mat = 'blind_amber' if lit == 'amber' else 'blind_dark'
            low = 0.62 if lit == 'amber' else 0.85
            G.wall_box(P, ('blinds', 'feature'), mat, F, u0 + 0.02, u1 - 0.02, z1 - (z1 - z0) * low, z1 + 0.348,
                       ob - 0.10, ob - 0.09)
        elif lit:
            cm = 'curtain_%d' % temp
            cw = min(widen, 0.25) - 0.002
            G.wall_box(P, ('curtains', 'feature'), cm, F, u0 - cw, u0 + 0.12, z0 - 0.298, z1 + 0.348, ob - 0.14, ob - 0.11)
            G.wall_box(P, ('curtains', 'feature'), cm, F, u1 - 0.12, u1 + cw, z0 - 0.298, z1 + 0.348, ob - 0.14, ob - 0.11)
        elif random.random() < 0.5:
            G.wall_box(P, ('curtains', 'feature'), 'curtain_dark', F, u0 - min(widen, 0.25) + 0.002, uc - 0.05, z0 - 0.298, z1 + 0.348,
                       ob - 0.14, ob - 0.11)
        if lit:
            k = M.kelvin(2600 if lit == 'amber' else temp)
            lights.append((F.at(uc, ob - ROOM * 0.55, z1 - 0.05), k, 1.0 if lit == 'amber' else 1.4))

    # ---- front: the shop storey
    zs0, zs1 = ZG + 0.55, ZG + 3.45
    shops = [(0.95, 6.45, 'shop_lit'), (11.55, 16.85, None)]
    for u0, u1, lit in shops:
        uc, w = (u0 + u1) / 2, u1 - u0
        pocket(FRONT, uc, w, zs0, zs1, 'shop', lit, reveal=0.25, room=1.2, widen=0.15, up=0.25, down=0.45)
        G.ring(P, ('shopfront', 'feature'), 'shopframe', FRONT, u0, u1, zs0, zs1, 0.08, -0.20, -0.10)
        n_bays = 4
        ui0, ui1 = u0 + 0.082, u1 - 0.082
        zt = zs1 - 0.70                                 # transom bar
        G.wall_box(P, ('shopmull', 'feature'), 'shopframe', FRONT, ui0, ui1, zt - 0.04, zt + 0.04, -0.19, -0.11)
        step = (ui1 - ui0) / n_bays
        for j in range(1, n_bays):
            um = ui0 + j * step
            G.wall_box(P, ('shopmull', 'feature'), 'shopframe', FRONT, um - 0.03, um + 0.03, zs0 + 0.082, zt - 0.042, -0.19, -0.11)
        for j in range(n_bays):
            a = ui0 + j * step + (0.032 if j else 0.002)
            b = ui0 + (j + 1) * step - (0.032 if j < n_bays - 1 else 0.002)
            G.wall_box(P, ('glass', 'feature'), 'glass', FRONT, a, b, zs0 + 0.084, zt - 0.042, -0.153, -0.147)
        G.wall_box(P, ('glass', 'feature'), 'glass', FRONT, ui0 + 0.002, ui1 - 0.002, zt + 0.042, zs1 - 0.084, -0.153, -0.147)
        # bulkhead below the glass: polished stone, flush with the rustication
        G.wall_box(P, ('sills', 'feature'), 'stone', FRONT, u0 - 0.05, u1 + 0.05, zs0 - 0.10, zs0 - 0.002, 0.0, 0.10)
        if lit:
            lights.append((FRONT.at(uc, -0.25 - 0.6, zs1 - 0.3), M.kelvin(3000), 40.0))
    # recessed entry (1.5 m vestibule) with a glazed double door and transom
    eu0, eu1, ez1 = 8.15, 11.15, ZG + 3.30
    G.wall_box(cutters, ('c', 'cut'), 'brick', FRONT, eu0, eu1, ZG + 0.02, ez1, -1.5, 0.3)
    pockets.append(dict(F=FRONT, u0=eu0 - 0.002, u1=eu1 + 0.002, z0=ZG, z1=ez1 + 0.002, o0=-1.502, o1=-0.001, reveal_o=9,
                        kind='entry', lit=None))
    G.ring(P, ('door', 'feature'), 'door', FRONT, eu0 + 0.25, eu1 - 0.25, ZG + 0.02 + 0.002, ez1 - 0.002, 0.10, -1.50 + 0.002, -1.40)
    du0, du1 = eu0 + 0.352, eu1 - 0.352
    dz1 = ez1 - 0.75
    G.wall_box(P, ('door', 'feature'), 'door', FRONT, du0, du1, dz1 - 0.05, dz1 + 0.05, -1.49, -1.41)
    mid = (du0 + du1) / 2
    for a, b in ((du0, mid - 0.002), (mid + 0.002, du1)):
        G.ring(P, ('doorleaf', 'feature'), 'door', FRONT, a, b, ZG + 0.124, dz1 - 0.052, 0.12, -1.47, -1.43)
        G.wall_box(P, ('glass', 'feature'), 'glass', FRONT, a + 0.122, b - 0.122, ZG + 0.9, dz1 - 0.174, -1.453, -1.447)
    G.wall_box(P, ('glass', 'feature'), 'glass', FRONT, du0 + 0.002, du1 - 0.002, dz1 + 0.052, ez1 - 0.104, -1.453, -1.447)
    lights.append((FRONT.at((eu0 + eu1) / 2, -0.75, ez1 - 0.25), M.kelvin(2900), 15.0))
    # service door behind the chevron wall
    sd = 19.6
    G.wall_box(cutters, ('c', 'cut'), 'brick', FRONT, sd - 0.55, sd + 0.55, ZG + 0.02, ZG + 2.35, -0.25, 0.3)
    pockets.append(dict(F=FRONT, u0=sd - 0.552, u1=sd + 0.552, z0=ZG, z1=ZG + 2.352, o0=-0.252, o1=-0.001, reveal_o=9,
                        kind='entry', lit=None))
    G.wall_box(P, ('door', 'feature'), 'steel', FRONT, sd - 0.548, sd + 0.548, ZG + 0.022, ZG + 2.348, -0.25 + 0.001, -0.20)
    G.ring(P, ('frames', 'feature'), 'stone', FRONT, sd - 0.75, sd + 0.75, ZG + 0.002, ZG + 2.60, 0.198, 0.0, 0.06)   # its stone surround
    G.wall_box(P, ('sills', 'feature'), 'stone', FRONT, sd - 0.85, sd + 0.85, ZG + 2.602, ZG + 2.85, 0.0, 0.09)

    # ---- front: bays and the gap windows, storeys 2-6
    for k in range(2, 7):
        z0, z1 = ZF[k] + SILL, ZF[k] + HEAD
        for i, uc in enumerate(BAY_U):
            if k < BAY_START[i]:
                continue
            lit = LIT_FRONT[k][i]
            temp = random.choice(TEMPS)
            # the bay's room: its interior (skin 0.12) and 0.5 m into the mass
            inner = bay_poly(uc, BAY_P, overlap=0.5, inset=BAY_SKIN)
            G.prism(cutters, ('c', 'cut'), 'brick', inner, z0 - 0.30, z1 + 0.35)
            pockets.append(dict(F=FRONT, u0=uc - BAY_W / 2, u1=uc + BAY_W / 2, z0=z0 - 0.302, z1=z1 + 0.352, o0=-0.502,
                                o1=BAY_P + 0.05, reveal_o=None, kind='bay', lit=lit, temp=temp,
                                inner_g=bay_poly(uc, BAY_P, overlap=0.51, inset=BAY_SKIN - 0.01)))
            # front light
            Fb = G.Facade((X0, YF + BAY_P), (1, 0, 0), (0, 1, 0))
            G.wall_box(cutters, ('c', 'cut'), 'brick', Fb, uc - W_MAIN / 2, uc + W_MAIN / 2, z0, z1, -BAY_SKIN - 0.05, 0.3)
            window(Fb, uc, W_MAIN, z0, z1, lit, kind='bay', lintel=False, temp=temp)
            # the canted side lights (45 deg)
            for s in (-1, 1):
                a = Vector((X0 + uc + s * BAY_W / 2, YF, 0))
                b = Vector((X0 + uc + s * BAY_FRONT / 2, YF + BAY_P, 0))
                mid_ = (a + b) / 2
                t = (b - a).normalized() if s < 0 else (a - b).normalized()
                n = Vector((s * 0.7071, 0.7071, 0))
                Fs = G.Facade((mid_.x, mid_.y), t, n)
                G.wall_box(cutters, ('c', 'cut'), 'brick', Fs, -W_SIDE / 2, W_SIDE / 2, z0, z1, -BAY_SKIN - 0.08, 0.3)
                side_lit = 'full' if lit == 'full' else None
                window(Fs, 0.0, W_SIDE, z0, z1, side_lit, kind='bay', lintel=False, blinds_dark=(lit != 'full'), temp=temp,
                       dressing=(lit != 'full'))
        # gap windows (onto the fire escapes)
        for g, uc in enumerate(GAP_U):
            zg0, zg1 = ZF[k] + 0.60, ZF[k] + HEAD
            lit = 'full' if LIT_GAP.get(k, [False] * 5)[g] else None
            temp = random.choice(TEMPS)
            pocket(FRONT, uc, W_GAP, zg0, zg1, 'sash', lit, widen=0.20)
            pockets[-1]['temp'] = temp
            window(FRONT, uc, W_GAP, zg0, zg1, lit, temp=temp, sill=False, widen=0.20)

    # ---- left face: punched windows above the neighbour's roof (storeys 5, 6)
    for k in (5, 6):
        z0, z1 = ZF[k] + SILL, ZF[k] + HEAD
        for j, uc in enumerate(LEFT_WIN_U):
            lit = LIT_LEFT[k][j]
            temp = random.choice(TEMPS)
            pocket(LEFT, uc, W_MAIN, z0, z1, 'sash', lit)
            pockets[-1]['temp'] = temp
            window(LEFT, uc, W_MAIN, z0, z1, lit, temp=temp)

    cut_objs = cutters.finish(MAT)
    G.boolean(mass, cut_objs['c'], 'DIFFERENCE')
    bpy.data.objects.remove(cut_objs['c'])

    # ---- trims
    S = lambda prof, path, mat, part='trim': G.sweep(P, (part, 'feature'), mat, prof, path)
    left_path_low = [(X0, NB_8B83['y1'] + 0.02), (X0, YF), (X0 + FRONT_LOW_END - X0, YF)]
    # plinth (granite-like cast stone), 0.45 m, 5 cm out, sunk 0.15 m
    S([(0.0, ZG - 0.15), (0.05, ZG - 0.15), (0.05, ZG + 0.45), (0.0, ZG + 0.45)], left_path_low, 'stone', 'plinth')
    # the shop storey's belt cornice (fascia, bed mould, drip) under the bays' corbels
    zc = ZF[2]
    S([(0.0, zc - 1.05), (0.06, zc - 1.05), (0.06, zc - 0.85), (0.14, zc - 0.78), (0.30, zc - 0.78), (0.30, zc - 0.72),
       (0.0, zc - 0.70)], left_path_low, 'metal', 'belt')
    # left face stringcourses at storeys 5 and 6 sills (above the neighbour)
    for k in (5, 6):
        zsc = ZF[k] + SILL - 0.09
        S([(0.0, zsc - 0.12), (0.06, zsc - 0.12), (0.06, zsc - 0.002), (0.0, zsc - 0.002)], [(X0, YB), (X0, YF)], 'stone',
          'string')
    # main cornice (bracketed sheet metal), front + left
    prof = [(0.0, ZT - 1.25), (0.10, ZT - 1.25), (0.10, ZT - 0.80), (0.18, ZT - 0.80), (0.22, ZT - 0.70), (0.22, ZT - 0.48),
            (0.78, ZT - 0.48), (0.78, ZT - 0.24), (0.86, ZT - 0.16), (0.86, ZT - 0.0), (0.0, ZT - 0.0)]
    S(prof, [(X0, YB), (X0, YF), (X1, YF)], 'metal', 'cornice')
    # modillion brackets under the corona, every 0.55 m (0.9 m clear of the corner)
    for F, L_ in ((FRONT, X1 - X0), (LEFT, YF - YB)):
        u = 0.9
        while u < L_ - 0.3:
            G.wall_box(P, ('brackets', 'feature'), 'metal', F, u - 0.06, u + 0.06, ZT - 0.78, ZT - 0.482, 0.222, 0.70)
            u += 0.55
    # coping on the parapet (inner side of the cornice, all round)
    G.hring(P, ('coping', 'feature'), 'stone', X0, X1, YB, YF, 0.30, ZT - 0.08, ZT)

    # ---- fire escapes: a balcony per storey in each gap, ladders through hatches, a drop ladder under the lowest
    for g, uc in enumerate(GAP_U):
        bw, bd = 1.40, 0.85
        for k in range(2, 7):
            zp = ZF[k] + 0.60 - 0.06            # platform top just below the gap window's sill
            # platform with a hatch at its right end (0.45 x 0.5)
            def hatch(kk):     # the hatch the ladder from storey kk-1 comes up through: right end on odd storeys, left on even
                return (uc + bw / 2 - 0.55, uc + bw / 2 - 0.10) if kk % 2 else (uc - bw / 2 + 0.10, uc - bw / 2 + 0.55)
            ho0, ho1 = 0.15, 0.65
            if k == 2:
                plat = [(uc - bw / 2, 0.003, uc + bw / 2, bd)]
            else:
                hu0, hu1 = hatch(k)
                plat = [(uc - bw / 2, 0.003, hu0 - 0.001, bd), (hu0 + 0.001, 0.003, hu1 - 0.001, ho0 - 0.001),
                        (hu0 + 0.001, ho1 + 0.001, hu1 - 0.001, bd), (hu1 + 0.001, 0.003, uc + bw / 2, bd)]
                plat = [q for q in plat if q[2] - q[0] > 0.01]
            for a, o0, b, o1 in plat:
                G.wall_box(P, ('fireescape', 'feature'), 'steel', FRONT, a, b, zp - 0.05, zp, o0, o1)
            # rails: front and two sides, 1.0 m; balusters between top and bottom rails
            G.wall_box(P, ('fe_rail', 'feature'), 'steel', FRONT, uc - bw / 2, uc + bw / 2, zp + 0.96, zp + 1.0, bd - 0.04, bd)
            G.wall_box(P, ('fe_rail', 'feature'), 'steel', FRONT, uc - bw / 2, uc - bw / 2 + 0.04, zp + 0.96, zp + 1.0, 0.003,
                       bd - 0.043)
            G.wall_box(P, ('fe_rail', 'feature'), 'steel', FRONT, uc + bw / 2 - 0.04, uc + bw / 2, zp + 0.96, zp + 1.0, 0.003,
                       bd - 0.043)
            u = uc - bw / 2 + 0.02
            while u < uc + bw / 2 - 0.01:
                G.wall_box(P, ('fe_bal', 'feature'), 'steel', FRONT, u - 0.009, u + 0.009, zp + 0.003, zp + 0.957, bd - 0.03,
                           bd - 0.012)
                u += 0.115
            for su in (uc - bw / 2 + 0.02, uc + bw / 2 - 0.02):
                o = 0.12
                while o < bd - 0.06:
                    G.wall_box(P, ('fe_bal', 'feature'), 'steel', FRONT, su - 0.009, su + 0.009, zp + 0.003, zp + 0.957, o - 0.009,
                               o + 0.009)
                    o += 0.115
            # brackets under the platform (two, diagonal struts approximated as tapered boxes)
            for su in (uc - bw / 2 + 0.12, uc + bw / 2 - 0.12):
                G.wall_box(P, ('fe_brk', 'feature'), 'steel', FRONT, su - 0.025, su + 0.025, zp - 0.45, zp - 0.052, 0.003, 0.05)
                G.wall_box(P, ('fe_brk', 'feature'), 'steel', FRONT, su - 0.02, su + 0.02, zp - 0.10, zp - 0.052, 0.052, bd - 0.05)
            # the ladder up to the next platform, through its hatch
            if k < 6:
                zt_ = ZF[k + 1] + 0.60 - 0.06
                hu0, hu1 = hatch(k + 1)
                for lu in (hu0 + 0.06, hu1 - 0.06):
                    G.wall_box(P, ('fe_ladder', 'feature'), 'steel', FRONT, lu - 0.02, lu + 0.02, zp + 0.003, zt_ + 0.9,
                               (ho0 + ho1) / 2 + 0.10, (ho0 + ho1) / 2 + 0.14)
                r = zp + 0.30
                while r < zt_ + 0.8:
                    G.wall_box(P, ('fe_rung', 'feature'), 'steel', FRONT, hu0 + 0.082, hu1 - 0.082, r - 0.012, r + 0.012,
                               (ho0 + ho1) / 2 + 0.108, (ho0 + ho1) / 2 + 0.132)
                    r += 0.30
            if k == 2:
                # counterweighted drop ladder stowed under the lowest platform
                for lu in (uc - 0.25, uc + 0.05):
                    G.wall_box(P, ('fe_ladder', 'feature'), 'steel', FRONT, lu - 0.02, lu + 0.02, zp - 2.3, zp - 0.053, bd - 0.10,
                               bd - 0.06)
                r = zp - 2.1
                while r < zp - 0.2:
                    G.wall_box(P, ('fe_rung', 'feature'), 'steel', FRONT, uc - 0.228, uc + 0.028, r - 0.012, r + 0.012,
                               bd - 0.092, bd - 0.068)
                    r += 0.30
    # corbels: cast stone, tapering from the bay's footprint to 28 % of its projection, 0.65 m deep
    for uc, zb in corb:
        top = bay_poly(uc, BAY_P, overlap=0.0)
        top = [top[0], top[1], top[3], top[4]]
        small = [(X0 + uc + (x - X0 - uc) * 0.72, YF + (y - YF) * 0.28) for x, y in top]
        G.frustum(P, ('corbels', 'feature'), 'stone', small, zb - 0.65, top, zb - 0.0005)
    # roof: a hatch curb and a vent stack (below the parapet's top: the original's height)
    G.prism(P, ('roofitems', 'feature'), 'metal', [(40.0, YB + 3.0), (41.0, YB + 3.0), (41.0, YB + 4.0), (40.0, YB + 4.0)],
            Z_ROOF, Z_ROOF + 0.60)
    G.prism(P, ('roofitems', 'feature'), 'metal', [(31.0, YB + 3.0), (31.3, YB + 3.0), (31.3, YB + 3.3), (31.0, YB + 3.3)],
            Z_ROOF, ZT - 0.10)

    objs = P.finish(MAT)
    assign_mass_materials(mass, MAT, pockets)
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


def assign_mass_materials(mass, MAT, pockets):
    me = mass.data
    names = ['brick', 'brick_lot', 'rustic', 'bay', 'stone', 'roof', 'reveal', 'room_dark', 'ceil_dark', 'room_amber',
             'ceil_amber', 'shop_lit', 'shop_ceil', 'door'] + ['room_%d' % t for t in TEMPS] + ['ceil_%d' % t for t in TEMPS]
    me.materials.clear()
    for n in names:
        me.materials.append(MAT[n])
    idx = {n: i for i, n in enumerate(names)}

    def in_pocket(c, nrm):
        for p in pockets:
            F = p['F']
            d = c - Vector((F.p0.x, F.p0.y, 0))
            u, o = d.dot(F.t), d.dot(F.n)
            if p['u0'] <= u <= p['u1'] and p['z0'] <= c.z <= p['z1'] and p['o0'] <= o <= p['o1']:
                return p, u, o
        return None, 0, 0

    for poly in me.polygons:
        c = poly.center
        n = poly.normal
        p, u, o = in_pocket(c, n)
        if p is not None:
            lit, kind = p['lit'], p['kind']
            temp = p.get('temp', 2800)
            if kind == 'entry':
                m = 'stone' if abs(n.z) < 0.5 else ('stone' if n.z > 0 else 'ceil_dark')
                if o < p['o0'] + 0.01 and abs(n.z) < 0.5:
                    m = 'door'
            elif kind == 'bay' and not _inside_poly((c.x, c.y), p['inner_g']):
                m = 'bay'
            elif p['reveal_o'] is not None and o > p['reveal_o']:
                m = 'stone' if kind == 'shop' else 'brick'     # the reveal: the wall's own masonry
            else:
                if kind == 'shop':
                    m = ('shop_lit' if abs(n.z) < 0.5 else 'shop_ceil') if lit else ('room_dark' if abs(n.z) < 0.5 else 'ceil_dark')
                elif lit == 'amber':
                    m = 'room_amber' if abs(n.z) < 0.5 else 'ceil_amber'
                elif lit:
                    m = ('room_%d' if abs(n.z) < 0.5 else 'ceil_%d') % temp
                else:
                    m = 'room_dark' if abs(n.z) < 0.5 else 'ceil_dark'
            poly.material_index = idx[m]
            continue
        # outside any pocket
        if n.z > 0.9 and c.z < ZT - 0.5:
            m = 'roof'
        elif c.y > YF + 0.02:
            m = 'bay' if abs(n.z) < 0.05 else 'stone'      # the bays' walls; their corbels are cast stone
        elif abs(c.y - YF) < 0.01 and c.z < ZF[2] and n.y > 0.9:
            m = 'rustic'
        elif abs(c.y - YB) < 0.01 or abs(c.x - X1) < 0.01:
            m = 'brick_lot'
        else:
            m = 'brick'
        poly.material_index = idx[m]


def _on_bay_skin(c, p):
    """a face of the bay's own skin (the cut through the bay's walls: reveal of a bay light)"""
    return c.y > YF + 0.02 and not _inside_poly((c.x, c.y), p['inner'])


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
