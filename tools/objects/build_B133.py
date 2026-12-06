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
modillioned cornice, the texture's dentil band as a belt at 7.5 m, and the lit storeys lit in every bay. The west wall below
15.24 m is the party wall the neighbour B100 (8b83, kept as the original) stands against: plain brick, no windows, and the
bands stop square at the corner (no returns onto it); its bays start above B100's roof. The back and east sides are plain
lot-line brick; a flat roof inside a coped parapet; one recessed entry in the north wall's ground storey (spec 2: entries
recessed at street level).

v4 (the third review's defects): every lit room is its own (make_looks): lamp warmth 2500-3200 K, brightness x0.75-1.25,
a pendant, floor lamp or table lamp, its wallpaper (stripe, trellis, plain, with or without a dark wainscot), two pieces of
furniture in silhouette (sofa, armchair, bookcase, dresser, plant) and a picture or mirror, and its curtains (tied back,
half drawn, a sheer drawn across, a blind, none). The room's walls, ceiling and floor are lamp-lit (mats.room_surface: an
inverse-square pool round the lamp, the floor darker). The glow is amber in the night scene (the original's lit panes under
the game's vertex tint) and a warm pale yellow in the inspector, never G > R. Weathering: rain runoff under every sill and
sill band, soot under the cornice (alpha decals). The brick's streaks come in patches (no regular stripe at distance) and
its noise is periodic on the baked tile (mats.NB.noise), so the tile repeats with no seam.
Nothing the texture does not show: no fire escapes, no shopfront.

v5 (the fourth review's defects): the cornice dentils are solid blocks sunk into the frieze and the bed mould, on a shaded
recess, with a corner block, and the hood and belt dentils are built the same way. The brick is warmer, with less specular
(the night sky's blue). Runoff varies per ledge (runoff_runs). Lit-room furniture is lamp-lit (mats.lit_piece) and the
shades glow amber. The entry has panelled doors with brass hardware, a step and a casing. The roof is a membrane with laps,
under a sheet-metal coping. The back walls use the street brick. README.md has the details and the measurements."""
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
# the cornice (o out, z from the top): frieze, the dentil course's recess, the bed mould's soffit and fillet, a cyma, the
# modillions' backing, the corona's soffit and face, the cymatium. Edges in the trim's shade: the recess (2), the bed mould's
# soffit (3), the modillions' backing (6) and the corona's soffit (7)
CORNICE_PROF = [(0.0, ZT - 0.76), (0.10, ZT - 0.76), (0.10, ZT - 0.64), (0.10, ZT - 0.50), (0.24, ZT - 0.50), (0.24, ZT - 0.45),
                (0.28, ZT - 0.41), (0.28, ZT - 0.36), (0.68, ZT - 0.36), (0.68, ZT - 0.20), (0.75, ZT - 0.14), (0.75, ZT), (0.0, ZT)]
CORNICE_SHADE = {2: 'trim_shade', 3: 'trim_shade', 6: 'trim_shade', 7: 'trim_shade'}
HOOD_DENT = dict(w=0.07, pitch=0.13)
CORN_DENT = dict(w=0.10, pitch=0.16, gap=0.06, o0=0.093, o1=0.215, z0=-0.645, z1=-0.493)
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
# brightness per level: the game's vertex tint darkens the facade toward the top (linear (1.0, 0.88, 0.70) at the foot,
# (0.53, 0.45, 0.25) at the top), and GL's lit storeys measure about a third as bright at the sixth storey as at the second
# and third (lum.py, fields 1381 / 1387): GAIN_OF scales the night scene's lit rooms per level
GAIN_OF = {'lo': 0.5, 'hi': 0.155}
NIGHT_GLOW = 2.2            # the night scene's room glow at gain 1 (Cycles emission strength)
GLB_GLOW = 1.75              # the inspector's (the GLB's emission map, before its ACES tone mapping)

# each lit room is its own: lamp warmth, brightness, which lamp, wallpaper, curtains and furniture vary from window to window.
# The glow's colour (linear, R = 1) by lamp temperature. In the night scene it matches the original's lit panes under the game's
# warm vertex tint: amber, about (1, 0.8, 0.17) -- GL's top-storey panes measure sRGB (70, 67, 28) to (114, 101, 46). In the
# inspector (no tint, ACES) it keeps the texture's pale yellow-green look, (151, 169, 135) on (172, 177, 133) shown, but with
# red at least green: a warm pale yellow. Never G > R.
NIGHT_RGB = {2500: (1.0, 0.76, 0.06), 2700: (1.0, 0.82, 0.08), 2850: (1.0, 0.86, 0.10), 3000: (1.0, 0.90, 0.12),
             3200: (1.0, 0.94, 0.14)}    # blue held low: the glass and the frames add the night sky's blue on top
GLB_RGB = {2500: (1.0, 0.97, 0.28), 2700: (1.0, 0.98, 0.31), 2850: (1.0, 0.985, 0.34), 3000: (1.0, 0.99, 0.37),
           3200: (1.0, 0.995, 0.40)}    # saturated: the inspector's ACES tone mapping and its blue sky light pale it
# wallpapers: (paper, second colour, pattern, dado height as a fraction of the room)
PAPERS = [((222, 206, 168), (190, 170, 130), 'stripe', 0.0),     # cream stripe
          ((214, 190, 140), (176, 150, 104), 'damask', 0.0),     # ochre damask
          ((200, 196, 156), (150, 140, 104), 'plain', 0.34),     # sage, dark wainscot
          ((222, 190, 168), (186, 146, 126), 'stripe', 0.0),     # rose stripe
          ((232, 222, 194), (204, 188, 150), 'plain', 0.0),      # warm white
          ((206, 174, 122), (160, 128, 88), 'damask', 0.34)]     # gold damask, wainscot
FURNITURE = [('sofa', 'picture'), ('bookcase', 'armchair'), ('dresser', 'mirror'), ('plant', 'sofa'), ('bookcase', 'picture'),
             ('armchair', 'plant'), ('dresser', 'picture'), ('sofa', 'bookcase')]


def make_looks(n):
    """n lit rooms' looks, every one different: shuffled cycles over the lamps, papers, gains, curtains and furniture"""
    rnd = random.Random(1331)
    temps = [2500, 2700, 2850, 3000, 3200]
    kinds = ['pendant', 'floor', 'table']
    gains = [0.80, 1.18, 0.92, 1.05, 0.86, 1.25, 0.98, 1.10, 0.75, 1.0, 1.14]
    curtains = ['open', 'half', 'sheer', 'blind', 'open', 'none', 'half']
    order = [list(range(len(PAPERS))), list(range(len(FURNITURE)))]
    for o in order:
        rnd.shuffle(o)
    looks = []
    for i in range(n):
        pap = PAPERS[order[0][i % len(PAPERS)]]
        kind = kinds[(i + i // 3) % 3]
        looks.append(dict(i=i, temp=temps[(i * 2 + i // 5) % 5], gain=gains[i % len(gains)], kind=kind,
                          lamp_u=rnd.uniform(0.38, 0.62) if kind == 'pendant' else rnd.choice((0.22, 0.78)) if kind == 'floor'
                          else rnd.uniform(0.3, 0.7),
                          paper=pap, curtain=curtains[(i * 3) % len(curtains)],
                          furniture=FURNITURE[order[1][i % len(FURNITURE)]], seed=rnd.uniform(0, 10)))
    return looks


def norm(c):
    m = max(c)
    return tuple(v / m for v in c)


ENTRY_U, ENTRY_W, ENTRY_H, ENTRY_D = 7.96, 1.50, 2.70, 0.90   # north wall, the wall panel at U = 2

# v5 colours. Brick and mortar warmer (the night scene's sky adds blue on top); the lit rooms' furniture glow in the inspector
# (the albedo under a warm lamp colour), and the shades' glow, saturated so ACES keeps them warm
BRICK_RGB, MORTAR_RGB = (104, 84, 40), (76, 70, 50)      # the night scene's (west, back, east walls)
BRICK_GLB_RGB, MORTAR_GLB_RGB = (94, 66, 40), (72, 64, 50)  # the GLB's: the street brick as the inspector shows it
BRICK_N_RGB, MORTAR_N_RGB, BRICK_N_SPEC = (106, 98, 56), (86, 84, 66), 0.06
FURN_TINT, FURN_GLOW = (1.0, 0.80, 0.50), 1.5
SHADE_GLB = {2500: (1.0, 0.36, 0.05), 2700: (1.0, 0.40, 0.07), 2850: (1.0, 0.44, 0.08), 3000: (1.0, 0.48, 0.10),
             3200: (1.0, 0.52, 0.12)}
SHADE_GLB_STRENGTH = 1.25


def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def glow(mat, rgb, strength=1.0):
    """the GLB's glow colour for a lit material (linear, <= 1; export.py uses it as the emissive factor, at strength)"""
    g = dict(mat['gltf'].to_dict())
    g['emissive_glb'] = [min(1.0, v) for v in rgb]
    g['emissive_glb_strength'] = strength
    mat['gltf'] = g
    return mat


def metal(mat):
    """a metal: metallic 1 in Cycles and in the GLB (its base colour the metal's reflectance)"""
    mat.node_tree.nodes['Principled BSDF'].inputs['Metallic'].default_value = 1.0
    g = dict(mat['gltf'].to_dict())
    g['metallic'] = 1.0
    mat['gltf'] = g
    return mat


def bake_opts(mat, **kw):
    """export options for a material (export.py: bake_res, no_pbr): small or unseen surfaces bake small, so the GLB stays
    under its 3 MB"""
    g = dict(mat['gltf'].to_dict())
    g.update(kw)
    mat['gltf'] = g
    return mat


def materials(looks):
    """colours: the texture's own, under the street's warm vertex tint, raised to real albedos; weathered (brick mottled and
    streaked, paint dirty and chipped, runoff under the sills, soot under the cornice). Each lit room gets its own wall,
    ceiling, floor, curtain and lamp-shade materials from its look"""
    m = {}
    # v5: warmer and a little darker -- v4's (104, 64, 50) on (76, 66, 58), wet 0.35, read blue in game (B 30-32 against the
    # original's 19) and 1.11-1.18 bright on the west face: less blue in brick and mortar, and less wet sheen of the night sky
    m['brick'] = M.brick('B133_brick', M.srgb(BRICK_RGB), M.srgb(MORTAR_RGB), wet=0.12, grime=0.35, var=0.30,
                         mottle=0.15, spec=0.12)
    # the brick as the GLB shows it (no mesh uses it: export.py bakes it for 'brick' and 'brick_n' -- diffuse_from). The night
    # albedos stand in for the game's per-face light on the one texture: v6's night brick read violet (B/G 1.40-1.51 against
    # the original's 1.09-1.17) and 10-19 % dark on the west wall
    m['brick_glb'] = M.brick('B133_brick_glb', M.srgb(BRICK_GLB_RGB), M.srgb(MORTAR_GLB_RGB), wet=0.12, grime=0.35, var=0.30,
                             mottle=0.15, spec=0.22)
    m['brick_glb'].use_fake_user = True       # kept in the .blend for export.py
    bake_opts(m['brick'], diffuse_from='B133_brick_glb')                                                                  # wall (40, 32, 47)
    # the north wall: the same brick tuned for its own light -- in v5 it read violet and dark in game (unlit sRGB 27/21/26,
    # 0.81-0.86 against the original's neutral 28/25/25): greener, and a matte face that reflects less of the purple sky
    m['brick_n'] = M.brick('B133_brick_n', M.srgb(BRICK_N_RGB), M.srgb(MORTAR_N_RGB), wet=0.10, grime=0.35, var=0.30,
                           mottle=0.15, spec=BRICK_N_SPEC)
    m['brick_pier_n'] = M.brick('B133_brick_pier_n', M.srgb((60, 56, 46)), M.srgb((66, 62, 54)), wet=0.10, grime=0.3, var=0.25,
                                mottle=0.15, spec=BRICK_N_SPEC)                      # the north piers, likewise
    m['brick_pier'] = M.brick('B133_brick_pier', M.srgb((46, 38, 32)), M.srgb((56, 50, 44)), grime=0.3, var=0.25,
                              mottle=0.15)                                                             # piers (19, 18, 17)
    m['trim'] = M.paint('B133_trim', M.srgb((118, 110, 92)), rough=0.68, grime=0.45, chips=0.08, var=0.15, dirt=0.25,
                        under=M.srgb((64, 64, 62)))                                                   # bands (64, 63, 57)
    m['bay'] = M.paint('B133_baypaint', M.srgb((100, 98, 82)), rough=0.7, grime=0.45, chips=0.06, var=0.15, dirt=0.25,
                       under=M.srgb((60, 62, 60)))                                   # bay frames and rails (57-106 grey)
    m['bay_panel'] = M.paint('B133_baypanel', M.srgb((44, 66, 48)), rough=0.7, grime=0.4, chips=0.05, var=0.15,
                             dirt=0.2, under=M.srgb((70, 70, 66)))                   # the aprons' teal panels (8-16, 36-40, 41)
    m['frame'] = M.paint('B133_frame', M.srgb((90, 88, 72)), rough=0.7, grime=0.3, chips=0.1, var=0.15, dirt=0.2,
                         under=M.srgb((110, 100, 80)))
    m['trim_hi'] = M.paint('B133_trim_hi', M.srgb((132, 124, 106)), rough=0.5, grime=0.35, chips=0.06, var=0.12, dirt=0.2,
                           under=M.srgb((64, 64, 62)))       # the dentils' faces: the trim where it catches the light
    m['trim_top'] = M.paint('B133_trim_top', M.srgb((50, 46, 39)), rough=0.85, grime=0.5, var=0.15, dirt=0.35,
                            under=M.srgb((40, 40, 38)))      # ledge tops: the wash where soot and grit settle
    m['trim_shade'] = M.paint('B133_trim_shade', M.srgb((68, 62, 51)), rough=0.6, grime=0.2, var=0.10, dirt=0.15,
                              under=M.srgb((50, 50, 48)))     # the recess behind a dentil row: the trim in its own shade
    m['door'] = M.paint('B133_door', M.srgb((44, 70, 56)), rough=0.4, grime=0.25, chips=0.04, var=0.10, dirt=0.15,
                        under=M.srgb((96, 76, 56)))           # the entry doors: deep green enamel, worn at the edges
    m['door_lite'] = M.plain('B133_door_lite', M.srgb((26, 30, 32)), 0.1)          # the doors' glazed panels: a dark hall
    m['brass'] = metal(M.plain('B133_brass', M.srgb((196, 158, 92)), 0.38))       # knob, escutcheon, kick plates, mail slot
    m['step'] = M.stone('B133_step', M.srgb((128, 124, 116)), wet=0.2, grime=0.3, scale=5.0)   # the threshold's stone step
    m['coping'] = M.paint('B133_coping', M.srgb((126, 126, 120)), rough=0.4, grime=0.4, var=0.12, dirt=0.3,
                          under=M.srgb((90, 90, 86)))         # the parapet's sheet-metal coping
    m['glass'] = M.glass('B133_glass', spec_level=0.03, ior=1.02)
    m['roof'] = M.membrane('B133_roof')        # granulated bitumen cap sheet, laps every 1 m
    m['room_dark'] = M.plain('B133_room_dark', M.srgb((52, 48, 42)), 0.9)     # unlit rooms: plaster in the street's light
    m['ceil_dark'] = M.plain('B133_ceil_dark', M.srgb((60, 56, 50)), 0.9)
    m['curtain_dark'] = M.curtain('B133_curtain_dark', M.srgb((52, 44, 36)))
    m['blind_dark'] = M.plain('B133_blind_dark', M.srgb((58, 54, 46)), 0.6)
    m['furn_wood'] = M.lit_piece('B133_furn_wood', M.srgb((70, 46, 30)), 'wood', FURN_TINT, 0.35, c2=M.srgb((40, 26, 16)))
    # (the dark rooms' furniture: grained wood, only the street's faint light on it)
    m['furn_red'] = M.plain('B133_furn_red', M.srgb((70, 26, 22)), 0.8, sheen=0.4)
    m['furn_green'] = M.plain('B133_furn_green', M.srgb((34, 48, 32)), 0.8, sheen=0.4)
    m['furn_books'] = M.books('B133_furn_books')
    m['furn_leaf'] = M.plain('B133_furn_leaf', M.srgb((28, 46, 22)), 0.7)
    # lit rooms' furniture: grain, weave and leaf under the lamp (mats.lit_piece; v4's were flat black in the inspector)
    m['furn_wood_lit'] = M.lit_piece('B133_furn_wood_lit', M.srgb((84, 56, 36)), 'wood', FURN_TINT, FURN_GLOW,
                                     c2=M.srgb((52, 32, 20)))
    m['furn_red_lit'] = M.lit_piece('B133_furn_red_lit', M.srgb((104, 40, 34)), 'fabric', FURN_TINT, FURN_GLOW)
    m['furn_green_lit'] = M.lit_piece('B133_furn_green_lit', M.srgb((64, 92, 60)), 'fabric', FURN_TINT, FURN_GLOW)
    m['furn_leaf_lit'] = M.lit_piece('B133_furn_leaf_lit', M.srgb((50, 84, 38)), 'leaf', FURN_TINT, FURN_GLOW,
                                     c2=M.srgb((22, 40, 16)))
    m['furn_books_lit'] = M.books('B133_furn_books_lit', FURN_TINT, FURN_GLOW)
    m['furn_canvas_lit'] = M.lit_piece('B133_furn_canvas_lit', M.srgb((150, 120, 84)), 'canvas', FURN_TINT, FURN_GLOW * 1.2)
    m['mirror_lit'] = M.lit_piece('B133_mirror_lit', M.srgb((150, 128, 96)), 'mirror', FURN_TINT, FURN_GLOW * 1.3,
                                  c2=M.srgb((90, 76, 56)))
    m['vestibule'] = M.stone('B133_vestibule', M.srgb((86, 80, 70)), wet=0.15, grime=0.75, scale=4.0)   # the entry's
    # recess: cast-stone reveals and soffit, grimed and streaked (v5: a flat colour); its floor the step's stone
    m['soot'] = M.decal('B133_soot', M.srgb((18, 15, 13)), 'soot', amount=1.0)
    # two runoffs: fine dense streaks, and sparse heavier ones in patches; each stain takes one, its own length, density and
    # start along the texture (decal_runs), and some ledges none -- v4's one fringe under every belt read as a pattern
    m['runoff'] = M.decal('B133_runoff', M.srgb((24, 22, 18)), 'runoff', amount=0.9, density=11.0, patchy=0.5, seed=0.0)
    m['runoff2'] = M.decal('B133_runoff2', M.srgb((22, 20, 16)), 'runoff', amount=1.0, density=5.0, patchy=0.9, seed=3.7)
    for L in looks:
        i, g = L['i'], L['gain']
        paper, paper2, pattern, dado = L['paper']
        pl, pl2 = M.srgb(paper), M.srgb(paper2)
        # a surface's lamp colour: the glow colour over the square root of its albedo, so the glow lands on the target and
        # the surface's own tone still partly shows. Fabric, shades and the point light take the glow colour itself
        def lamp(alb, table):
            return norm([c / max(a_, 1e-3) ** 0.5 for c, a_ in zip(table[L['temp']], alb)])
        night, glb = NIGHT_RGB[L['temp']], GLB_RGB[L['temp']]
        c_ceil, c_floor = M.srgb((236, 230, 212)), M.srgb((70, 46, 30))
        ns, gs = NIGHT_GLOW * g, GLB_GLOW * (0.85 + 0.3 * (g - 0.75) / 0.5)
        u, kind = L['lamp_u'], L['kind']
        # the lamp's spot on each surface, and its reach: a pendant lights the ceiling and the upper wall round it, a floor
        # lamp a pool on the wall at one side, a table lamp a low pool over the furniture
        wall_spot, wall_r = {'pendant': ((u, 0.86), 1.05), 'floor': ((u, 0.62), 0.75), 'table': ((u, 0.40), 0.65)}[kind]
        ceil_spot, ceil_r, ceil_k = {'pendant': ((u, 0.55), 0.55, 1.4), 'floor': ((u, 0.25), 0.9, 0.55),
                                     'table': ((u, 0.2), 1.2, 0.35)}[kind]
        floor_spot = (u, 0.45 if kind == 'pendant' else 0.2)
        lev = 'hi' if L['level'] == 'hi' else 'lo'
        k = GAIN_OF[lev]
        m['rwall_%d' % i] = M.room_surface('B133_rwall_%02d' % i, 'wall', pl, pl2, lamp(pl, NIGHT_RGB), wall_spot, wall_r,
                                           ns * k, lamp(pl, GLB_RGB), gs,
                                           size=(3.0, 2.5), ambient=0.10, pattern=pattern, dado=dado, seed=L['seed'])
        m['rceil_%d' % i] = M.room_surface('B133_rceil_%02d' % i, 'ceil', c_ceil, M.srgb((220, 212, 190)),
                                           lamp(c_ceil, NIGHT_RGB), ceil_spot, ceil_r, ns * k * ceil_k, lamp(c_ceil, GLB_RGB),
                                           gs * ceil_k, size=(3.0, 0.8),
                                           ambient=0.12)
        m['rfloor_%d' % i] = M.room_surface('B133_rfloor_%02d' % i, 'floor', c_floor, M.srgb((56, 36, 24)),
                                            lamp(c_floor, NIGHT_RGB), floor_spot, 0.9, ns * k * 0.6, lamp(c_floor, GLB_RGB),
                                            gs * 0.5, size=(3.0, 0.8),
                                            ambient=0.2, pattern='boards')
        # lit fabric and blinds glow with the lamp behind them (translucent) and stay dark to the street's light: a low albedo,
        # or the night sky lights a cream curtain pale blue-grey (v4's first render)
        sheer = L['curtain'] == 'sheer'
        fglb = (glb[0], glb[1] * 0.99, glb[2] * 0.6)     # seen through the glass, whose sheen adds the inspector's sky blue
        fab = M.srgb((214, 186, 130) if not sheer else (236, 214, 160))
        cs = NIGHT_GLOW * g * k * (0.42 if sheer else 0.30)
        # the glow bakes through the fabric's folds and weave (M.glow_tex; v6's flat emissive read as flat pale planes): the
        # GLB strength puts the fold crests near v6's flat level, (albedo ~0.16) x tint x strength
        m['curtain_%d' % i] = M.glow_tex(M.curtain('B133_curtain_%02d' % i, tuple(v * 0.3 for v in fab), strength=cs / 0.3,
                                                   light=night), fglb, min(5.6, (0.55 if sheer else 0.35) * gs / 0.16))
        # the side lights' curtains: drawn, the lamp further off -- dimmer
        m['scurtain_%d' % i] = M.glow_tex(M.curtain('B133_scurtain_%02d' % i, tuple(v * 0.3 for v in M.srgb((214, 186, 130))),
                                                    strength=NIGHT_GLOW * g * k * 0.14 / 0.3, light=night), fglb,
                                          min(5.6, 0.22 * gs / 0.16))
        # a roller blind of slatted fabric tape, lit from behind
        m['blind_%d' % i] = M.glow_tex(M.blind('B133_blind_%02d' % i, tuple(v * 0.3 for v in M.srgb((226, 214, 180))), night,
                                               NIGHT_GLOW * g * k * 0.18 / 0.2), fglb, min(5.6, 0.5 * gs / 0.2))
        # the shade glows warm with the bulb inside it (v4: a flat grey-white in the inspector, ACES washing out a pale yellow)
        # a linen shade: its weave and the bulb's glow through it (night: the lamp's colour; inspector: warm amber)
        m['shade_%d' % i] = M.lit_piece('B133_shade_%02d' % i, M.srgb((206, 178, 128)), 'fabric', SHADE_GLB[L['temp']],
                                        SHADE_GLB_STRENGTH / 0.5, night=(night, 1.8 * g * k / 0.5))
        bake_opts(m['shade_%d' % i], bake_res=128)
        L['night'], L['glb'] = night, glb
        for key in ('rceil_%d' % i, 'rfloor_%d' % i):
            bake_opts(m[key], bake_res=64, no_pbr=True)
    bake_opts(m['furn_books'], bake_res=128, no_pbr=True)
    bake_opts(m['furn_books_lit'], bake_res=128, no_pbr=True)
    bake_opts(m['roof'], bake_res=512)                         # the roof deck and the parapet's inner faces (flashing)
    bake_opts(m['trim_shade'], bake_res=128, no_pbr=True)
    bake_opts(m['trim_top'], bake_res=128, no_pbr=True)
    bake_opts(m['trim_hi'], bake_res=256, no_pbr=True)
    bake_opts(m['coping'], bake_res=256, no_pbr=True)
    bake_opts(m['step'], bake_res=256, no_pbr=True)
    bake_opts(m['vestibule'], bake_res=256, no_pbr=True)
    # the north wall's and piers' own tuning is for the night scene only, standing in for the game's per-face light (the same
    # texture reads (28, 25, 25) on the north face and (22, 17, 19) on the west in game); the GLB shows the one street brick
    bake_opts(m['brick_n'], pbr_from='B133_brick', diffuse_from='B133_brick_glb')
    bake_opts(m['brick_pier_n'], pbr_from='B133_brick_pier', diffuse_from='B133_brick_pier')
    for key in ('brick_pier', 'brick_pier_n'):                 # the piers are 0.45 m wide: half the walls' resolution
        bake_opts(m[key], bake_res=512)
    bake_opts(m['door'], bake_res=256)
    for key in ('soot', 'runoff', 'runoff2'):
        bake_opts(m[key], bake_res=128)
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
    bays = [(NORTH, uc, B, ZG - 0.15, range(6)) for uc, B in N_BAY_SPEC]
    bays += [(WEST, uc, B, ZG + W_BAY_Z0 + 0.05, range(4, 6)) for uc, B in W_BAY_SPEC]
    lit_rooms = [(bi, k) for bi, bay in enumerate(bays) for k in bay[4] if (k + 1) in LIT_STOREYS]
    looks = make_looks(len(lit_rooms))
    look_of = {}
    for L, (bi, k) in zip(looks, lit_rooms):
        L['level'] = 'hi' if k + 1 == 6 else 'lo'
        if bays[bi][0] is WEST:
            # the west top-storey rooms: sheers drawn across every light, glowing evenly -- the original's lit lights fill
            # about as much of the face as our glass, and its far view (f1150) reads as a lit band; v6's part-covered
            # panes averaged 55 % dark at that distance
            L['curtain'], L['side_sheer'] = 'sheer', True
        look_of[(bi, k)] = L
    MAT = materials(looks)
    P = G.Parts(OID, coll)
    base = G.Parts(OID + 'cut', coll)
    add = G.Parts(OID + 'add', coll)
    cutters = G.Parts(OID + 'cutters', coll)
    rooms = []       # bay rooms, for the materials and their UVs
    lights = []
    decals = []      # (part, facade, u0, u1, z0, z1): the stains, for their UVs

    # ---- the mass (a 0.15 m footing below the pavement) to the roof deck, the parapet unioned on
    G.prism(base, ('mass', 'wall'), 'brick', [(X0, YB), (X1, YB), (X1, YF), (X0, YF)], ZG - 0.15, Z_ROOF)
    G.hring(add, ('add', 'wall'), 'brick', X0, X1, YB, YF, 0.30, Z_ROOF - 0.10, ZT - 0.06)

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
    for bi, (F, uc, B, zb, storeys) in enumerate(bays):
        pts = bay_outline(uc, B)
        inner = inner_outline(pts, SKIN)
        room_uo = [(inner[0][0], -ROOM_BACK)] + inner + [(inner[-1][0], -ROOM_BACK)]
        room_poly = [W2(F, u, o) for u, o in room_uo]
        frames = facet_frames(F, pts)
        for k in storeys:
            f = SF[k]
            z0, z1 = f + GZ0, f + GZ1
            lit = (k + 1) in LIT_STOREYS
            look = look_of.get((bi, k))
            zr0, zr1 = z0 - 0.25, z1 + 0.30
            G.prism(cutters, ('c', 'cut'), 'brick', room_poly, zr0, zr1)
            rooms.append(dict(z0=zr0 - 0.002, z1=zr1 + 0.002, lit=lit, look=look, F=F, u0=inner[0][0], u1=inner[-1][0],
                              o0=-ROOM_BACK, o1=B['p'] - SKIN, zr0=zr0, zr1=zr1,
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
            # (the lamp's u in the room's 0..1 across maps onto the front frame: the room spans inner[0] .. inner[-1])
            dress(P, frames[2][0], -(B['p'] + ROOM_BACK), -SKIN, min(frames[2][1] / 2, 0.92), zr0, zr1, look, lights,
                  (inner[0][0] - uc, inner[-1][0] - uc))
            # the bay's side lights of a lit room: drawn curtains (lit from behind) over most of each, as bay rooms have --
            # the side lights look into the room's dim corners, and with them all open the lit storey glowed half again as
            # bright as the original's narrower lights over the wall (lum.py west_storey6, v4's first render)
            if look is not None:
                for fi, (Ff, L) in enumerate(frames):
                    if fi == 2:
                        continue
                    # north bays: the side lights' curtains tied back, so the lit room shows through them as the original's
                    # lit windows read on this oblique face (v5: 1.2 % lit pixels against 3.4-7 %); west bays keep v5's
                    a0, a1 = -L / 2 + 0.06, L / 2 - 0.06
                    if look.get('side_sheer'):     # west top storey: a sheer across the whole side light, lit like the front
                        G.wall_box(P, ('curtains', 'feature'), 'curtain_%d' % look['i'], Ff, a0 + 0.003, a1 - 0.003,
                                   z0 + 0.02, z1 - 0.02, -SKIN - 0.035, -SKIN - 0.008)
                        continue
                    cov = random.uniform(0.15, 0.28)     # tied back: the lit room shows through
                    a0, a1 = (a1 - (a1 - a0) * cov, a1) if fi < 2 else (a0, a0 + (a1 - a0) * cov)
                    G.wall_box(P, ('curtains', 'feature'), 'scurtain_%d' % look['i'], Ff, a0, a1, z0 + 0.02, z1 - 0.02,
                               -SKIN - 0.035, -SKIN - 0.008)
            # rain runoff below the sill on every facet, over the apron panel (0.015 m proud), down to the hood below
            below = SF[k - 1] + HOOD1 if k > storeys[0] else zb
            for Ff, L in frames:
                decals += runoff_runs(Ff, -L / 2 + 0.03, L / 2 - 0.03, f + SILL0, f + SILL0 - below - 0.03, 0.016, 0.022,
                                      whole=True)
            # the sill ledge and the dentil hood, swept round the bay
            path = path_on(F, pts)
            G.sweep(P, ('sills', 'feature'), 'trim', [(0.0, f + SILL0), (0.06, f + SILL0), (0.06, f + SILL1 - 0.012),
                                                      (0.0, f + SILL1)], path, edge_mats={2: 'trim_top'})   # grimed top
            prof, em = hood_prof(f)
            G.sweep(P, ('hoods', 'feature'), 'trim', prof, path, edge_mats=em)
            bay_dentils(P, frames, f)
        # the aprons: a teal panel on every facet in each solid band of the bay (between a hood and the next sill, and the
        # dentil belt), inset 0.10 m (the texture's teal strips in the grey bay bands)
        solid, start = [], zb
        for k in storeys:
            solid.append((start, SF[k] + SILL0))
            start = SF[k] + HOOD1
        solid.append((start, Z_CORN0))
        bz0, bz1 = F_BELT + HOOD0 - (HOOD1 - HOOD0), F_BELT + HOOD1     # the two dentil courses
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
        for Ff, L in frames:              # soot under the cornice, over the top apron panel (0.015 m proud)
            decals.append(('decal_soot', Ff, -L / 2 + 0.03, L / 2 - 0.03, SF[5] + HOOD1 + 0.004, Z_CORN0 - 0.003,
                           0.016, 0.022, 'soot', 1.0))
        if zb < F_BELT + HOOD0:           # the dentil belt round the bay (north bays; the west ones start higher)
            f = F_BELT
            prof, em = hood_prof(f)
            G.sweep(P, ('belt', 'feature'), 'trim', prof, path_on(F, pts), edge_mats=em)
            bay_dentils(P, frames, f)
            prof, em = hood_prof(f, belt_mirror(f))          # the seam's second course, upside down
            G.sweep(P, ('belt_lo', 'feature'), 'trim', prof, path_on(F, pts), edge_mats=em)
            bay_dentils(P, frames, f, belt_mirror(f))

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
    entry_doors(P, eu0 + 0.104, eu1 - 0.104, ZG + 0.124, dz1 - 0.042)
    # a stone step at the threshold, and a cast-stone casing round the opening on the wall: jambs and a head under the band
    G.wall_box(P, ('step', 'feature'), 'step', NORTH, eu0 + 0.002, eu1 - 0.002, ZG + 0.012, ZG + 0.115, -ENTRY_D + 0.101,
               -ENTRY_D + 0.36)
    for a_, b_ in ((eu0 - 0.14, eu0), (eu1, eu1 + 0.14)):
        G.wall_box(P, ('doorcase', 'feature'), 'trim', NORTH, a_, b_, ZG + 0.005, ez1 + 0.10, 0.0, 0.06)
    G.wall_box(P, ('doorhead', 'feature'), 'trim', NORTH, eu0 - 0.20, eu1 + 0.20, ez1 + 0.10, ez1 + 0.26, 0.0, 0.10)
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
            G.wall_box(P, ('piers', 'trim'), 'brick_pier_n' if F is NORTH else 'brick_pier', F, u0, u1, zp0, Z_CORN0, 0.0, PIER_P)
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
    # the texture's mirror seam at 7.62 m shows two dentil courses: the belt and, below it, the same course upside down
    runs.append((None, F_BELT, HOOD0, HOOD1, 0.10, 'mirror'))
    for k, f, zb0, zb1, bo, belt in runs:
        mir = belt_mirror(f) if belt == 'mirror' else None
        bp = 'bands_lo' if mir is not None else 'bands' 
        upper = f + GZ0 >= ZG + W_BAY_Z0
        # a weathered wash: the top slopes 3 cm down to the front edge, grimed (v5's flat top caught the sky as a bright sliver at
        # grazing views)
        prof, em = [(0.0, f + zb0), (bo, f + zb0), (bo, f + zb1 - 0.03), (0.0, f + zb1)], {2: 'trim_top'}   # grimed top
        if belt:
            prof, em = hood_prof(f, mir)
        if upper:
            # above B100's roof the band turns the corner and runs on along the west wall (the corner piece is swept round)
            west_end = w_pan[0][1]
            spans = [(WEST, 0.0, west_end, None)]       # (facade, u0, u1, extra)
            G.sweep(P, ('bands', 'feature'), 'trim', prof, [W2(WEST, west_end, 0.0), (X0, YF), W2(NORTH, n_pan[0][1], 0.0)],
                    edge_mats=em)
        else:
            # below it the west wall is B100's party wall (owner decision): the band stops square at the corner, no return
            spans = []
            G.sweep(P, (bp, 'feature'), 'trim', prof, [(X0, YF), W2(NORTH, n_pan[0][1], 0.0)], edge_mats=em)
        spans.append((NORTH, 0.0, n_pan[0][1], None))
        for a, b in n_pan[1:]:
            if k == 0 and zb1 < 1.0 and a < ENTRY_U < b:     # the sill band breaks for the entry, its ends inside the casing
                cuts = [(a, eu0 - 0.07), (eu1 + 0.07, b)]
            elif f + zb0 < CHEV_Z and a < CHEV_U < b:
                # the chevron hoarding's board meets the wall here on a slant: the course dies into it flush on both sides
                spans += [(NORTH, a, CHEV_U, 'box_to_board'), (NORTH, CHEV_U, b, 'box_from_board')]
                continue
            else:
                cuts = [(a, b)]
            for c0, c1 in cuts:
                spans.append((NORTH, c0, c1, 'box'))
        if upper:
            spans += [(WEST, a, b, 'box') for a, b in w_pan[1:]]
        for F, c0, c1, kind in spans:
            if kind and kind.startswith('box'):
                band_run(P, prof, em, F, c0, c1, kind, bp)
            if not belt and zb0 < 1.0:
                # rain runoff from the sill band down the brick, to the band below
                floor_ = max([ZG + 0.05] + [SF[j] + HOOD1 for j in range(6) if SF[j] + HOOD1 < f + zb0] +
                             ([F_BELT + HOOD1] if F_BELT + HOOD1 < f + zb0 else []))
                # stains run up to the board's cut (their 1 cm inner margin taken back), elsewhere 2 cm short of the ends
                d0 = board_x(YF + 0.001) - X0 + 0.0015 - 0.01 if kind == 'box_from_board' else c0 + 0.02
                d1 = board_x(YF + 0.007) - X0 - BOARD_T - 0.0015 + 0.01 if kind == 'box_to_board' else c1 - 0.02
                decals += runoff_runs(F, d0, d1, f + zb0, f + zb0 - floor_ - 0.03, 0.001, 0.007)
            if belt:
                run_dentils(P, F, c0 + (0.12 if c0 < 0.01 else 0.04), c1 - 0.04, f, mir)

    # ---- cornice (sheet metal, 0.75 m out): fascia, dentils, bed mould, modillions under the corona, cymatium; west and north
    # v5: the dentil course rebuilt. v4's 6 cm blocks stood on the frieze (their backs coplanar with it, their tops 2 mm
    # under the bed mould) and, facing the street with the frieze behind them in the same light, showed only as their lit side
    # faces: dashes and slivers. Now: solid 10 x 15 x 12 cm blocks every 16 cm, each sunk 7 mm into the frieze behind and
    # 7 mm into the bed mould above (no coplanar faces), a corner block where the faces meet, the bed mould's fillet
    # overhanging them by 2.5 cm, and the recess behind them, the bed mould's soffit and the corona's soffit in the trim's
    # shade (trim_shade), the blocks' faces in the trim's light (trim_hi): the inspector has no shadows, so the blocks read
    # light against a darker ground, as they do in daylight
    prof = CORNICE_PROF
    G.sweep(P, ('cornice', 'feature'), 'trim', prof, [(X0, YB), (X0, YF), (X1, YF)], edge_mats=CORNICE_SHADE)
    cd = CORN_DENT
    zt0, zt1 = ZT + cd['z0'], ZT + cd['z1']
    # the corner block: the square where the two rows' depths cross, outside the north-west corner
    c0_ = Vector((X0 - (cd['o0'] + cd['o1']) / 2, YF + (cd['o0'] + cd['o1']) / 2, (zt0 + zt1) / 2))
    G.obox(P, ('corn_dentils', 'feature'), 'trim_hi', c0_, (1, 0, 0), (0, 1, 0), cd['o1'] - cd['o0'], zt1 - zt0,
           cd['o1'] - cd['o0'])
    for F, L_face in ((NORTH, L_N), (WEST, L_W)):
        u0 = -cd['o0'] + cd['gap']          # the first block one gap clear of the corner block
        n = int((L_face - 0.03 - u0 - cd['w']) / cd['pitch'])
        for j in range(n + 1):
            a = u0 + j * cd['pitch']
            G.wall_box(P, ('corn_dentils', 'feature'), 'trim_hi', F, a, a + cd['w'], zt0, zt1, cd['o0'], cd['o1'])
            # a modillion over every fourth block, centred on it, clear of the corner and the far end
            uc = a + cd['w'] / 2
            if j % 4 == 2 and 0.3 < uc < L_face - 0.4:
                G.wall_box(P, ('modillions', 'feature'), 'trim', F, uc - 0.07, uc + 0.07, ZT - 0.47, ZT - 0.353, 0.273, 0.62)
    # the parapet's sheet-metal coping: sits on the parapet, 5 cm over its inner face (the roof side) and 3 cm out over the
    # back and east walls (a drip edge, so no coping face lies in a wall's plane)
    G.hring(P, ('coping', 'feature'), 'coping', X0, X1 + 0.03, YB - 0.03, YF, 0.35, ZT - 0.06, ZT)

    # ---- soot under the cornice: on the brick panels down to the top head band, on the piers' faces 1.4 m down
    top_band = SF[5] + HOOD1
    for F, pans in ((NORTH, n_pan), (WEST, w_pan)):
        for a, b in pans:
            decals.append(('decal_soot', F, a + 0.005, b - 0.005, top_band + 0.004, Z_CORN0 - 0.003, 0.001, 0.007, 'soot', 1.0))
    for F, u0, u1 in piers:
        decals.append(('decal_soot', F, u0 + 0.004, u1 - 0.004, Z_CORN0 - 1.4, Z_CORN0 - 0.003, PIER_P + 0.001,
                       PIER_P + 0.007, 'soot', 1.0))
    for part, F, u0, u1, z0, z1, o0, o1, mat, _ in decals:
        G.wall_box(P, (part, 'feature'), mat, F, u0, u1, z0, z1, o0, o1)

    P.finish(MAT)
    assign_mass_materials(mass, MAT, rooms, entry, looks)
    add_lights(coll, lights)
    context_pieces(ctx)
    for o in list(coll.objects):
        if o.name.startswith(OID + 'cut') or o.name.startswith(OID + 'add'):
            bpy.data.objects.remove(o)
    uv_world(coll)
    uv_rooms(mass, rooms)
    for part in ('decal_soot', 'decal_runoff'):
        uv_decals(bpy.data.objects[OID + '_' + part], [d for d in decals if d[0] == part])
    sc['oid'] = OID
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    bpy.context.preferences.filepaths.save_version = 0      # no .blend1 backups beside the object
    bpy.ops.wm.save_as_mainfile(filepath=OUT, compress=True)
    print('BUILD_DONE', OUT, sum(len(o.data.polygons) for o in coll.objects if o.type == 'MESH'), 'faces', len(lights), 'lights')


def entry_doors(P, u0, u1, z0, z1):
    """the entry's pair of panelled doors in the frame's opening u0..u1, z0..z1 (north wall, at the back of the recess): each
    leaf a frame of stiles and rails (11 cm, the bottom rail 24 cm, a lock rail at 0.95-1.07 m), a sunk raised panel below and a
    glazed lite above, a brass kick plate; the left leaf a knob and escutcheon, the right a mail slot. Parts that meet are sunk
    into each other (no shared faces)"""
    F, D = NORTH, ENTRY_D
    o_back, o_face = -D + 0.03, -D + 0.08          # the stiles' depth
    gap = 0.006
    wl = (u1 - u0 - gap) / 2
    for side, (a, b) in enumerate(((u0, u0 + wl), (u1 - wl, u1))):
        G.ring(P, ('doorleaf', 'feature'), 'door', F, a, b, z0, z1, 0.11, o_back, o_face)
        ia, ib = a + 0.11, b - 0.11
        for r0, r1 in ((0.108, 0.24), (0.95, 1.07)):                     # the bottom rail's upper part, the lock rail
            G.wall_box(P, ('doorrails', 'feature'), 'door', F, ia - 0.002, ib + 0.002, z0 + r0, z0 + r1, o_back + 0.004,
                       o_face - 0.002)
        # the lower panel, sunk 1.5 cm behind the stiles' face, its raised field 4 cm in from the edges
        G.wall_box(P, ('doorpanels', 'feature'), 'door', F, ia - 0.002, ib + 0.002, z0 + 0.238, z0 + 0.952, o_back + 0.008,
                   o_face - 0.015)
        G.wall_box(P, ('doorfields', 'feature'), 'door', F, ia + 0.04, ib - 0.04, z0 + 0.28, z0 + 0.91, o_face - 0.016,
                   o_face - 0.006)
        # the glazed lite above the lock rail: the dark hall behind
        G.wall_box(P, ('doorpanels', 'feature'), 'door_lite', F, ia - 0.002, ib + 0.002, z0 + 1.068, z1 - 0.108,
                   o_back + 0.012, o_face - 0.02)
        G.wall_box(P, ('glass', 'feature'), 'glass', F, ia - 0.002, ib + 0.002, z0 + 1.068, z1 - 0.108, o_face - 0.017,
                   o_face - 0.012)                                       # the lite's glass, in front of the dark hall
        G.wall_box(P, ('doorhw', 'feature'), 'brass', F, a + 0.02, b - 0.02, z0 + 0.012, z0 + 0.22, o_face - 0.001,
                   o_face + 0.003)                                        # kick plate
        if side == 0:      # the active leaf: escutcheon and knob on its meeting stile
            uk = b - 0.055
            G.wall_box(P, ('doorhw', 'feature'), 'brass', F, uk - 0.024, uk + 0.024, z0 + 0.86, z0 + 1.10, o_face - 0.001,
                       o_face + 0.007)
            G.wall_box(P, ('doorknobs', 'feature'), 'brass', F, uk - 0.027, uk + 0.027, z0 + 0.93, z0 + 0.985,
                       o_face + 0.006, o_face + 0.065)
            G.wall_box(P, ('doorknobs', 'feature'), 'brass', F, uk - 0.012, uk + 0.012, z0 + 1.03, z0 + 1.054,
                       o_face + 0.006, o_face + 0.02)                    # the deadbolt's thumb turn
        else:              # the mail slot on the lock rail
            uc = (a + b) / 2
            G.wall_box(P, ('doorhw', 'feature'), 'brass', F, uc - 0.15, uc + 0.15, z0 + 0.975, z0 + 1.045, o_face - 0.003,
                       o_face + 0.004)
            G.wall_box(P, ('doorknobs', 'feature'), 'door_lite', F, uc - 0.12, uc + 0.12, z0 + 0.997, z0 + 1.023,
                       o_face + 0.003, o_face + 0.006)


RUN_RND = random.Random(5150)


def runoff_runs(F, u0, u1, ztop, room, o0, o1, whole=False):
    """rain runoff under a ledge at ztop on F, u0..u1, with `room` metres of wall below it: broken into stains of their own
    length (0.5-2.2 m, or one stain for a bay facet: whole), each with its own height (0.22-0.95 m), runoff texture (dense
    fine streaks or sparse heavy ones in patches) and density (u scale 0.6-1.5); about a quarter of the stretches are left
    clean. Records: (part, F, u0, u1, z0, z1, o0, o1, material, u scale)"""
    out, u, rnd = [], u0, RUN_RND
    while u < u1 - 0.15:
        seg = u1 - u if whole else min(u1 - u, rnd.uniform(0.5, 2.2))
        if u1 - (u + seg) < 0.3:
            seg = u1 - u
        if rnd.random() < 0.74:
            h = min(room, rnd.uniform(0.22, 0.95))
            if h > 0.15:
                a, b = (u, u + seg) if whole else (u + 0.01, u + seg - 0.01)
                out.append(('decal_runoff', F, a, b, ztop - h, ztop - 0.003, o0, o1,
                            rnd.choice(('runoff', 'runoff', 'runoff2')), rnd.uniform(0.6, 1.5)))
        u += seg + (rnd.uniform(0.1, 0.8) if rnd.random() < 0.5 else 0.0)
    return out


# the chevron hoarding's board (41711 & co., four coincident frames): two faces about 4 mm apart, meeting the north wall at
# x 43.110 and running off on a slant (x falls 0.4718 m per metre out from the wall)
BOARD_X0, BOARD_Y0, BOARD_SLOPE, BOARD_T = 43.1101, -151.3332, 0.47178, 0.0042


def board_x(y):
    """the board's east face at y (its west face is BOARD_T further west)"""
    return BOARD_X0 - (y - BOARD_Y0) * BOARD_SLOPE


def band_run(P, prof, em, F, c0, c1, kind, part='bands'):
    """a string course along a wall run c0..c1 (a sweep of the band profile). 'box_to_board' ends it flush against the
    hoarding's west face and 'box_from_board' starts it flush against the east face: the end ring is moved onto the board's
    plane, 1.5 mm short of it, so the cut follows the board's slant and the end face is hidden behind the board"""
    bm = P.bm(part, 'feature')
    bm.verts.ensure_lookup_table()
    v0 = len(bm.verts)
    G.sweep(P, (part, 'feature'), 'trim', prof, path_on(F, [(c0, 0.0), (c1, 0.0)]), edge_mats=em)
    bm.verts.ensure_lookup_table()
    n = len(prof)
    ring = None
    if kind == 'box_to_board':
        ring, side = range(v0 + n, v0 + 2 * n), -1
    elif kind == 'box_from_board':
        ring, side = range(v0, v0 + n), 1
    if ring is not None:
        for i in ring:
            v = bm.verts[i]
            v.co.x = board_x(v.co.y) + (0.0015 if side > 0 else -BOARD_T - 0.0015)


def mz(z, mir):
    """z, or z mirrored about the plane mir (the 7.62 m seam's second, upside-down dentil course)"""
    return z if mir is None else 2 * mir - z


def belt_mirror(f):
    """the mirror plane of the belt at f: its foot, 1.5 mm up, so the lower course's fascia sinks 3 mm into the upper's"""
    return f + HOOD0 + 0.0015


def hood_prof(f, mir=None):
    """the dentilled hood / belt profile at storey reference f: a 3 cm fascia, the dentil zone, a 10 cm crown; the fascia behind
    the dentils and the crown's soffit over them in the trim's shade (mir: mirrored about that plane)"""
    return ([(o, mz(z, mir)) for o, z in [(0.0, f + HOOD0), (0.03, f + HOOD0), (0.03, f + HOOD0 + 0.09), (0.03, f + HOOD0 + 0.18),
                                          (0.10, f + HOOD0 + 0.18), (0.10, f + HOOD1), (0.0, f + HOOD1)]],
            {2: 'trim_shade', 3: 'trim_shade'})


def _dentil(P, F, u0, u1, f, mir=None):
    """one hood / belt dentil: 7 cm wide, 10.5 cm tall, sunk 7 mm into the fascia behind and the crown above, its face 1.5 cm
    under the crown's edge"""
    z0, z1 = sorted((mz(f + HOOD0 + 0.085, mir), mz(f + HOOD0 + 0.187, mir)))
    G.wall_box(P, ('dentils' if mir is None else 'dentils_lo', 'feature'), 'trim_hi', F, u0, u1, z0, z1, 0.023, 0.085)


def bay_dentils(P, frames, f, mir=None):
    """the dentils round a bay, continuous: a corner block on the bisector of every canted angle (sunk into the hood's fascia
    and crown like the rest), and along each facet blocks evenly spaced from one corner block to the next at about the 13 cm
    pitch, one gap clear of each (v5 centred them per facet, 10 cm clear of the ends: 2-3 missing at every angle)"""
    p, w = HOOD_DENT['pitch'], HOOD_DENT['w']
    gap = p - w
    o_mid, depth = (0.023 + 0.085) / 2, 0.062
    n_f = len(frames)
    clear = [[0.10, 0.10] for _ in range(n_f)]        # per facet: clearance at its start and its end (at the wall: a whole
    # block clear of the wall and the pier beside it -- v6's first block, 4 cm out, read as cut at the junction)
    for i in range(n_f - 1):
        (F1, L1), (F2, L2) = frames[i], frames[i + 1]
        V = F1.p0 + F1.t * (L1 / 2)                    # the angle: facet i's end, facet i + 1's start
        nb = (F1.n + F2.n).normalized()
        cos_h = nb.dot(F1.n)
        tb = Vector((-nb.y, nb.x, 0.0))
        c = V + nb * (o_mid / cos_h)
        G.obox(P, ('dentils' if mir is None else 'dentils_lo', 'feature'), 'trim_hi',
               Vector((c.x, c.y, mz(f + HOOD0 + (0.085 + 0.187) / 2, mir))), tb, nb, w,
               0.187 - 0.085, depth)
        corners = [c + tb * (sw * w / 2) + nb * (sd * depth / 2) for sw in (-1, 1) for sd in (-1, 1)]
        clear[i][1] = max((q - V).dot(-F1.t) for q in corners) + gap
        clear[i + 1][0] = max((q - V).dot(F2.t) for q in corners) + gap
    for (Ff, L), (cs, ce) in zip(frames, clear):
        a, b = -L / 2 + cs + w / 2, L / 2 - ce - w / 2          # the first and last block centres
        if b < a:
            continue
        n = max(0, round((b - a) / p))
        for j in range(n + 1):
            u = (a + b) / 2 if n == 0 else a + j * (b - a) / n
            _dentil(P, Ff, u - w / 2, u + w / 2, f, mir)


def run_dentils(P, F, a0, a1, f, mir=None):
    """dentils along a wall run a0..a1, evenly spaced at about 13 cm, the first and last flush with the run's ends"""
    p, w = HOOD_DENT['pitch'], HOOD_DENT['w']
    n = max(1, round((a1 - a0 - w) / p))
    step = (a1 - a0 - w) / n
    for j in range(n + 1):
        _dentil(P, F, a0 + j * step, a0 + j * step + w, f, mir)


def dress(P, Fr, o_back, o_front, hw, zr0, zr1, look, lights, room_u):
    """a stage-set room behind a window: frame Fr (u across the window, o out of it), back wall at o_back, the glass's inner
    face at o_front, the front lights' half-width hw, floor zr0 and ceiling zr1; the room spans room_u (u) at the back wall.
    Lit (look given): its lamp (a pendant, a floor lamp or a table lamp, the point light just under its glowing shade), two
    pieces of furniture against the back wall and a picture or mirror on it, and its curtains (tied back, half drawn, a sheer
    drawn across, a blind part way down, or none). Dark: a dark piece of furniture, at most a part-drawn curtain or a blind."""
    def box(part, mat, u0, u1, z0, z1, o0, o1):
        G.wall_box(P, (part, 'feature'), mat, Fr, u0, u1, zr0 + z0, zr0 + z1, o_back + o0, o_back + o1)

    ra, rb = room_u[0] + 0.30, room_u[1] - 0.30          # the back wall clear of the bay's cheeks
    if look is None:
        fu = random.uniform(ra, rb - 1.0)
        box('furniture', 'furn_wood', fu, fu + 1.0, 0.002, random.uniform(0.75, 0.95), 0.002, 0.45)
        r = random.random()
        if r < 0.45:
            side = random.choice((-1, 1))
            a_, b_ = sorted((side * (hw - 0.02), side * (hw - 0.02 - random.uniform(0.3, 0.5))))
            G.wall_box(P, ('curtains', 'feature'), 'curtain_dark', Fr, a_, b_, zr0 + 0.002, zr1 - 0.002,
                       o_front - 0.05, o_front - 0.02)
        elif r < 0.75:
            G.wall_box(P, ('blinds', 'feature'), 'blind_dark', Fr, -hw + 0.02, hw - 0.02, zr1 - random.uniform(0.6, 0.9),
                       zr1 - 0.002, o_front - 0.03, o_front - 0.02)
        return
    i, kind, g = look['i'], look['kind'], look['gain'] * GAIN_OF[look['level']]
    rnd = random.Random(7000 + i)
    lu = room_u[0] + look['lamp_u'] * (room_u[1] - room_u[0])
    om = (o_back + o_front) / 2
    oct_ = lambda c, r: [(c.x + r * math.cos(a * math.pi / 4), c.y + r * math.sin(a * math.pi / 4)) for a in range(8)]
    def fru(part, mat, uc, oc, r0, z0, r1, z1):
        c_ = Fr.at(uc, o_back + oc, 0.0)
        G.frustum(P, (part, 'feature'), mat, oct_(c_, r0), zr0 + z0, oct_(c_, r1), zr0 + z1)

    busy = []
    if kind == 'pendant':
        c = Fr.at(lu, om, 0.0)
        G.wall_box(P, ('lampcords', 'feature'), 'frame', Fr, lu - 0.006, lu + 0.006, zr1 - 0.34, zr1 - 0.002, om - 0.006,
                   om + 0.006)
        G.frustum(P, ('lampfitters', 'feature'), 'frame', oct_(c, 0.12), zr1 - 0.40, oct_(c, 0.009), zr1 - 0.34)
        G.frustum(P, ('lampshades', 'feature'), 'shade_%d' % i, oct_(c, 0.22), zr1 - 0.62, oct_(c, 0.12), zr1 - 0.40)
        lights.append((Fr.at(lu, om, zr1 - 0.72), look['night'], 3.5 * g))
    elif kind == 'floor':
        lu = min(max(lu, ra + 0.2), rb - 0.2)
        ol = 0.30
        c = Fr.at(lu, o_back + ol, 0.0)
        box('lampbases', 'frame', lu - 0.15, lu + 0.15, 0.002, 0.032, ol - 0.15, ol + 0.15)
        box('lamppoles', 'frame', lu - 0.015, lu + 0.015, 0.034, 1.448, ol - 0.015, ol + 0.015)
        G.frustum(P, ('lampfitters', 'feature'), 'frame', oct_(c, 0.015), zr0 + 1.448, oct_(c, 0.14), zr0 + 1.75)
        G.frustum(P, ('lampshades', 'feature'), 'shade_%d' % i, oct_(c, 0.22), zr0 + 1.45, oct_(c, 0.14), zr0 + 1.75)
        lights.append((Fr.at(lu, o_back + ol + 0.08, zr0 + 1.40), look['night'], 2.6 * g))
        busy.append((lu - 0.3, lu + 0.3))
    else:
        lu = min(max(lu, ra + 0.27), rb - 0.27)
        side_table(box, lu - 0.25, lu + 0.25)
        c = Fr.at(lu, o_back + 0.2, 0.0)
        G.frustum(P, ('lampbases', 'feature'), 'furn_wood_lit', oct_(c, 0.07), zr0 + 0.622, oct_(c, 0.03), zr0 + 0.90)
        G.frustum(P, ('lampfitters', 'feature'), 'frame', oct_(c, 0.03), zr0 + 0.90, oct_(c, 0.11), zr0 + 1.12)
        G.frustum(P, ('lampshades', 'feature'), 'shade_%d' % i, oct_(c, 0.18), zr0 + 0.902, oct_(c, 0.11), zr0 + 1.12)
        lights.append((Fr.at(lu, o_back + 0.30, zr0 + 0.86), look['night'], 2.0 * g))
        busy.append((lu - 0.27, lu + 0.27))
    # the free stretches of the back wall, widest first
    free = [(ra, rb)]
    for a, b in busy:
        nxt = []
        for x0, x1 in free:
            if b <= x0 or a >= x1:
                nxt.append((x0, x1))
                continue
            if a - x0 > 0.05:
                nxt.append((x0, a - 0.03))
            if x1 - b > 0.05:
                nxt.append((b + 0.03, x1))
        free = nxt
    free.sort(key=lambda ab: ab[0] - ab[1])
    width = {'sofa': 1.5, 'armchair': 0.99, 'bookcase': 0.9, 'dresser': 1.1, 'plant': 0.5}
    placed = []
    for name in [n for n in look['furniture'] if n in width]:
        for k_, (x0, x1) in enumerate(free):
            w = width[name]
            if name == 'sofa':
                w = min(1.9, x1 - x0 - 0.1)
                if w < 1.1:
                    name, w = 'armchair', 0.99
            if x1 - x0 < w:
                continue
            u0 = rnd.uniform(x0, x1 - w)
            furniture(box, fru, name, u0, w, i)
            placed.append((name, u0, w))
            free[k_] = (x0, u0 - 0.03) if (u0 - x0) > (x1 - u0 - w) else (u0 + w + 0.03, x1)
            break
    for name in [n for n in look['furniture'] if n in ('picture', 'mirror')]:
        over = [p_ for p_ in placed if p_[0] == 'dresser']
        if name == 'mirror' and over:
            _, u0, w = over[0]
            box('furniture', 'furn_wood_lit', u0 + 0.25, u0 + w - 0.25, 1.0, 1.75, 0.002, 0.035)
            box('furniture', 'mirror_lit', u0 + 0.30, u0 + w - 0.30, 1.05, 1.70, 0.037, 0.042)
        else:
            # on a clear stretch of wall, or over a low piece (not over the bookcase or a floor lamp's shade)
            spots = [(x0, x1) for x0, x1 in free if x1 - x0 >= 0.7] + \
                    [(u0, u0 + w) for n_, u0, w in placed if n_ in ('sofa', 'armchair', 'dresser', 'plant') and w >= 0.6]
            if not spots:
                continue
            x0, x1 = spots[0]
            pu = rnd.uniform(x0, x1 - 0.6)
            box('furniture', 'furn_wood_lit', pu, pu + 0.6, 1.35, 1.82, 0.002, 0.03)
            box('furniture', 'furn_canvas_lit', pu + 0.05, pu + 0.55, 1.40, 1.77, 0.032, 0.036)
    # a picture rail across the back wall, 2.08 m up, so the upper wall is not one blank panel
    box('furniture', 'furn_wood_lit', room_u[0] + 0.02, room_u[1] - 0.02, 2.08, 2.125, 0.002, 0.024)   # above the bookcase
    # curtains / blind
    cm, st = 'curtain_%d' % i, look['curtain']
    zc0, zc1 = zr0 + 0.002, zr1 - 0.002
    if st in ('open', 'half'):
        for s_ in (-1, 1):
            a_, b_ = sorted((s_ * (hw - 0.22), s_ * (hw - 0.02)))
            if st == 'half' and s_ == (1 if i % 2 else -1):
                a_, b_ = sorted((s_ * (hw - 0.02), s_ * 0.08))
            G.wall_box(P, ('curtains', 'feature'), cm, Fr, a_, b_, zc0, zc1, o_front - 0.05, o_front - 0.02)
    elif st == 'sheer':
        G.wall_box(P, ('curtains', 'feature'), cm, Fr, -hw + 0.02, hw - 0.02, zc0, zc1, o_front - 0.045, o_front - 0.035)
    elif st == 'blind':
        G.wall_box(P, ('blinds', 'feature'), 'blind_%d' % i, Fr, -hw + 0.02, hw - 0.02,
                   zr1 - rnd.uniform(0.9, 1.3), zc1, o_front - 0.03, o_front - 0.02)


def side_table(box, a, b):
    """a lamp table against the back wall: top, apron, four legs (pieces 3 mm apart, as all the furniture)"""
    box('furniture', 'furn_wood_lit', a, b, 0.600, 0.625, 0.002, 0.40)                  # top
    box('furniture', 'furn_wood_lit', a + 0.04, b - 0.04, 0.50, 0.597, 0.04, 0.36)      # apron
    for x in (a + 0.02, b - 0.06):
        for o in (0.02, 0.34):
            box('furniture', 'furn_wood_lit', x, x + 0.04, 0.002, 0.497, o, o + 0.04)   # legs


def furniture(box, fru, name, u0, w, i):
    """a piece against the back wall (box(part, mat, u0, u1, z0, z1, o0, o1) in room terms: z above the floor, o out from
    the back wall), built as the thing is: a sofa or armchair on legs with a base, seat cushions, back and rolled arms; a
    bookcase carcass (sides, top, back, shelves) with rows of books; a dresser with drawers, knobs and legs; a potted plant.
    Parts stand 3 mm apart (no shared faces)"""
    up = ('furn_red_lit', 'furn_green_lit')[i % 2]
    W = 'furn_wood_lit'
    if name in ('sofa', 'armchair'):
        hb = 0.85 if name == 'sofa' else 1.0
        aw = 0.13                                                                   # arm width
        for x in (u0 + 0.03, u0 + w - 0.07):                                        # legs
            for o in (0.04, 0.48):
                box('furniture', W, x, x + 0.04, 0.002, 0.10, o, o + 0.04)
        box('furniture', up, u0 + aw + 0.003, u0 + w - aw - 0.003, 0.103, 0.25, 0.02, 0.55)        # base
        a0, a1 = u0 + aw + 0.006, u0 + w - aw - 0.006
        n = max(1, round((a1 - a0) / 0.6))
        cw = (a1 - a0 - 0.006 * (n - 1)) / n
        for j in range(n):                                                          # seat cushions
            c0 = a0 + j * (cw + 0.006)
            box('furniture', up, c0, c0 + cw, 0.253, 0.43, 0.165, 0.545)
        for j in range(n):                                                          # back cushions
            c0 = a0 + j * (cw + 0.006)
            box('furniture', up, c0, c0 + cw, 0.253, hb, 0.02, 0.16)
        for x0, r0, r1 in ((u0, -0.01, 0.0), (u0 + w - aw, 0.0, 0.01)):            # arms, their tops rolled outward
            box('furniture', up, x0, x0 + aw, 0.103, 0.60, 0.02, 0.55)
            box('furniture', up, x0 + r0, x0 + aw + r1, 0.603, 0.66, 0.0, 0.57)
    elif name == 'bookcase':
        box('furniture', W, u0, u0 + 0.03, 0.002, 1.95, 0.002, 0.30)              # sides
        box('furniture', W, u0 + w - 0.03, u0 + w, 0.002, 1.95, 0.002, 0.30)
        box('furniture', W, u0 - 0.02, u0 + w + 0.02, 1.953, 2.0, 0.002, 0.32)    # top
        box('furniture', W, u0 + 0.033, u0 + w - 0.033, 0.002, 1.95, 0.002, 0.012)   # back
        for z in (0.0, 0.47, 0.94, 1.41):
            zs = max(z, 0.002)
            box('furniture', W, u0 + 0.033, u0 + w - 0.033, zs, z + 0.07 if z == 0 else z + 0.025, 0.015, 0.30)   # shelf
            zb = (z + 0.073) if z == 0 else (z + 0.028)
            box('furniture', 'furn_books_lit', u0 + 0.04, u0 + w - 0.04, zb, zb + 0.30, 0.03, 0.26)      # books
    elif name == 'dresser':
        for x in (u0 + 0.03, u0 + w - 0.08):                                      # legs
            box('furniture', W, x, x + 0.05, 0.002, 0.10, 0.03, 0.08)
            box('furniture', W, x, x + 0.05, 0.002, 0.10, 0.36, 0.41)
        box('furniture', W, u0, u0 + w, 0.103, 0.85, 0.002, 0.42)                 # carcass
        box('furniture', W, u0 - 0.015, u0 + w + 0.015, 0.853, 0.885, 0.002, 0.45)   # top
        cols = 2 if w > 0.9 else 1
        dw = (w - 0.04 - 0.006 * (cols - 1)) / cols
        for r in range(3):                                                        # drawer fronts and knobs
            z0 = 0.13 + r * 0.24
            for c in range(cols):
                x0 = u0 + 0.02 + c * (dw + 0.006)
                box('furniture', W, x0, x0 + dw, z0, z0 + 0.21, 0.423, 0.44)
                xm = x0 + dw / 2
                box('furniture', 'brass', xm - 0.02, xm + 0.02, z0 + 0.09, z0 + 0.12, 0.443, 0.465)
    elif name == 'plant':
        uc = u0 + 0.25
        fru('furniture', W, uc, 0.24, 0.11, 0.002, 0.15, 0.34)                    # pot
        fru('furniture', 'furn_leaf_lit', uc, 0.24, 0.15, 0.342, 0.23, 0.80)      # foliage
        fru('furniture', 'furn_leaf_lit', uc, 0.24, 0.23, 0.803, 0.06, 1.30)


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


def assign_mass_materials(mass, MAT, rooms, entry, looks):
    me = mass.data
    names = ['brick', 'brick_n', 'bay', 'roof', 'room_dark', 'ceil_dark', 'vestibule', 'door', 'step'] + \
        ['%s_%d' % (k, L['i']) for L in looks for k in ('rwall', 'rceil', 'rfloor')]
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
                m = '%s_%d' % ('rceil' if ceil else 'rfloor' if n.z > 0.5 else 'rwall', r['look']['i'])
            else:
                m = 'ceil_dark' if ceil else 'room_dark'
            poly.material_index = idx[m]
            continue
        d = c - Vector((eF.p0.x, eF.p0.y, 0))
        u, o = d.dot(eF.t), d.dot(eF.n)
        if entry['u0'] <= u <= entry['u1'] and entry['z0'] <= c.z <= entry['z1'] and entry['o0'] <= o <= entry['o1']:
            poly.material_index = idx['door' if (o < entry['o0'] + 0.01 and abs(n.z) < 0.5) else
                                      'step' if n.z > 0.5 else 'vestibule']
            continue
        if n.z > 0.9 and c.z < ZT - 0.5 and X0 + 0.29 < c.x < X1 - 0.29 and YB + 0.29 < c.y < YF - 0.29:
            m = 'roof'
        elif abs(n.z) < 0.5 and c.z > Z_ROOF - 0.01 and X0 + 0.28 < c.x < X1 - 0.28 and YB + 0.28 < c.y < YF - 0.28:
            m = 'roof'                                      # the parapet's inner faces: the cap sheet turned up as flashing
        elif c.y > YF + 0.02 or c.x < X0 - 0.02:
            m = 'bay'                                       # the bays' skins, soffits and tops
        elif abs(c.y - YF) < 0.01 and n.y > 0.9:
            m = 'brick_n'                                   # north wall (its own tuning for the night, v6)
        elif abs(c.x - X0) < 0.01 and n.x < -0.9:
            m = 'brick'                                     # west (the party wall below B100's roof too)
        elif abs(c.y - YB) < 0.01 or abs(c.x - X1) < 0.01:
            m = 'brick'                                     # the back and east lot-line walls: the street faces' brick (v5)
        else:
            m = 'brick'
        poly.material_index = idx[m]


def room_of(rooms, c):
    for r in rooms:
        if r['z0'] <= c.z <= r['z1'] and _inside_poly((c.x, c.y), r['inner']):
            return r
    return None


def uv_rooms(mass, rooms):
    """the lit rooms' faces get the room's own UVs (mats.room_surface): walls u 0..1 across the room, v floor -> ceiling;
    ceiling and floor u across, v back wall -> window"""
    me = mass.data
    uv = me.uv_layers[0]
    for poly in me.polygons:
        r = room_of(rooms, poly.center)
        if r is None or not r['lit']:
            continue
        F = r['F']
        flat = abs(poly.normal.z) > 0.5
        for li in poly.loop_indices:
            v = me.vertices[me.loops[li].vertex_index].co
            d = Vector((v.x, v.y, 0.0)) - F.p0
            u01 = (d.dot(F.t) - r['u0']) / (r['u1'] - r['u0'])
            if flat:
                uv.data[li].uv = (u01, (d.dot(F.n) - r['o0']) / (r['o1'] - r['o0']))
            else:
                uv.data[li].uv = (u01, (v.z - r['zr0']) / (r['zr1'] - r['zr0']))


def uv_decals(obj, recs):
    """each stain's UVs: u in metres along it times the stain's own scale (its streak density), from a per-stain offset so
    neighbours do not repeat; v 0 at its top -> 1 at its foot"""
    me = obj.data
    uv = me.uv_layers[0]
    rnd = random.Random(4242)
    offs = [rnd.uniform(0, 1) for _ in recs]
    for poly in me.polygons:
        c = poly.center
        best = None
        for k, (_, F, u0, u1, z0, z1, o0, o1, _m, _s) in enumerate(recs):
            d = Vector((c.x, c.y, 0.0)) - F.p0
            u, o = d.dot(F.t), d.dot(F.n)
            if u0 - 1e-3 <= u <= u1 + 1e-3 and z0 - 1e-3 <= c.z <= z1 + 1e-3 and o0 - 1e-3 <= o <= o1 + 1e-3:
                best = k
                break
        if best is None:
            continue
        _, F, u0, u1, z0, z1, o0, o1, _m, sc_ = recs[best]
        for li in poly.loop_indices:
            v = me.vertices[me.loops[li].vertex_index].co
            d = Vector((v.x, v.y, 0.0)) - F.p0
            uv.data[li].uv = ((d.dot(F.t) - u0) * sc_ + offs[best], (z1 - v.z) / (z1 - z0))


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
