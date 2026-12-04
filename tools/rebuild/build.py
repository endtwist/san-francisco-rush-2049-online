"""tools/rebuild/build.py -- the rebuilt stretch in Blender: one resolution, one material language, one lighting solution.

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/build.py -- STAGE OUT_DIR [options]
    STAGE  scene    build the scene from the layout and save OUT_DIR/rebuild.blend
           still    the review stills, lit (Cycles): OUT_DIR/lit_<name>.png          (--samples N, --res WxH, --only NAME)
           clay     the same cameras, the geometry as grey clay (Workbench): OUT_DIR/clay_<name>.png
           bake     the lightmap (Cycles diffuse light, no colour) and the props' vertex light; saved into the .blend
           export   OUT_DIR/track4_rebuild.glb and OUT_DIR/track4_lightmap.png (RGBM), the runtime's files
    --threads N   Cycles threads (default 4)

The scene (Blender metres, the view's world: common.py):
  ground     the N64 triangles the cars drive and stand on, at their exact positions: the road (asphalt, its markings cut from it by the
             N64 road texture's u: the double yellow line, the cable car rails and slot, the gutters), the pavements and kerbs, the
             start line, the parks' lawns
  buildings  one per lot (layout.py), on its facade line and N64 height, four types sharing one kit: brick walk-up, painted plaster,
             concrete tower, tiled mid-rise. Recessed windows with sills, frames and lit or dark rooms behind them, cornices,
             storefronts with lit shop interiors, bulkheads, awnings, fascia and blade signs, AC units, fire escapes on the brick type
  signage    every shop its own business and original sign (gen_art.py), its interior (shop_interiors.py) lit in its sign's colour, a
             neon OPEN in some windows; a billboard on a rooftop frame; one big screen on the feature tower; over the road only wires
             (string lights or bare) and the district's banner gantry
  street     street lights modelled as made (footing, bolted base, shroud, tapered pole, curved arm, cobra head) at the game's lamp
             positions, trees grown branch by branch with leaf cards at the game's tree positions, bins, hydrants, drains, benches,
             planters, bike racks, vending machines; grime at the foot of the facades and rain streaks under the sills
  light      sodium-amber street lamps, the shops' coloured light spilling onto the wet pavement, the signs and windows (emission), a
             deep blue-violet rainy night sky and a cool moon
Materials: Poly Haven CC0 PBR sets (tools/rebuild/manifest.json) at one texel density (1024 texels per tile; tile sizes below).
UV0 is box-projected in metres / tile, UV1 the lightmap atlas.
Material names carry the runtime's class (hle_rebuild.c): road_* (wet road), emit_* (emissive), cut_* (alpha cut out), others plain.
"""
import json
import math
import os
import random
import sys

import bpy
import bmesh
import numpy as np
from mathutils import Vector, Matrix
from mathutils.bvhtree import BVHTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402
import keepout  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
STAGE = argv[0] if argv else 'scene'
OUT = argv[1] if len(argv) > 1 else os.path.join(C.LANE, 'review')


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


ART = opt('--art', os.path.join(C.LANE, 'art'))
DL = opt('--downloads', os.path.join(C.LANE, 'assets', 'download'))
PURCHASED = opt('--purchased', os.path.join(C.LANE, 'purchased'))
THREADS = int(opt('--threads', '4'))
os.makedirs(OUT, exist_ok=True)
BLEND = os.path.join(OUT, 'rebuild.blend')

L = C.load_layout()
S = C.Space(L)
R = random.Random(2049)
FT = C.FT
_KO = []
N64_MATCHED = {}   # object name -> what of the game's it stands for (exempt from the course check: the original has it there)


def clear_z(*pts):
    """the height (Blender z) above which the game's car and chase camera never go over these points (their x, y): the envelope's
    top (keepout.py), or -inf where there is no course"""
    t = pk().top_at(to_game([tuple(p) for p in pts]))
    t = t[np.isfinite(t)]
    return float((t.max() - S.o[1]) * FT) if len(t) else -1e9


def ko():
    """the game's course and its chase camera's space (keepout.py: from the track's road / collision resource)"""
    if not _KO:
        _KO.append(keepout.KeepOut())
    return _KO[0]


def to_game(pts):
    """Blender metres (n, 3) -> the game's world (feet; S.game, vectorised)"""
    q = np.asarray(pts, np.float64).reshape(-1, 3)
    o = S.o
    return np.c_[o[0] - q[:, 0] / FT, o[1] + q[:, 2] / FT, o[2] - q[:, 1] / FT]


class ParityKeepOut:
    """the keep-out the scene is judged by (tools/parity: its course, car volume and chase-camera envelope), from
    tools/rebuild/parity_envelope.py's file (--envelope, default $REBUILD_ROOT/parity_envelope.npz): one definition, the judge's"""
    def __init__(self, path):
        d = np.load(path)
        self.x0, self.z0, self.cell = float(d['x0']), float(d['z0']), float(d['cell'])
        self.course, self.ground = d['course'], d['ground']
        self.floor, self.car = float(d['car_floor_m']) / FT, float(d['car_height_m']) / FT
        self.r = float(d['eye_radius_m']) / FT
        E = d['eyes'].astype(np.float64)
        if os.path.exists(keepout.EYES):
            E = np.concatenate([E, np.array(json.load(open(keepout.EYES))['eyes'], float).reshape(-1, 3)])
        self.v = self.r   # voxel size: the eye radius
        k = np.floor(E / self.v).astype(np.int64)
        self.keys = np.unique(self._key(k))
        # the envelope's top per cell (feet): the highest eye over it (and its neighbours) + the radius
        top = np.full(self.course.shape, -np.inf, np.float32)
        i = ((E[:, 0] - self.x0) / self.cell).astype(int)
        j = ((E[:, 2] - self.z0) / self.cell).astype(int)
        ok = (i >= 0) & (i < top.shape[1]) & (j >= 0) & (j < top.shape[0])
        np.maximum.at(top, (j[ok], i[ok]), E[ok, 1].astype(np.float32))
        t2 = top.copy()
        for dz, dx in ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1)):
            t2 = np.maximum(t2, np.roll(top, (dz, dx), (0, 1)))
        self.top = np.maximum(t2 + self.r, np.where(self.course, self.ground + self.car, -np.inf))

    @staticmethod
    def _key(k):
        return (k[:, 0] + 2 ** 20) * 2 ** 42 + (k[:, 1] + 2 ** 20) * 2 ** 21 + (k[:, 2] + 2 ** 20)

    def intrudes(self, g):
        g = np.asarray(g, np.float64).reshape(-1, 3)
        i = ((g[:, 0] - self.x0) / self.cell).astype(int)
        j = ((g[:, 2] - self.z0) / self.cell).astype(int)
        ok = (i >= 0) & (i < self.course.shape[1]) & (j >= 0) & (j < self.course.shape[0])
        car = np.zeros(len(g), bool)
        gy = np.full(len(g), np.nan)
        gy[ok] = self.ground[j[ok], i[ok]]
        h = g[:, 1] - gy
        car[ok] = self.course[j[ok], i[ok]] & np.isfinite(h[ok]) & (h[ok] > self.floor) & (h[ok] < self.car)
        eye = np.zeros(len(g), bool)
        base = np.floor(g / self.v).astype(np.int64)
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    q = self._key(base + np.array([dx, dy, dz]))
                    pos = np.searchsorted(self.keys, q)
                    eye |= (pos < len(self.keys)) & (self.keys[np.minimum(pos, len(self.keys) - 1)] == q)
        return car | eye

    def top_at(self, g):
        g = np.asarray(g, np.float64).reshape(-1, 3)
        i = ((g[:, 0] - self.x0) / self.cell).astype(int)
        j = ((g[:, 2] - self.z0) / self.cell).astype(int)
        ok = (i >= 0) & (i < self.course.shape[1]) & (j >= 0) & (j < self.course.shape[0])
        out = np.full(len(g), -np.inf)
        out[ok] = self.top[j[ok], i[ok]]
        return out


_PK = []


def pk():
    if not _PK:
        _PK.append(ParityKeepOut(opt('--envelope', os.path.join(C.LANE, 'parity_envelope.npz'))))
    return _PK[0]


def on_course(*pts):
    """does any of these points (Blender) stand where the game's cars or chase camera go (the parity judge's keep-out)"""
    return bool(pk().intrudes(to_game([tuple(p) for p in pts])).any())

# ---------------------------------------------------------------- materials
# name: (texture id or None, tile metres, tint, roughness, metallic)
TILE = {   # a rainy night: dark cool albedos (the light's colour carries the warmth), the road and pavements wet (low roughness)
    'road_asphalt': ('asphalt_02', 4.0, (0.42, 0.43, 0.48), 0.26, 0.0),   # wet, but rough enough to take the lamps' light
    'gutter': ('brushed_concrete', 1.5, (0.33, 0.34, 0.38), 0.25, 0.0),
    'pavement': ('concrete_pavement', 2.4, (0.36, 0.4, 0.5), 0.4, 0.0),
    'kerb': ('brushed_concrete', 1.5, (0.45, 0.46, 0.5), 0.4, 0.0),
    'plaza': ('rectangular_facade_tiles', 2.0, (0.38, 0.38, 0.43), 0.4, 0.0),
    'grass': ('leafy_grass', 2.0, (0.32, 0.42, 0.34), 0.9, 0.0),
    'brick': ('brick_wall_10', 2.2, (0.6, 0.56, 0.64), 0.85, 0.0),
    'brick_dark': ('dark_brick_wall', 2.4, (0.62, 0.6, 0.68), 0.85, 0.0),
    'plaster_ochre': ('painted_plaster_wall', 2.5, (0.5, 0.4, 0.32), 0.85, 0.0),
    'plaster_teal': ('painted_plaster_wall', 2.5, (0.26, 0.4, 0.44), 0.85, 0.0),
    'plaster_rose': ('painted_plaster_wall', 2.5, (0.48, 0.32, 0.38), 0.85, 0.0),
    'plaster_grey': ('painted_plaster_wall', 2.5, (0.34, 0.36, 0.42), 0.85, 0.0),
    'plaster_slate': ('painted_plaster_wall', 2.5, (0.22, 0.26, 0.38), 0.85, 0.0),
    'plaster_weathered': ('blue_plaster_weathered', 2.6, (0.62, 0.66, 0.78), 0.85, 0.0),
    'stucco': ('beige_wall_001', 2.4, (0.46, 0.45, 0.5), 0.85, 0.0),
    'brick_red': ('brick_wall_10', 2.2, (0.78, 0.5, 0.46), 0.85, 0.0),
    'brick_brown': ('dark_brick_wall', 2.4, (0.62, 0.48, 0.42), 0.85, 0.0),
    'stone': ('concrete_wall_003', 2.6, (0.66, 0.62, 0.56), 0.8, 0.0),
    'tile_green': ('rectangular_facade_tiles', 2.0, (0.36, 0.52, 0.46), 0.5, 0.0),
    'door_wood': ('distressed_painted_planks', 1.2, (0.55, 0.5, 0.55), 0.6, 0.0),
    'door_dark': ('black_painted_planks', 1.2, (0.8, 0.8, 0.85), 0.5, 0.0),
    'lamp_paint': (None, 1.0, (0.03, 0.035, 0.035), 0.38, 0.7),
    'concrete_panels': ('concrete_tile_facade', 3.0, (0.72, 0.75, 0.86), 0.8, 0.0),
    'facade_tiles': ('rectangular_facade_tiles', 2.0, (0.48, 0.5, 0.57), 0.5, 0.0),
    'trim': ('concrete_wall_003', 1.8, (0.5, 0.5, 0.56), 0.7, 0.0),
    'shutter': ('painted_metal_shutter', 2.0, (0.5, 0.52, 0.58), 0.6, 0.3),
    'corrugated': ('corrugated_iron_02', 2.0, (0.4, 0.42, 0.46), 0.6, 0.4),
    'metal_dark': (None, 1.0, (0.03, 0.03, 0.035), 0.4, 0.8),
    'metal_grey': (None, 1.0, (0.2, 0.21, 0.24), 0.45, 0.8),
    'roof': ('brushed_concrete', 3.0, (0.24, 0.24, 0.27), 0.9, 0.0),
    'fabric_red': (None, 1.0, (0.32, 0.02, 0.03), 0.9, 0.0),
    'fabric_green': (None, 1.0, (0.02, 0.16, 0.1), 0.9, 0.0),
    'fabric_navy': (None, 1.0, (0.02, 0.04, 0.15), 0.9, 0.0),
    'fabric_teal': (None, 1.0, (0.01, 0.17, 0.18), 0.9, 0.0),
    'fabric_maroon': (None, 1.0, (0.16, 0.02, 0.07), 0.9, 0.0),
    'fabric_black': (None, 1.0, (0.015, 0.015, 0.018), 0.85, 0.0),
    'paint_yellow': (None, 1.0, (0.78, 0.52, 0.05), 0.35, 0.0),   # the road's lines: solid paint, clean edges (no cut-out flecks)
    'paint_white': (None, 1.0, (0.8, 0.8, 0.78), 0.5, 0.0),
    'rail_steel': (None, 1.0, (0.16, 0.16, 0.17), 0.3, 1.0),
    'slot_dark': (None, 1.0, (0.02, 0.02, 0.02), 0.6, 0.0),
    'bark': ('bark_platanus', 1.5, (0.5, 0.5, 0.52), 0.9, 0.0),
    'foliage': ('foliage', 1.2, (0.75, 0.85, 0.8), 0.85, 0.0),
    'road_wear': ('asphalt_02', 4.0, (0.17, 0.17, 0.19), 0.06, 0.0),
    'road_patch_dark': ('asphalt_02', 2.6, (0.22, 0.22, 0.25), 0.12, 0.0),
    'road_patch_light': ('asphalt_02', 3.3, (0.34, 0.34, 0.37), 0.35, 0.0),
    'pavement_b': ('herringbone_pavement_02', 1.6, (0.36, 0.37, 0.47), 0.4, 0.0),
    'pavement_c': ('pavement_03', 2.4, (0.38, 0.41, 0.5), 0.4, 0.0),
    'kerb_stone': ('brushed_concrete', 1.2, (0.52, 0.53, 0.58), 0.4, 0.0),
    'glass_dark': (None, 1.0, (0.02, 0.025, 0.03), 0.08, 0.0),
}
EMIT = {}   # emissive materials: name -> (image, strength)
# alpha cut-out materials: name -> (image, tile metres or None for explicit uv, roughness)
CUT = {'cut_leaves': ('leaves', None, 0.8), 'cut_fronds': ('leaf_fronds', None, 0.6), 'cut_grime': ('grime_base', None, 0.9),
       'cut_streaks': ('streaks', None, 0.8), 'cut_cracks': ('cracks', 3.5, 0.6), 'cut_stain': ('stain', None, 0.7),
       'cut_manhole': ('manhole', None, 0.4), 'cut_paint_yellow': ('paint_yellow_worn', 0.9, 0.5),
       'cut_paint_white': ('paint_white_worn', 0.9, 0.5), 'road_puddle': ('puddle', None, 0.02)}
PLAIN_IMG = {'plate': 'plate', 'grate': 'grate'}


def image(path):
    name = os.path.basename(path)
    im = bpy.data.images.get(name)
    if im is None:
        im = bpy.data.images.load(path, check_existing=True)
    return im


def purchased(material):
    """a bought texture set replacing a material's albedo: PURCHASED/<product>/<material>_albedo.png (PNG, already at the stretch's
    texel density: 1024 texels over the material's tile; the look lane's paid_shortlist.md lists the candidates)"""
    import glob
    hits = sorted(glob.glob(os.path.join(PURCHASED, '*', material + '_albedo.png')))
    return hits[0] if hits else None


def make_pbr(name, tid, tint, rough, metal):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    b.inputs['Roughness'].default_value = rough
    b.inputs['Metallic'].default_value = metal
    if tid:
        tex = nt.nodes.new('ShaderNodeTexImage')
        tex.image = image(purchased(name) or os.path.join(ART, tid + '_albedo.png'))
        tex.name = 'albedo'
        mix = nt.nodes.new('ShaderNodeMix')
        mix.data_type = 'RGBA'
        mix.blend_type = 'MULTIPLY'
        mix.inputs['Factor'].default_value = 1.0
        nt.links.new(tex.outputs['Color'], mix.inputs['A'])
        mix.inputs['B'].default_value = (*tint, 1)
        nt.links.new(mix.outputs['Result'], b.inputs['Base Color'])
        nrm = nt.nodes.new('ShaderNodeTexImage')
        nrm.image = image(os.path.join(ART, tid + '_normal.png'))
        nrm.image.colorspace_settings.name = 'Non-Color'
        nm = nt.nodes.new('ShaderNodeNormalMap')
        nm.name = 'normalmap'
        nt.links.new(nrm.outputs['Color'], nm.inputs['Color'])
        nt.links.new(nm.outputs['Normal'], b.inputs['Normal'])
        rg = nt.nodes.new('ShaderNodeTexImage')
        rg.image = image(os.path.join(ART, tid + '_rough.png'))
        rg.image.colorspace_settings.name = 'Non-Color'
        mr = nt.nodes.new('ShaderNodeMath')
        mr.operation = 'MULTIPLY'
        mr.inputs[1].default_value = rough / 0.6
        nt.links.new(rg.outputs['Color'], mr.inputs[0])
        nt.links.new(mr.outputs[0], b.inputs['Roughness'])
    else:
        b.inputs['Base Color'].default_value = (*tint, 1)
    m['tile'] = TILE[name][1] if name in TILE else 1.0
    return m


def make_emit(name, img, strength, base_dark=True):
    """a lit surface: its image is its light (signs, rooms, shops, screens); dark painted metal under it"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    tex = nt.nodes.new('ShaderNodeTexImage')
    tex.image = image(os.path.join(ART, img + '.png'))
    tex.name = 'albedo'
    nt.links.new(tex.outputs['Color'], b.inputs['Base Color'])
    nt.links.new(tex.outputs['Color'], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = strength
    b.inputs['Roughness'].default_value = 0.35
    m['emit'] = strength
    EMIT[name] = (img, strength)
    return m


def make_cut(name, img, rough=0.8):
    m = bpy.data.materials.new(name)
    m['cut'] = 1
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    tex = nt.nodes.new('ShaderNodeTexImage')
    tex.image = image(os.path.join(ART, img + '.png'))
    tex.name = 'albedo'
    nt.links.new(tex.outputs['Color'], b.inputs['Base Color'])
    nt.links.new(tex.outputs['Alpha'], b.inputs['Alpha'])
    b.inputs['Roughness'].default_value = rough
    return m


MATS = {}


def mat(name):
    if name in MATS:
        return MATS[name]
    if name in TILE:
        tid, tile, tint, rough, metal = TILE[name]
        MATS[name] = make_pbr(name, tid, tint, rough, metal)
    elif name in CUT:
        MATS[name] = make_cut(name, CUT[name][0], CUT[name][2])
    elif name in PLAIN_IMG:
        MATS[name] = mat_plain_image(name, PLAIN_IMG[name])
    else:
        raise KeyError(name)
    return MATS[name]


def emit_mat(name, img, strength):
    if name not in MATS:
        MATS[name] = make_emit(name, img, strength)
    return MATS[name]


# ---------------------------------------------------------------- geometry builder
class Geo:
    """faces with materials and (optional) explicit UV0 (otherwise box-projected at the material's tile)"""

    def __init__(self, name):
        self.name = name
        self.verts, self.faces, self.fmat, self.fuv = [], [], [], []

    def quad(self, pts, m, uv=None):
        k = len(self.verts)
        self.verts += [tuple(p) for p in pts]
        self.faces.append(tuple(range(k, k + len(pts))))
        self.fmat.append(m)
        self.fuv.append(uv)

    def box(self, centre, x_axis, y_axis, size, m, faces='all', uv_front=None):
        """an oriented box: centre, unit axes x (along the facade), y (into the building), z up; size (sx, sy, sz)"""
        c = Vector(centre)
        X, Y, Z = Vector(x_axis) * size[0] / 2, Vector(y_axis) * size[1] / 2, Vector((0, 0, 1)) * size[2] / 2
        p = lambda a, b, d: c + X * a + Y * b + Z * d
        fs = {'front': [p(-1, -1, -1), p(1, -1, -1), p(1, -1, 1), p(-1, -1, 1)],
              'back': [p(1, 1, -1), p(-1, 1, -1), p(-1, 1, 1), p(1, 1, 1)],
              'left': [p(-1, 1, -1), p(-1, -1, -1), p(-1, -1, 1), p(-1, 1, 1)],
              'right': [p(1, -1, -1), p(1, 1, -1), p(1, 1, 1), p(1, -1, 1)],
              'top': [p(-1, -1, 1), p(1, -1, 1), p(1, 1, 1), p(-1, 1, 1)],
              'bottom': [p(-1, 1, -1), p(1, 1, -1), p(1, -1, -1), p(-1, -1, -1)]}
        for k, f in fs.items():
            if faces != 'all' and k not in faces:
                continue
            self.quad(f, m, uv_front if (k == 'front' and uv_front) else None)

    def build(self, collection=None):
        me = bpy.data.meshes.new(self.name)
        me.from_pydata(self.verts, [], self.faces)
        names = sorted(set(self.fmat))
        for n in names:
            me.materials.append(MATS[n] if n in MATS else mat(n))
        idx = {n: i for i, n in enumerate(names)}
        for poly, mn in zip(me.polygons, self.fmat):
            poly.material_index = idx[mn]
        uvl = me.uv_layers.new(name='UVMap')
        for poly, mn, uv in zip(me.polygons, self.fmat, self.fuv):
            tile = TILE[mn][1] if mn in TILE else (CUT[mn][1] or 1.0) if mn in CUT else 1.0
            n = poly.normal
            if uv is not None:
                for li, q in zip(poly.loop_indices, uv):
                    uvl.data[li].uv = q
                continue
            if abs(n.z) > 0.7:
                ax, ay = Vector((1, 0, 0)), Vector((0, 1, 0))
            else:
                h = Vector((n.x, n.y, 0)).normalized()
                ax, ay = Vector((-h.y, h.x, 0)), Vector((0, 0, 1))
            for li in poly.loop_indices:
                co = me.vertices[me.loops[li].vertex_index].co
                uvl.data[li].uv = (co.dot(ax) / tile, co.dot(ay) / tile)
        me.validate()
        me.update()
        ob = bpy.data.objects.new(self.name, me)
        (collection or bpy.context.scene.collection).objects.link(ob)
        return ob


# ---------------------------------------------------------------- ground
# The ground is the game's own drivable surface (the track's road / collision resource, keepout.py): its polys at their exact heights,
# camber and edges, so the cars sit on what is drawn. The drawn N64 ground (track4_layout.json 'ground', from a dump of what the game
# drew) only tells each part of it what it is: road (with the road texture's u, which places the markings), pavement, plaza, grass,
# the start line's chequer (with its texel uv): every collision poly is cut by the drawn triangles over it, seen from above.
GROUND = {}


def newell(p):
    n = np.zeros(3)
    for a, b in zip(p, np.roll(p, -1, 0)):
        n += np.array([(a[1] - b[1]) * (a[2] + b[2]), (a[2] - b[2]) * (a[0] + b[0]), (a[0] - b[0]) * (a[1] + b[1])])
    return n


def clip_convex(poly, clipper):
    """Sutherland-Hodgman: poly (list of (x, z)) clipped by a convex polygon (either winding)"""
    cw = sum((clipper[i][0] * clipper[(i + 1) % len(clipper)][1] - clipper[(i + 1) % len(clipper)][0] * clipper[i][1]) for i in range(len(clipper))) < 0
    out = list(poly)
    for i in range(len(clipper)):
        a, b = clipper[i], clipper[(i + 1) % len(clipper)]
        side = lambda p: ((b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])) * (-1 if cw else 1)
        inp, out = out, []
        for j in range(len(inp)):
            p, q = inp[j], inp[(j + 1) % len(inp)]
            sp, sq = side(p), side(q)
            if sp >= 0:
                out.append(p)
            if (sp >= 0) != (sq >= 0):
                t = sp / (sp - sq)
                out.append((p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t))
        if len(out) < 3:
            return None
    return out


def area2(p):
    return abs(sum(p[i][0] * p[(i + 1) % len(p)][1] - p[(i + 1) % len(p)][0] * p[i][1] for i in range(len(p)))) / 2


def bary(tri, x, z):
    (x0, z0), (x1, z1), (x2, z2) = tri
    d = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2)
    if abs(d) < 1e-12:
        return (1 / 3, 1 / 3, 1 / 3)
    a = ((z1 - z2) * (x - x2) + (x2 - x1) * (z - z2)) / d
    b = ((z2 - z0) * (x - x2) + (x0 - x2) * (z - z2)) / d
    return (a, b, 1 - a - b)


def clip_half(poly, a, b):
    """poly (list of (x, z)) clipped to the left of the directed line a -> b"""
    out = []
    side = lambda p: (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])
    for j in range(len(poly)):
        p, q = poly[j], poly[(j + 1) % len(poly)]
        sp, sq = side(p), side(q)
        if sp >= 0:
            out.append(p)
        if (sp >= 0) != (sq >= 0):
            t = sp / (sp - sq)
            out.append((p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t))
    return out if len(out) >= 3 and area2(out) > 1e-6 else None


def ccw(q):
    return list(q) if sum(q[i][0] * q[(i + 1) % len(q)][1] - q[(i + 1) % len(q)][0] * q[i][1] for i in range(len(q))) > 0 else list(q)[::-1]


def split_convex(poly, Q):
    """poly against a convex polygon Q: (the part inside Q, the parts outside it: disjoint convex-cut pieces)"""
    Q = ccw(Q)
    outside, rest = [], poly
    for i in range(len(Q)):
        a, b = Q[i], Q[(i + 1) % len(Q)]
        o = clip_half(rest, b, a)
        if o:
            outside.append(o)
        rest = clip_half(rest, a, b)
        if not rest:
            break
    return rest, outside


def road_stations():
    """the stations, carried on straight past both ends of the stretch while the course goes on (the grid behind the start line, the
    vista past the end): (station dicts, game feet)"""
    k = ko()
    st = list(L['stations'])

    def ext(base, sign, n):
        out = []
        h = np.array(base['heading'], float)
        for i in range(1, n + 1):
            d = sign * 8.0 * i
            mv = lambda p: [p[0] + h[0] * d, p[1], p[2] + h[1] * d]
            q = {'centre': mv(base['centre']), 'left': mv(base['left']), 'right': mv(base['right']), 'heading': base['heading'],
                 'normal': base['normal'], 's': base['s'] + d}
            c = q['centre']
            ii, jj = int((c[0] - k.x0) / keepout.CELL), int((c[2] - k.z0) / keepout.CELL)
            if not (0 <= ii < k.nx and 0 <= jj < k.nz and k.course[jj, ii]):
                break
            out.append(q)
        return out
    return ext(st[0], -1, 4)[::-1] + st + ext(st[-1], 1, 4)   # ~10 m each way: the grid behind the line, the crest past the end


def road_quads():
    """the road between consecutive stations, edge to edge (the road texture's u 0 at the left edge, 256 at the right), game xz"""
    st = road_stations()
    out = []
    pl, pr = None, None
    for a, b in zip(st, st[1:]):
        fw = np.array([b['centre'][0] - a['centre'][0], b['centre'][2] - a['centre'][2]])
        la, ra = (pl or (a['left'][0], a['left'][2])), (pr or (a['right'][0], a['right'][2]))
        lb, rb = (b['left'][0], b['left'][2]), (b['right'][0], b['right'][2])
        if np.dot(np.subtract(lb, la), fw) < 0:   # round a tight corner the inner edge would run backwards: it waits (no fold)
            lb = la
        if np.dot(np.subtract(rb, ra), fw) < 0:
            rb = ra
        Q = [la, ra, rb, lb]
        Q = [q for k_, q in enumerate(Q) if np.hypot(q[0] - Q[k_ - 1][0], q[1] - Q[k_ - 1][1]) > 1e-6]
        cr = []
        for k_ in range(len(Q)):
            e1, e2 = np.subtract(Q[(k_ + 1) % len(Q)], Q[k_]), np.subtract(Q[(k_ + 2) % len(Q)], Q[(k_ + 1) % len(Q)])
            cr.append(e1[0] * e2[1] - e1[1] * e2[0])
        if len(Q) >= 3 and (all(c_ >= -1e-6 for c_ in cr) or all(c_ <= 1e-6 for c_ in cr)):   # convex only (split_convex needs it)
            out.append((Q, a, b))
        pl, pr = lb, rb
    return out


class CollisionHeight:
    """the game's drivable surface's height at (x, z) (game feet): the poly under the point whose height is nearest a hint"""
    def __init__(self):
        k = ko()
        self.polys = [p for p in k.polys if abs(newell(p)[1]) > 0.05 * np.linalg.norm(newell(p))]
        self.n = [newell(p) for p in self.polys]
        self.bb = np.array([[p[:, 0].min(), p[:, 2].min(), p[:, 0].max(), p[:, 2].max()] for p in self.polys])

    def __call__(self, x, z, hint):
        k = ko()   # the course's own top surface there is the better hint (the layout's edge heights can be off at the start)
        i, j = int((x - k.x0) / keepout.CELL), int((z - k.z0) / keepout.CELL)
        if 0 <= i < k.nx and 0 <= j < k.nz and np.isfinite(k.hi[j, i]):
            hint = float(k.hi[j, i])
        best = None
        for i in np.flatnonzero((self.bb[:, 0] <= x + 1e-6) & (self.bb[:, 2] >= x - 1e-6) & (self.bb[:, 1] <= z + 1e-6) & (self.bb[:, 3] >= z - 1e-6)):
            p = self.polys[i]
            inside = False
            for a, b in zip(p, np.roll(p, -1, 0)):   # even-odd, with a hair of slack on the edges
                if (a[2] > z) != (b[2] > z) and x < a[0] + (z - a[2]) * (b[0] - a[0]) / (b[2] - a[2]) + 1e-4:
                    inside = not inside
            if not inside:
                ok = min(abs((b[0] - a[0]) * (z - a[2]) - (b[2] - a[2]) * (x - a[0])) / max(np.hypot(b[0] - a[0], b[2] - a[2]), 1e-9)
                         for a, b in zip(p, np.roll(p, -1, 0))) < 0.02
                if not ok:
                    continue
            n = self.n[i]
            y = p[0][1] - (n[0] * (x - p[0][0]) + n[2] * (z - p[0][2])) / n[1]
            if y <= hint + 2.0 and (best is None or y > best):   # the top surface (the car sits on it), not one under it
                best = y
        if best is None:   # in a crack between two of the game's polys: the nearest one within 1.5 ft
            dmin = 1.5
            for i in np.flatnonzero((self.bb[:, 0] <= x + 1.5) & (self.bb[:, 2] >= x - 1.5) & (self.bb[:, 1] <= z + 1.5) & (self.bb[:, 3] >= z - 1.5)):
                p = self.polys[i]
                d = min(seg_dist(x, z, a[0], a[2], b[0], b[2]) for a, b in zip(p, np.roll(p, -1, 0)))
                n = self.n[i]
                y = p[0][1] - (n[0] * (x - p[0][0]) + n[2] * (z - p[0][2])) / n[1]
                if d < dmin and abs(y - hint) < 3.0:
                    dmin, best = d, y
        return best


def seg_dist(x, z, ax, az, bx, bz):
    dx, dz = bx - ax, bz - az
    t = max(0.0, min(1.0, ((x - ax) * dx + (z - az) * dz) / max(dx * dx + dz * dz, 1e-12)))
    return math.hypot(x - ax - dx * t, z - az - dz * t)


def road_u(a, b, x, z):
    """the road texture's u at (x, z) between stations a and b"""
    c0, c1 = np.array([a['centre'][0], a['centre'][2]]), np.array([b['centre'][0], b['centre'][2]])
    d = c1 - c0
    t = float(np.clip(np.dot(np.array([x, z]) - c0, d) / max(np.dot(d, d), 1e-9), 0, 1))
    Lp = np.array([a['left'][0], a['left'][2]]) * (1 - t) + np.array([b['left'][0], b['left'][2]]) * t
    Rp = np.array([a['right'][0], a['right'][2]]) * (1 - t) + np.array([b['right'][0], b['right'][2]]) * t
    e = Rp - Lp
    return 256.0 * float(np.dot(np.array([x, z]) - Lp, e) / max(np.dot(e, e), 1e-9))


def collision_ground():
    """the game's drivable surface in the rebuilt corridor, in pieces: (points in game feet, class, per-point road u or None,
    per-point texel uv or None). Every piece lies on its collision poly's plane. The road is the strip between the stations' road
    edges (the u for the markings from where a point lies across it: continuous along the street); the start's chequer from the drawn
    start-line triangles on it; beside the road, what the drawn N64 ground there is (pavement, plaza, grass; pavement where it says
    nothing). Then the drawn N64 ground that is not over the course (raised plazas, verges behind the walls): as drawn"""
    k = ko()
    hw = L['stretch']['half_width']
    cs = np.array([[s['centre'][0], s['centre'][2]] for s in L['stations']])
    tris = []
    for t in L['ground']:
        v = np.array(t['v'], np.float64)
        if t['class'] == 'start_line' and abs(newell(v)[1]) < 0.7 * np.linalg.norm(newell(v)):
            continue
        tris.append((v, t['class'], t.get('u'), t.get('uv')))
    bb = np.array([[v[:, 0].min(), v[:, 2].min(), v[:, 0].max(), v[:, 2].max()] for v, *_ in tris])
    RQ = road_quads()
    rbb = np.array([[min(q[0] for q in Q), min(q[1] for q in Q), max(q[0] for q in Q), max(q[1] for q in Q)] for Q, _, _ in RQ])
    pieces = []
    used = set()

    def drawn_over(poly, Y, classes):
        """the drawn triangles of these classes over poly whose own height there is the poly's (not a banner over it)"""
        xs, zs = [q[0] for q in poly], [q[1] for q in poly]
        cand = np.flatnonzero((bb[:, 0] <= max(xs)) & (bb[:, 2] >= min(xs)) & (bb[:, 1] <= max(zs)) & (bb[:, 3] >= min(zs)))
        for ti in cand:
            v, cls, us, uvs = tris[ti]
            if cls not in classes:
                continue
            tri = [(q[0], q[2]) for q in v]
            ov = clip_convex(poly, tri)
            if not ov:
                continue
            mx, mz = sum(q[0] for q in ov) / len(ov), sum(q[1] for q in ov) / len(ov)
            w = bary(tri, mx, mz)
            if abs(sum(w[m] * v[m][1] for m in range(3)) - Y(mx, mz)) > 3.3:
                continue   # drawn there, but not on this surface (a banner over it, another level)
            yield ti, tri, v, cls, us, uvs

    for p in k.polys:
        c = p.mean(0)
        if min(np.min(np.hypot(cs[:, 0] - q[0], cs[:, 1] - q[2])) for q in list(p) + [c]) > hw:
            continue
        on = False
        samp = list(p) + [c]
        for m in range(1, len(p) - 1):   # any part of it on the course: a grid of points over each triangle of its fan
            for a_ in np.linspace(0, 1, 17):
                for b_ in np.linspace(0, 1 - a_, max(2, int(17 * (1 - a_)))):
                    samp.append(p[0] + (p[m] - p[0]) * a_ + (p[m + 1] - p[0]) * b_)
        for q in samp:
            i, j = int((q[0] - k.x0) / keepout.CELL), int((q[2] - k.z0) / keepout.CELL)
            if 0 <= i < k.nx and 0 <= j < k.nz and (k.course[j, i] or np.isfinite(k.hi[j, i])):
                on = True
                break
        if not on:
            continue
        n = newell(p)
        if abs(n[1]) < 0.05 * np.linalg.norm(n):
            continue
        Y = lambda x, z, p=p, n=n: p[0][1] - (n[0] * (x - p[0][0]) + n[2] * (z - p[0][2])) / n[1]
        poly = [(q[0], q[2]) for q in p]
        if area2(poly) < 1e-4:
            continue
        # the road strip
        rem, road = [poly], []
        for qi in np.flatnonzero((rbb[:, 0] <= p[:, 0].max()) & (rbb[:, 2] >= p[:, 0].min()) & (rbb[:, 1] <= p[:, 2].max()) & (rbb[:, 3] >= p[:, 2].min())):
            Q, a, b = RQ[qi]
            nrem = []
            for r in rem:
                ins, outs = split_convex(r, Q)
                if ins:
                    road.append((ins, a, b))
                nrem += outs
            rem = nrem
            if not rem:
                break
        for piece, a, b in road:   # the start's chequer cut from the road where the drawn start line lies on it
            rest = [piece]
            for ti, tri, v, cls, us, uvs in drawn_over(piece, Y, ('start_line',)):
                nrest = []
                for r in rest:
                    ins, outs = split_convex(r, tri)
                    if ins:
                        pieces.append(([(x, Y(x, z), z) for x, z in ins], 'start_line', None,
                                       [tuple(sum(w * uvs[m][e] for m, w in enumerate(bary(tri, x, z))) for e in range(2)) for x, z in ins]))
                        used.add(int(ti))
                    nrest += outs
                rest = nrest
            for r in rest:
                pieces.append(([(x, Y(x, z), z) for x, z in r], 'road', None, None))
        # beside the road: what the drawn ground says it is
        for r in rem:
            rest = [r]
            for ti, tri, v, cls, us, uvs in drawn_over(r, Y, ('pavement', 'plaza', 'grass', 'road', 'start_line')):
                nrest = []
                for q in rest:
                    ins, outs = split_convex(q, tri)
                    if ins:
                        pu = [sum(w * us[m] for m, w in enumerate(bary(tri, x, z))) for x, z in ins] if us else None
                        puv = [tuple(sum(w * uvs[m][e] for m, w in enumerate(bary(tri, x, z))) for e in range(2)) for x, z in ins] if uvs else None
                        pieces.append(([(x, Y(x, z), z) for x, z in ins], cls, pu, puv))
                        used.add(int(ti))
                    nrest += outs
                rest = nrest
                if not rest:
                    break
            for q in rest:   # what no drawn triangle covers: pavement
                pieces.append(([(x, Y(x, z), z) for x, z in q], 'pavement', None, None))
    Hc = CollisionHeight()
    for ti, (v, cls, us, uvs) in enumerate(tris):
        if ti in used:
            continue
        c = v.mean(0)
        i, j = int((c[0] - k.x0) / keepout.CELL), int((c[2] - k.z0) / keepout.CELL)
        if cls == 'start_line':
            continue   # the start's banners and gantry tops: the game's own furniture (render2 draws the game's), not ground
        if 0 <= i < k.nx and 0 <= j < k.nz and k.course[j, i] and abs(c[1] - k.hi[j, i]) < 3.3:
            continue   # over the course: the course's own surface is drawn there
        if 0 <= i < k.nx and 0 <= j < k.nz and np.isfinite(k.hi[j, i]) and c[1] - k.hi[j, i] > 6.0:
            continue   # floating over the course: not ground
        hy = Hc(c[0], c[2], c[1])
        if hy is not None and abs(hy - c[1]) < 3.3:
            continue   # its middle over the game's drivable surface at its height (the game's polys are drawn there)
        pieces.append(([tuple(q) for q in v], cls, list(us) if us else None, [tuple(q) for q in uvs] if uvs else None))
    return pieces


def ground_bvh(classes=None):
    """the ground (the game's drivable surface) as a BVH in Blender metres: what everything stands on"""
    return GROUND['bvh']


def clip_poly_u(poly, u0, u1):
    """clip a polygon of (point, u) to u0 <= u <= u1 (Sutherland-Hodgman on the two half planes)"""
    def clip(pts, keep, edge):
        out = []
        for i in range(len(pts)):
            a, b = pts[i], pts[(i + 1) % len(pts)]
            ia, ib = keep(a[1]), keep(b[1])
            if ia:
                out.append(a)
            if ia != ib:
                t = (edge - a[1]) / (b[1] - a[1])
                out.append((a[0].lerp(b[0], t), edge))
        return out
    pts = clip(poly, lambda u: u >= u0, u0)
    if len(pts) >= 3:
        pts = clip(pts, lambda u: u <= u1, u1)
    return pts if len(pts) >= 3 else None


# the road texture's markings by texel u (layout.py: 256 texels across, centre 128; the N64 strip mirrors at the centre)
MARKS = [(1.0, 9.5, 'gutter', 0.002), (246.5, 255.0, 'gutter', 0.002),
         (125.0, 127.0, 'paint_yellow', 0.004), (129.0, 131.0, 'paint_yellow', 0.004),
         (96.6, 98.4, 'rail_steel', 0.006), (110.6, 112.4, 'rail_steel', 0.006), (102.6, 103.8, 'slot_dark', 0.003),
         (143.6, 145.4, 'rail_steel', 0.006), (157.6, 159.4, 'rail_steel', 0.006), (152.2, 153.4, 'slot_dark', 0.003)]


ROAD_U = np.linspace(0.0, 256.0, 33)   # the road grid's columns (texels across)


def road_grid():
    """the road as one continuous grid: rows every ~2 ft along the stations (carried past the stretch's ends), 33 columns edge to
    edge; every vertex at the game's surface height under it. Returns rows of (Blender points, game points), and the misses"""
    H = CollisionHeight()
    st = road_stations()
    rows, miss = [], 0
    prev = None
    for a, b in zip(st, st[1:]):
        n = max(1, int(math.ceil(np.hypot(b['centre'][0] - a['centre'][0], b['centre'][2] - a['centre'][2]) / 2.0)))
        fw = np.array([b['centre'][0] - a['centre'][0], b['centre'][2] - a['centre'][2]])
        for t in np.arange(n) / n:
            lerp = lambda p, q: [p[i] + (q[i] - p[i]) * t for i in range(3)]
            Lp, Rp = lerp(a['left'], b['left']), lerp(a['right'], b['right'])
            if prev is not None:   # round a tight corner the inner edge would run backwards: it waits (no folded faces)
                if np.dot(np.array([Lp[0] - prev[0][0], Lp[2] - prev[0][2]]), fw) < 0:
                    Lp = list(prev[0])
                if np.dot(np.array([Rp[0] - prev[1][0], Rp[2] - prev[1][2]]), fw) < 0:
                    Rp = list(prev[1])
            prev = (Lp, Rp)
            row = []
            for u in ROAD_U:
                w = u / 256.0
                x, yh, z = (Lp[0] + (Rp[0] - Lp[0]) * w, Lp[1] + (Rp[1] - Lp[1]) * w, Lp[2] + (Rp[2] - Lp[2]) * w)
                y = H(x, z, yh)
                if y is None:
                    miss += 1
                    y = yh
                row.append((x, y, z))
            rows.append(row)
    return rows, miss, H


GAME_PAINT = []


def game_paint():
    """the original's road paint (n64_remaster.GamePaint over the local dump), or None without it"""
    if not GAME_PAINT:
        path = opt('--n64', os.path.join(C.LANE, 'work', 'layout.npz'))
        if os.path.exists(path):
            import n64_remaster as NR
            GAME_PAINT.append(NR.GamePaint(np.load(path, allow_pickle=True)))
        else:
            GAME_PAINT.append(None)
    return GAME_PAINT[0]


def build_road(marks, rows, H):
    """the markings as strips along the road grid's rows, every vertex on the game's surface; the yellow lines only where the
    original's road has them painted (its own texture's yellow under the band's middle: the line stops where the original's does)"""
    gp = game_paint()
    for u0, u1, m, lift in MARKS:
        if m == 'paint_yellow' and gp is not None:
            on = []
            for row in rows:
                w = (u0 + u1) / 2 / 256.0
                x = row[0][0] + (row[-1][0] - row[0][0]) * w
                z = row[0][2] + (row[-1][2] - row[0][2]) * w
                on.append(gp.yellow(x, z) is True)
        else:
            on = [True] * len(rows)
        strip = []
        for row in rows:
            pts = []
            for u in (u0, u1):   # the band's edges on the grid row, at the surface (the row is straight across: lerp its ends)
                w = u / 256.0
                if m == 'paint_yellow' and gp is not None:   # exactly where the original's road texture has that u
                    Lg = (row[0][0], row[0][1], row[0][2])
                    Rg = (row[-1][0], row[-1][1], row[-1][2])
                    w = gp.w_of_u(Lg, Rg, u, w)
                x = row[0][0] + (row[-1][0] - row[0][0]) * w
                z = row[0][2] + (row[-1][2] - row[0][2]) * w
                yh = np.interp(u, ROAD_U, [q[1] for q in row])
                y = H(x, z, yh)
                pts.append(Vector(S.b((x, yh if y is None else y, z))) + Vector((0, 0, lift + 0.003)))
            strip.append(pts)
        for r in range(len(strip) - 1):
            if on[r] and on[r + 1]:
                marks.quad([strip[r][0], strip[r + 1][0], strip[r + 1][1], strip[r][1]], m)


def road_continuity_check(rows, fmat):
    """the road seen from above, on the road grid (rows every ~2 ft, 33 columns): at each point the ground under it must be the road's
    one material, at the game's height (3 cm), and its height must run on from its neighbours' (no step past 3 cm over what the
    game's own surface does between them). Writes OUT/road_map.png (per point: red the height error, green a step, blue another
    material or nothing). Returns the failing points (Blender)"""
    bvh = GROUND['bvh']
    R_, C_ = len(rows), len(rows[0])
    dh = np.zeros((R_, C_))
    ok_m = np.ones((R_, C_), bool)
    gz = np.zeros((R_, C_))
    H = CollisionHeight()
    rows = [[((a[0] + b[0] + c_[0] + d[0]) / 4, (a[1] + b[1] + c_[1] + d[1]) / 4, (a[2] + b[2] + c_[2] + d[2]) / 4)
             for a, b, c_, d in zip(r0[1:-2], r0[2:-1], r1[1:-2], r1[2:-1])] for r0, r1 in zip(rows, rows[1:])]   # cell centres, edges left out
    rows = [[(x, H(x, z, y) if H(x, z, y) is not None else y, z) for x, y, z in row] for row in rows]
    R_, C_ = len(rows), len(rows[0])
    dh = np.zeros((R_, C_))
    ok_m = np.ones((R_, C_), bool)
    gz = np.zeros((R_, C_))
    k = ko()
    for r, row in enumerate(rows):
        for c, q in enumerate(row):
            P = Vector(S.b(q))
            i_, j_ = int((q[0] - k.x0) / keepout.CELL), int((q[2] - k.z0) / keepout.CELL)
            if not (0 <= i_ < k.nx and 0 <= j_ < k.nz and k.course[j_, i_]):
                gz[r, c] = P.z   # off the course (the strip runs past a wall round the corner): not the road the car drives
                continue
            hit = bvh.ray_cast(P + Vector((0, 0, 2.0)), Vector((0, 0, -1)), 4.0)
            if hit[0] is None or hit[2] is None or fmat[hit[2]] != 'road_asphalt':
                ok_m[r, c] = False
                continue
            gz[r, c] = hit[0].z
            dh[r, c] = hit[0].z - P.z
    zc = np.array([[S.b(q)[2] for q in row] for row in rows])
    step = np.zeros((R_, C_))
    for dr, dc in ((1, 0), (0, 1)):
        a = (gz[dr:, dc:] - gz[:R_ - dr, :C_ - dc]) - (zc[dr:, dc:] - zc[:R_ - dr, :C_ - dc])
        step[:R_ - dr, :C_ - dc] = np.maximum(step[:R_ - dr, :C_ - dc], np.abs(a))
    step[~ok_m] = 0
    bad = (~ok_m) | (np.abs(dh) > 0.03) | (step > 0.03)
    img = bpy.data.images.new('road_map', C_, R_, alpha=False)
    px = np.stack([np.clip(np.abs(dh) / 0.03, 0, 1), np.clip(step / 0.03, 0, 1), (~ok_m).astype(float), np.ones((R_, C_))], -1)
    img.pixels.foreach_set(px.astype(np.float32).ravel())
    img.filepath_raw = os.path.join(OUT, 'road_map.png')
    img.file_format = 'PNG'
    img.save()
    print('road continuity: %d x %d points, %d not road, max |dh| %.3f m, max step %.3f m, %d failing (%.3f %%)' % (
        R_, C_, (~ok_m).sum(), np.abs(dh).max(), step.max(), bad.sum(), 100.0 * bad.mean()))
    if bad.mean() <= 0.002:   # the judge's own allowance (tools/parity config surface.fail_fraction)
        return []
    return [tuple(round(v, 2) for v in S.b(rows[r][c])) for r, c in list(zip(*np.nonzero(bad)))[:60]]


def build_ground(col):
    g = Geo('ground')
    marks = Geo('road_marks')
    if 'start_check' not in MATS:   # the start line's chequer: an image (the glTF export carries it), on the N64 texel uv
        m = mat_plain_image('start_check', 'start_check')
        m.node_tree.nodes['Principled BSDF'].inputs['Roughness'].default_value = 0.25
    vs, fs, fmat = [], [], []
    for pts, cls, us, uvs in collision_ground():
        P = [Vector(S.b(q)) for q in pts]
        vs += P
        fs.append(tuple(range(len(vs) - len(P), len(vs))))
        n = Vector(newell(np.array([tuple(q) for q in P]))) if len(P) >= 3 else Vector((0, 0, 0))   # all its points (a clipped piece
        if n.length < 1e-9:                                                                          # often starts on a straight run)
            fmat.append('none')
            continue
        if n.z < 0:   # face up
            P, us, uvs = P[::-1], us[::-1] if us else us, uvs[::-1] if uvs else uvs
        if cls == 'start_line':   # the road, the chequer painted on it
            g.quad(P, 'road_asphalt')
            fmat.append('road_asphalt')
            marks.quad([q + Vector((0, 0, 0.007)) for q in P], 'start_check', [(q[0] / 32, q[1] / 32) for q in uvs])
            continue
        if cls == 'road':   # one material, world-space uv (Geo's box projection): no seams between pieces; the markings are strips
            g.quad(P, 'road_asphalt')
            fmat.append('road_asphalt')
            continue
        m = {'pavement': 'pavement', 'plaza': 'plaza', 'grass': 'grass'}.get(cls, 'pavement')   # one paving: no seams between blocks
        if abs(n.normalized().z) < 0.6:
            m = 'kerb'
        g.quad(P, m)
        fmat.append(m)
    rows, miss, H = road_grid()
    build_road(marks, rows, H)
    GROUND['bvh'] = BVHTree.FromPolygons(vs, fs)
    GROUND['road_seams'] = road_continuity_check(rows, fmat)
    GROUND['holes'] = coverage_check(vs, fs)
    if CRACKS:   # fill the game's own cracks with paving at the course's height there, then look again
        for x, y, z in CRACKS:
            h = keepout.CELL * 0.75
            P = [Vector(S.b((x + dx, y, z + dz))) for dx, dz in ((-h, -h), (h, -h), (h, h), (-h, h))]
            if (P[1] - P[0]).cross(P[3] - P[0]).z < 0:
                P = P[::-1]
            g.quad(P, 'pavement')
            fmat.append('pavement')
            k0 = len(vs)
            vs += P
            fs.append(tuple(range(k0, k0 + 4)))
        print('ground: %d cracks of the game\'s surface filled' % len(CRACKS))
        CRACKS.clear()
        GROUND['bvh'] = BVHTree.FromPolygons(vs, fs)
        GROUND['holes'] = coverage_check(vs, fs)
    kerbs(g, marks)
    road_detail(marks)
    gob = g.build(col)
    # one surface: the pieces' shared corners welded, smooth across the game's gentle creases (its own polys are smoothed where it
    # smooths them), sharp at kerbs and steps
    bm = bmesh.new()
    bm.from_mesh(gob.data)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.002)
    bm.to_mesh(gob.data)
    bm.free()
    gob.data.shade_smooth()
    gob.data.set_sharp_from_angle(angle=math.radians(15))
    return [gob, marks.build(col)]


def build_terrain(col):
    """the city's ground everywhere around the course in the corridor and out to the vista (between and behind the blocks, under the
    towers): a 4 m grid a little under the nearest course surface (never over the course: the game's surface is drawn there)"""
    k = ko()
    hw = L['stretch']['half_width'] + 400.0
    cs = np.array([[s_['centre'][0], s_['centre'][2]] for s_ in L['stations']])
    end = L['stations'][-1]
    ext = np.array([end['centre'][0] + end['heading'][0] * t for t in (600, 1500, 2500)])
    exz = np.array([end['centre'][2] + end['heading'][1] * t for t in (600, 1500, 2500)])
    x0, x1 = min(cs[:, 0].min(), ext.min()) - hw, max(cs[:, 0].max(), ext.max()) + hw
    z0, z1 = min(cs[:, 1].min(), exz.min()) - hw, max(cs[:, 1].max(), exz.max()) + hw
    step = 13.0   # feet (~4 m)
    B = int(step / keepout.CELL)
    i0, j0 = max(0, int((x0 - k.x0) / keepout.CELL)), max(0, int((z0 - k.z0) / keepout.CELL))
    i1, j1 = min(k.nx, int((x1 - k.x0) / keepout.CELL)), min(k.nz, int((z1 - k.z0) / keepout.CELL))
    hi = np.where(np.isfinite(k.hi), k.hi, np.nan)[j0:j1, i0:i1]
    ny, nx = hi.shape[0] // B, hi.shape[1] // B
    blk = hi[:ny * B, :nx * B].reshape(ny, B, nx, B)
    with np.errstate(all='ignore'):
        h = np.nanmin(blk, axis=(1, 3))
    have = np.isfinite(h)
    oncourse = k.course[j0:j1, i0:i1][:ny * B, :nx * B].reshape(ny, B, nx, B).all(axis=(1, 3))
    f = np.where(have, h, 0.0)
    w = have.astype(float)
    for _ in range(200):   # spread the course's heights outward (a smooth fill of the gaps)
        if w.all():
            break
        s_ = np.zeros_like(f)
        c_ = np.zeros_like(f)
        for dz, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            s_ += np.roll(f * w, (dz, dx), (0, 1))
            c_ += np.roll(w, (dz, dx), (0, 1))
        nf = np.where(c_ > 0, s_ / np.maximum(c_, 1e-9), 0)
        upd = (w == 0) & (c_ > 0)
        f = np.where(upd, nf, f)
        w = np.where(upd, 1.0, w)
    G = Geo('terrain')
    X = lambda i: k.x0 + (i0 + i * B) * keepout.CELL
    Z = lambda j: k.z0 + (j0 + j * B) * keepout.CELL
    for j in range(ny - 1):
        for i in range(nx - 1):
            near = k.course[j0 + j * B:j0 + (j + 2) * B, i0 + i * B:i0 + (i + 2) * B]
            if near.any():
                continue   # any course in it: the game's own ground is drawn there
            dz_ = 26.0 if REMASTER[0] else 2.0   # under the original's own hillsides and yards when they are there
            q = [(X(i), f[j, i] - dz_, Z(j)), (X(i + 1), f[j, i + 1] - dz_, Z(j)), (X(i + 1), f[j + 1, i + 1] - dz_, Z(j + 1)), (X(i), f[j + 1, i] - dz_, Z(j + 1))]
            P = [Vector(S.b(v)) for v in q]
            if (P[1] - P[0]).cross(P[3] - P[0]).z < 0:
                P = P[::-1]
            G.quad(P, 'plaza')
    # out to the fog and past it: 60 m cells over 3 km, at the edge's height falling away gently (the city beyond)
    ex0, ex1, ez0, ez1 = X(0), X(nx - 1), Z(0), Z(ny - 1)
    mid_y = float(np.min(f)) - 3.0   # under everything: a ray below the horizon always meets it
    cx_, cz_ = (ex0 + ex1) / 2, (ez0 + ez1) / 2
    big = 197.0
    for a in np.arange(cx_ - 5000, cx_ + 5000, big):
        for b in np.arange(cz_ - 5000, cz_ + 5000, big):
            if a > ex0 + 30 and a + big < ex1 - 30 and b > ez0 + 30 and b + big < ez1 - 30:   # (overlapping the inner ground: no gap)
                continue
            q = [(a, mid_y, b), (a + big, mid_y, b), (a + big, mid_y, b + big), (a, mid_y, b + big)]
            P = [Vector(S.b(v)) for v in q]
            if (P[1] - P[0]).cross(P[3] - P[0]).z < 0:
                P = P[::-1]
            G.quad(P, 'plaza')
    print('terrain: %d x %d cells of 4 m, and the ground out to 1.5 km' % (nx, ny))
    return G.build(col)


CRACKS = []   # course cells no poly of the game's covers (cracks between its polys, wider than the rasterisation's slack)


YELLOW_BANDS = [(u0, u1) for u0, u1, m, _ in MARKS if m == 'paint_yellow']


def marking_check():
    """the road's painted lines from above against the original's: on a grid over the road strip (four rows between stations, every
    texel across), the original's yellow paint (n64_remaster.GamePaint) against ours (our yellow strips: the bands we lay, on the rows
    where we lay them). Fails under IoU 0.9. Writes OUT/marking_map.png (red the original's, green ours)"""
    gp = game_paint()
    if gp is None:
        return None
    st = L['stations']
    rows = []
    for a, b in zip(st, st[1:]):
        for t_ in (0.0, 0.25, 0.5, 0.75):
            rows.append(([a['left'][k] + (b['left'][k] - a['left'][k]) * t_ for k in range(3)],
                         [a['right'][k] + (b['right'][k] - a['right'][k]) * t_ for k in range(3)]))
    us = np.arange(0.5, 256.0, 1.0)
    game = np.zeros((len(rows), len(us)), bool)
    known = np.zeros((len(rows), len(us)), bool)
    band_on = {bb: np.zeros(len(rows), bool) for bb in YELLOW_BANDS}
    for r, (Lp, Rp) in enumerate(rows):
        for bb in YELLOW_BANDS:
            w = (bb[0] + bb[1]) / 2 / 256.0
            band_on[bb][r] = gp.yellow(Lp[0] + (Rp[0] - Lp[0]) * w, Lp[2] + (Rp[2] - Lp[2]) * w) is True
        for c, u in enumerate(us):
            if not (100 < u < 156):   # the centre lines' neighbourhood (the rest of the strip is asphalt in both)
                continue
            w = u / 256.0
            g_ = gp.yellow(Lp[0] + (Rp[0] - Lp[0]) * w, Lp[2] + (Rp[2] - Lp[2]) * w)
            if g_ is None:
                continue
            game[r, c] = g_
            known[r, c] = True
    ours = np.zeros_like(game)
    for r, (Lp, Rp) in enumerate(rows):   # ours: the bands laid where the original's u is the band's (as build_road lays them)
        for (u0, u1), on in band_on.items():
            if not on[r]:
                continue
            wa, wb = gp.w_of_u(Lp, Rp, u0, u0 / 256.0), gp.w_of_u(Lp, Rp, u1, u1 / 256.0)
            for c, u in enumerate(us):
                if not (100 < u < 156):
                    continue
                w = u / 256.0
                ours[r, c] = ours[r, c] or min(wa, wb) <= w <= max(wa, wb)
    inter = (game & ours & known).sum()
    union = ((game | ours) & known).sum()
    iou = float(inter / max(union, 1))
    img = bpy.data.images.new('marking_map', len(us), len(rows), alpha=False)
    px_ = np.stack([(game & known).astype(float), (ours & known).astype(float), (~known).astype(float) * 0.3, np.ones(game.shape)], -1)
    img.pixels.foreach_set(px_.astype(np.float32).ravel())
    img.filepath_raw = os.path.join(OUT, 'marking_map.png')
    img.file_format = 'PNG'
    img.save()
    print('markings: IoU %.3f against the original\'s painted lines' % iou)
    return iou


def coverage_check(vs, fs, step_ft=1.0):
    """does the ground cover the whole course in the rebuilt corridor, seen from above: every course cell (keepout.py, one cell in
    from its edges and walls) within the corridor gets a ray from above; a cell no ground face is under is a hole. Returns the holes
    (Blender points, clustered every 2 m)"""
    k = ko()
    bvh = BVHTree.FromPolygons(vs, fs)
    hw = L['stretch']['half_width']
    cs = np.array([[s_['centre'][0], s_['centre'][2]] for s_ in L['stations']])
    x0, x1 = cs[:, 0].min() - hw, cs[:, 0].max() + hw
    z0, z1 = cs[:, 1].min() - hw, cs[:, 1].max() + hw
    i0, i1 = int((x0 - k.x0) / keepout.CELL), int((x1 - k.x0) / keepout.CELL)
    j0, j1 = int((z0 - k.z0) / keepout.CELL), int((z1 - k.z0) / keepout.CELL)
    sub = k.course[j0:j1, i0:i1].copy()
    inner = sub.copy()
    for dz, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        inner &= np.roll(sub, (dz, dx), (0, 1))
    holes = []
    for jj, ii in zip(*np.nonzero(inner)):
        x = k.x0 + (i0 + ii + 0.5) * keepout.CELL
        z = k.z0 + (j0 + jj + 0.5) * keepout.CELL
        if np.min(np.hypot(cs[:, 0] - x, cs[:, 1] - z)) > hw - 10:
            continue
        y = k.hi[j0 + jj, i0 + ii] if np.isfinite(k.hi[j0 + jj, i0 + ii]) else k.surface_y(k.polys[0], x, z)
        q = Vector(S.b((x, y, z)))
        hit = bvh.ray_cast(q + Vector((0, 0, 3.0)), Vector((0, 0, -1)), 30.0)   # (the cell's top may be a neighbour's, higher)
        if hit[0] is None:
            holes.append(q)
            CRACKS.append((x, y, z))
    out = []
    for q in holes:
        if all((q - o).to_2d().length > 2.0 for o in out):
            out.append(q)
    print('ground coverage: %d uncovered course cells (%d spots)' % (len(holes), len(out)))
    return [tuple(round(v, 2) for v in q) for q in out]


def on_ground(p, lift=0.0):
    """p dropped onto the ground (the game's drivable surface), lifted by `lift`"""
    hit = GROUND['bvh'].ray_cast(Vector((p.x, p.y, p.z + 6.0)), Vector((0, 0, -1)), 30.0)
    return (hit[0] + Vector((0, 0, lift))) if hit[0] is not None else p + Vector((0, 0, lift))


def road_point(sv, u, lift=0.005):
    """a point on the road surface at arc length sv and road texel u (0 left edge .. 256 right edge)"""
    x = C.station_at(L, sv)
    a, b = Vector(S.b(x['left'])), Vector(S.b(x['right']))
    return on_ground(a.lerp(b, u / 256.0), lift)


def road_quad(G, s0, s1, u0, u1, m, lift, uv=None, rot=0.0):
    """a decal on the road between arc lengths s0..s1 (feet) and texels u0..u1, cut into cells of ~1 m every corner of which lies on
    the surface (a long flat quad would cut into the road's camber or float over it)"""
    if rot and uv:
        k = int(rot) % 4
        uv = uv[k:] + uv[:k]
    uv = uv or [(0, 0), (1, 0), (1, 1), (0, 1)]
    ns, nu = max(1, int(math.ceil((s1 - s0) * FT / 1.0))), max(1, int(math.ceil((u1 - u0) / 16.0)))
    def at(a, b):   # bilinear in the decal's (s, u) square: its point and its uv
        P = road_point(s0 + (s1 - s0) * a, u0 + (u1 - u0) * b, lift)
        lerp = lambda p, q, t: (p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t)
        return P, lerp(lerp(uv[0], uv[1], b), lerp(uv[3], uv[2], b), a)
    for i in range(ns):
        for j in range(nu):
            cs = [at(i / ns, j / nu), at(i / ns, (j + 1) / nu), at((i + 1) / ns, (j + 1) / nu), at((i + 1) / ns, j / nu)]
            G.quad([c[0] for c in cs], m, [c[1] for c in cs])


def road_detail(G):
    """the road's macro variation, all decals on the exact N64 surface: resurfaced lanes, patch repairs, crack networks, manhole
    covers and utility plates, puddles where water collects (the gutters, the wheel ruts, the bottom of the hill)"""
    r = random.Random(11)
    S1 = L['stations'][-1]['s']
    sq = [(0, 0), (1, 0), (1, 1), (0, 1)]
    for k in range(4):   # (the resurfaced lane strips are gone: long dark slabs across the street read as seams)
        r.uniform(20, S1 - 300), r.uniform(130, 300), r.choice([(12, 127), (129, 244)]), r.choice(['a', 'b'])
    for k in range(40):   # small patch repairs, a few
        a = r.uniform(5, S1 - 20)
        u = r.uniform(20, 230)
        ln, wd, m = r.uniform(4, 12), r.uniform(8, 26), r.choice(['road_patch_dark', 'road_patch_dark', 'road_patch_light'])
        if k % 3 == 0:
            road_quad(G, a, a + ln * 0.6, u, u + wd * 0.6, m, 0.0035)
    for k in range(70):   # crack networks
        a = r.uniform(5, S1 - 20)
        u = r.uniform(10, 230)
        road_quad(G, a, a + r.uniform(10, 18), u, u + r.uniform(14, 26), 'cut_cracks', 0.0045, [(r.random(), r.random()), (r.random() + 0.6, r.random()), (r.random() + 0.6, r.random() + 0.6), (r.random(), r.random() + 0.6)])
    sv = 30.0
    while sv < S1 - 20:   # manholes down the lanes' centres, utility plates now and then
        u = r.choice([64, 192])
        c = road_point(sv, u, 0.006)
        x = C.station_at(L, sv)
        al = (Vector(S.b(x['centre'])) - Vector(S.b(C.station_at(L, max(0, sv - 5))['centre'])))
        al.z = 0
        al = al.normalized() if al.length > 1e-6 else Vector((1, 0, 0))
        side = Vector((-al.y, al.x, 0))
        pts, uvs = [], []
        for k in range(16):
            t = 2 * math.pi * k / 16
            pts.append(c + (al * math.cos(t) + side * math.sin(t)) * 0.42)
            uvs.append((0.5 + 0.5 * math.cos(t), 0.5 + 0.5 * math.sin(t)))
        G.quad(pts, 'cut_manhole', uvs)
        if r.random() < 0.5:
            road_quad(G, sv + 8, sv + 11, u + 30, u + 38, 'plate', 0.006, sq)
        sv += r.uniform(140, 230)
    for k in range(150):   # puddles: gutters, ruts, and more of them low on the hill
        a = r.uniform(5, S1 - 20)
        lowness = 1.0 - (C.station_at(L, a)['centre'][1] - L['stations'][0]['centre'][1]) / 160.0
        if r.random() > 0.35 + 0.65 * max(0.0, min(1.0, lowness)):
            continue
        band = r.choice([(2, 16), (240, 254), (18, 34), (222, 238), (62, 76), (180, 194), (2, 16), (240, 254)])
        u = r.uniform(band[0], band[1] - 6)
        road_quad(G, a, a + r.uniform(5, 13), u, u + r.uniform(4, 10), 'road_puddle', 0.005,
                  [(r.random() * 0.3, r.random() * 0.3), (0.7 + r.random() * 0.3, r.random() * 0.3), (0.7 + r.random() * 0.3, 0.7 + r.random() * 0.3), (r.random() * 0.3, 0.7 + r.random() * 0.3)])


GAPS = []   # the road edges with no pavement beside them (the cross streets): (s, side)


def kerbs(g, marks):
    """the kerb along each road edge where a pavement is beside it (the drawn N64 ground says where): a stone strip 0.3 m wide laid on
    the game's surface (flush: the game's pavement is level with its road); a drain (a grate in the gutter, an inlet slot) every 30 m"""
    vs, fs = [], []
    for t in L['ground']:
        if t['class'] in ('pavement', 'plaza'):
            vs += [Vector(S.b(p)) for p in t['v']]
            fs.append((len(vs) - 3, len(vs) - 2, len(vs) - 1))
    pav = BVHTree.FromPolygons(vs, fs)
    st = L['stations']
    for side in ('left', 'right'):
        prev = None
        n = 0
        for k, x in enumerate(st):
            e0 = Vector(S.b(x[side]))
            c = Vector(S.b(x['centre']))
            out = Vector((e0.x - c.x, e0.y - c.y, 0)).normalized()
            hit = pav.ray_cast(Vector((e0.x, e0.y, e0.z + 5)) + out * 0.6, Vector((0, 0, -1)))
            ok = hit[0] is not None and abs(hit[0].z - e0.z) < 0.6
            if not ok:
                GAPS.append((x['s'], side))
            e = on_ground(e0)
            if ok and prev is not None:
                a, ao = prev
                up = Vector((0, 0, 0.004))
                top = [a + up, e + up, on_ground(e + out * 0.3, 0.004), on_ground(a + ao * 0.3, 0.004)]
                marks.quad(top if side == 'right' else [top[1], top[0], top[3], top[2]], 'kerb_stone')
                n += 1
                if n % 12 == 6:   # a drain
                    mid = (a + e) / 2
                    along = (e - a).normalized()
                    inn = -out
                    gr = [on_ground(q, 0.008) for q in (mid - along * 0.45, mid + along * 0.45, mid + along * 0.45 + inn * 0.45, mid - along * 0.45 + inn * 0.45)]
                    marks.quad(gr if side == 'right' else [gr[1], gr[0], gr[3], gr[2]], 'metal_dark')
            prev = (e, out) if ok else None


# ---------------------------------------------------------------- buildings
BUSINESSES = json.load(open(os.path.join(ART, 'signs.json')))['signs']
_business = [0]


def next_business(style=None):
    for k in range(len(BUSINESSES)):
        b = BUSINESSES[(_business[0] + k) % len(BUSINESSES)]
        if style is None or (b['style'] == 'blade') == (style == 'blade'):
            _business[0] = (_business[0] + k + 1) % len(BUSINESSES)
            return b
    return BUSINESSES[0]


class Frame:
    """a lot's facade frame: origin on the facade line at the lot's start, x along the street, y into the building, z up (metres)"""

    def __init__(self, lot, bvh):
        side = 1 if lot['side'] == 'left' else -1
        a, b = C.station_at(L, lot['s0']), C.station_at(L, lot['s1'])

        def on_wall(st):   # the facade on the game's own wall where it has one there (the building line, exactly), else the lot's line
            off = lot['offset']
            d = np.array([st['normal'][0] * side, st['normal'][1] * side])
            t = ko().wall_hit((st['centre'][0], st['centre'][2]), d, off + 15.0, st['centre'][1])
            if t is not None and abs(t - off) < 6.0:
                off = t
            return [st['centre'][0] + d[0] * off, st['centre'][1], st['centre'][2] + d[1] * off]
        pa, pb = on_wall(a), on_wall(b)
        for q, st_ in ((pa, a), (pb, b)):   # 12 cm behind the wall's line: the facade never stands in front of the game's wall
            q[0] += st_['normal'][0] * side * 0.4
            q[2] += st_['normal'][1] * side * 0.4
        A, B = Vector(S.b(pa)), Vector(S.b(pb))
        A.z = B.z = 0
        d = B - A
        self.width = d.length
        self.x = d.normalized()
        y = Vector((-self.x.y, self.x.x, 0))
        mid = Vector(S.b(a['centre'])) * 0.5 + Vector(S.b(b['centre'])) * 0.5
        mid.z = 0
        if (A - mid).dot(y) < 0:   # y must point away from the street
            y = -y
        flip = self.x.cross(y).z < 0   # keep the frame right handed (x to the right of a viewer facing the facade: lettering reads)
        if flip:
            A, B = B, A
            self.x = -self.x
        self.y = y
        self.o = A

        def g(p):   # the pavement's height in front of the facade
            hit = bvh.ray_cast(Vector((p.x, p.y, 400)) - self.y * 0.8, Vector((0, 0, -1)))
            return hit[0].z if hit[0] else S.b(a['centre'])[2]
        self.ga, self.gb = g(A), g(B)
        # where the game's course runs right up to this line (no wall of its own here), the facade steps back until nothing at its
        # foot is in the car's or the camera's way
        for _ in range(14):
            pts = [A.lerp(B, t) + self.y * yy + Vector((0, 0, self.ga + (self.gb - self.ga) * t + dz))
                   for t in np.linspace(0, 1, 30) for yy in (-0.25, 0.0, 0.4, 0.8, 1.2) for dz in np.arange(0.2, 6.5, 0.4)]
            if not on_course(*pts):
                break
            self.o = self.o + self.y * 0.3
            A, B = A + self.y * 0.3, B + self.y * 0.3
            self.ga, self.gb = g(A), g(B)
        self.lot = lot

    def p(self, x, y, z):
        return self.o + self.x * x + self.y * y + Vector((0, 0, z))


OPENINGS = {}   # id(frame) -> the facade's openings (hx0, hx1, hz0, hz1)
INSERTS = []    # (frame, x0, x1, z0, z1, what): what must sit in an opening (doors, transoms, shop and room interiors)


def opening_check():
    """every door, transom and interior sits inside an opening of its own facade: returns the misplaced ones"""
    bad = []
    for F, x0, x1, z0, z1, what in INSERTS:
        if not any(h[0] - 0.02 <= x0 and x1 <= h[1] + 0.02 and h[2] - 0.02 <= z0 and z1 <= h[3] + 0.02 for h in OPENINGS.get(id(F), [])):
            bad.append((what, [round(v, 2) for v in F.p((x0 + x1) / 2, 0, (z0 + z1) / 2)]))
    print('openings: %d inserts, %d outside an opening' % (len(INSERTS), len(bad)))
    return bad


def wall_with_holes(G, F, x0, x1, z0, z1, holes, m, y=0.0):
    """the facade plane y between x0..x1, z0..z1, minus rectangular holes (hx0, hx1, hz0, hz1)"""
    if y == 0.0:
        OPENINGS.setdefault(id(F), []).extend(holes)
    xs = sorted({x0, x1} | {h[0] for h in holes} | {h[1] for h in holes})
    zs = sorted({z0, z1} | {h[2] for h in holes} | {h[3] for h in holes})
    for i in range(len(xs) - 1):
        for j in range(len(zs) - 1):
            cx, cz = (xs[i] + xs[i + 1]) / 2, (zs[j] + zs[j + 1]) / 2
            if any(h[0] < cx < h[1] and h[2] < cz < h[3] for h in holes):
                continue
            G.quad([F.p(xs[i], y, zs[j]), F.p(xs[i + 1], y, zs[j]), F.p(xs[i + 1], y, zs[j + 1]), F.p(xs[i], y, zs[j + 1])], m)


def atlas_uv(cell, n=4, inset=0.02):
    cx, cy = cell % n, cell // n
    u0, v0 = (cx + inset) / n, 1 - (cy + 1 - inset) / n
    u1, v1 = (cx + 1 - inset) / n, 1 - (cy + inset) / n
    return [(u0, v0), (u1, v0), (u1, v1), (u0, v1)]


def window(G, E, F, x0, x1, z0, z1, depth, wall_m, frame_m='metal_dark', sill_m='trim', lintel=False, room=None):
    """a recessed window: reveals, a frame with a mullion, the room behind (lit or dark), a sill"""
    for (a, b) in (((x0, z0), (x1, z0)), ((x1, z0), (x1, z1)), ((x1, z1), (x0, z1)), ((x0, z1), (x0, z0))):
        G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], depth, b[1]), F.p(a[0], depth, a[1])], wall_m if a[1] == b[1] and a[1] == z1 else 'trim' if a[1] == b[1] else wall_m)
    cell = room if room is not None else R.randrange(16)
    E.quad([F.p(x0, depth, z0), F.p(x1, depth, z0), F.p(x1, depth, z1), F.p(x0, depth, z1)], 'emit_rooms', atlas_uv(cell))
    INSERTS.append((F, x0, x1, z0, z1, 'room behind a window'))
    fw = 0.05
    d = depth - 0.03
    for (cx, cz, sx, sz) in (((x0 + x1) / 2, z0 + fw / 2, x1 - x0, fw), ((x0 + x1) / 2, z1 - fw / 2, x1 - x0, fw),
                             (x0 + fw / 2, (z0 + z1) / 2, fw, z1 - z0), (x1 - fw / 2, (z0 + z1) / 2, fw, z1 - z0),
                             ((x0 + x1) / 2, (z0 + z1) / 2, 0.04, z1 - z0), ((x0 + x1) / 2, z0 + (z1 - z0) * 0.68, x1 - x0, 0.04)):
        G.box(F.p(cx, d, cz), F.x, F.y, (sx, 0.05, sz), frame_m, faces=('front', 'left', 'right', 'top', 'bottom'))
    G.box(F.p((x0 + x1) / 2, -0.04, z0 - 0.05), F.x, F.y, (x1 - x0 + 0.16, depth + 0.08, 0.08), sill_m, faces=('front', 'left', 'right', 'top', 'bottom'))
    if lintel:
        G.box(F.p((x0 + x1) / 2, -0.03, z1 + 0.11), F.x, F.y, (x1 - x0 + 0.2, 0.06, 0.22), 'trim', faces=('front', 'left', 'right', 'bottom', 'top'))


SPILL = []   # the lit shops' light: (position, direction, colour, power)
SIGNS = []   # every sign placed: (business, position) for the report


WINDOW_NEON = ('neon_open', 'neon_open_late', 'neon_hours')


def grime_band(G, F, W):
    """dirt splashed up the foot of the facade, following the pavement down the slope"""
    n = max(1, int(W / 2.0))
    g = lambda x: F.ga + (F.gb - F.ga) * x / W
    u = R.random()
    for k in range(n):
        x0, x1 = W * k / n, W * (k + 1) / n
        G.quad([F.p(x0, -0.012, g(x0) - 0.05), F.p(x1, -0.012, g(x1) - 0.05), F.p(x1, -0.012, g(x1) + 0.85), F.p(x0, -0.012, g(x0) + 0.85)],
               'cut_grime', [(u + x0 / 4, 0), (u + x1 / 4, 0), (u + x1 / 4, 1), (u + x0 / 4, 1)])


def storefront(G, E, F, x0, x1, zf, wall_m, lit=True, awning=None, business=None, top=None, signed=True, style='glass', bulk=0.45):
    """the ground floor's shop, one of a kind: full glass on a low sill, a kickplate under a transom, a recessed entry, or a shop shut
    behind its roller shutter; its interior lit in its sign's colour at its own brightness (some dim, some closed for the night); the
    fascia with its sign; over it a fabric awning, a metal canopy with downlights, a lightbox, or nothing"""
    gz0, gz1 = zf + bulk, (top if top else zf + 3.2)
    depth = {'glass': R.uniform(0.25, 0.5), 'kick': R.uniform(0.3, 0.6), 'recessed': 1.1, 'shutter': 0.3}.get(style, 0.45)
    G.box(F.p((x0 + x1) / 2, -0.02, zf + bulk / 2), F.x, F.y, (x1 - x0, 0.1, bulk), R.choice(['facade_tiles', 'trim', 'metal_dark']), faces=('front', 'top', 'left', 'right'))
    if lit and R.random() < 0.15:   # closed for the night: the lights off inside
        lit, closed = False, True
    else:
        closed = False
    for (a, b) in (((x0, gz0), (x1, gz0)), ((x1, gz0), (x1, gz1)), ((x1, gz1), (x0, gz1)), ((x0, gz1), (x0, gz0))):
        G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], depth, b[1]), F.p(a[0], depth, a[1])], 'metal_dark')
    if lit:   # the shop's room: 2.4 m deep, its walls and floor lit by a warm ceiling, the shelves on the back wall
        dd = 2.4
        row = business['shop_row'] if business else R.randrange(4)   # the shop's light: its sign's colour family
        E.quad([F.p(x0, dd, gz0), F.p(x1, dd, gz0), F.p(x1, dd, gz1), F.p(x0, dd, gz1)], R.choice(['emit_shops_dim', 'emit_shops', 'emit_shops', 'emit_shops_bright']),
               atlas_uv(row * 4 + R.randrange(4)))
        INSERTS.append((F, x0, x1, gz0, gz1, 'shop interior'))
        G.quad([F.p(x0, depth, gz0 - 0.4), F.p(x1, depth, gz0 - 0.4), F.p(x1, dd, gz0 - 0.4), F.p(x0, dd, gz0 - 0.4)], 'facade_tiles')
        G.quad([F.p(x0, depth, gz0 - 0.4), F.p(x0, dd, gz0 - 0.4), F.p(x0, dd, gz1), F.p(x0, depth, gz1)], 'plaster_grey')
        G.quad([F.p(x1, dd, gz0 - 0.4), F.p(x1, depth, gz0 - 0.4), F.p(x1, depth, gz1), F.p(x1, dd, gz1)], 'plaster_grey')
        E.quad([F.p(x1, depth, gz1), F.p(x0, depth, gz1), F.p(x0, dd, gz1), F.p(x1, dd, gz1)], 'emit_lamp', [(0, 0), (1, 0), (1, 1), (0, 1)])
        if R.random() < 0.6:   # a counter or a display table inside
            G.box(F.p((x0 + x1) / 2 + R.uniform(-0.5, 0.5), dd - 1.0, gz0 + 0.1), F.x, F.y, (min(2.4, x1 - x0 - 0.6), 0.7, 1.0), 'metal_dark')
    elif closed:   # the room behind the glass, dark
        E.quad([F.p(x0, 2.4, gz0), F.p(x1, 2.4, gz0), F.p(x1, 2.4, gz1), F.p(x0, 2.4, gz1)], 'emit_shops_off', atlas_uv(R.randrange(16)))
        INSERTS.append((F, x0, x1, gz0, gz1, 'shop interior (closed)'))
        G.quad([F.p(x0, depth, gz0 - 0.4), F.p(x1, depth, gz0 - 0.4), F.p(x1, 2.4, gz0 - 0.4), F.p(x0, 2.4, gz0 - 0.4)], 'facade_tiles')
        G.quad([F.p(x0, depth, gz0 - 0.4), F.p(x0, 2.4, gz0 - 0.4), F.p(x0, 2.4, gz1), F.p(x0, depth, gz1)], 'plaster_grey')
        G.quad([F.p(x1, 2.4, gz0 - 0.4), F.p(x1, depth, gz0 - 0.4), F.p(x1, depth, gz1), F.p(x1, 2.4, gz1)], 'plaster_grey')
        G.quad([F.p(x1, depth, gz1), F.p(x0, depth, gz1), F.p(x0, 2.4, gz1), F.p(x1, 2.4, gz1)], 'plaster_grey')
    else:   # shut: its roller shutter down
        G.quad([F.p(x0, depth, gz0), F.p(x1, depth, gz0), F.p(x1, depth, gz1), F.p(x0, depth, gz1)], 'shutter')
        G.box(F.p((x0 + x1) / 2, depth - 0.12, gz1 - 0.15), F.x, F.y, (x1 - x0, 0.25, 0.3), 'metal_grey')
    if style == 'recessed' and lit:   # the entry set back in the middle: return glass to each side
        for xx in (x0 + (x1 - x0) * 0.3, x0 + (x1 - x0) * 0.7):
            G.box(F.p(xx, depth / 2, (gz0 + gz1) / 2), F.x, F.y, (0.05, depth, gz1 - gz0), 'metal_dark', faces=('left', 'right', 'front'))
    if style == 'shutter':
        return
    n = max(2, int((x1 - x0) / R.uniform(1.2, 2.0)))
    for i in range(n + 1):
        x = x0 + (x1 - x0) * i / n
        G.box(F.p(x, depth - 0.12, (gz0 + gz1) / 2), F.x, F.y, (0.07, 0.08, gz1 - gz0), 'metal_dark', faces=('front', 'left', 'right'))
    if style == 'kick' or R.random() < 0.5:   # a transom bar
        G.box(F.p((x0 + x1) / 2, depth - 0.12, gz0 + (gz1 - gz0) * R.uniform(0.72, 0.82)), F.x, F.y, (x1 - x0, 0.08, 0.07), 'metal_dark', faces=('front', 'top', 'bottom'))
    if lit:
        col = business['glow'] if business else (1.0, 0.7, 0.4)
        tint = [0.15 + 0.7 * col[0], 0.2 + 0.7 * col[1], 0.32 + 0.7 * col[2]]   # the shop's light on the wet pavement: its colour, cooled
        tint = [c / max(tint) for c in tint]
        SPILL.append((F.p((x0 + x1) / 2, 1.4, gz1 - 0.3), (-F.y + Vector((0, 0, -0.6))).normalized(), tint, 75.0 * (x1 - x0)))
        if x1 - x0 > 2.2 and R.random() < 0.45:   # a small neon in the window (OPEN, hours), hung just behind the glass
            nw = 0.9
            nx = R.choice([x0 + 0.25, x1 - 0.25 - nw])
            nz = gz0 + R.uniform(0.9, 1.4)
            img = R.choice(WINDOW_NEON)
            E.quad([F.p(nx, depth + 0.12, nz), F.p(nx + nw, depth + 0.12, nz), F.p(nx + nw, depth + 0.12, nz + nw * 0.375),
                    F.p(nx, depth + 0.12, nz + nw * 0.375)], emit_mat('emit_' + img, img, 6.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
    za = gz1 + 0.15
    if awning:   # its front edge above where the chase camera goes over the pavement (where it never does, at the shop's head)
        za = max(za, clear_z(F.p(x0, -1.45, 0), F.p(x1, -1.45, 0), F.p((x0 + x1) / 2, -1.45, 0), F.p(x0, -0.3, 0), F.p(x1, -0.3, 0)) + 0.4)
        if za > gz1 + 1.3:
            awning = None
    if awning == 'metal':   # a flat steel canopy on two rods, downlights under it
        G.box(F.p((x0 + x1) / 2, -0.55, za), F.x, F.y, (x1 - x0 + 0.2, 1.1, 0.12), 'metal_grey')
        for xx in (x0 + 0.3, x1 - 0.3):
            G.box(F.p(xx, -0.5, za + 0.6), F.x, F.y, (0.03, 1.0, 0.03), 'metal_dark')
        for k in range(max(1, int((x1 - x0) / 1.5))):
            lx = x0 + (k + 0.5) * (x1 - x0) / max(1, int((x1 - x0) / 1.5))
            E.quad([F.p(lx - 0.1, -0.7, za - 0.061), F.p(lx + 0.1, -0.7, za - 0.061), F.p(lx + 0.1, -0.5, za - 0.061), F.p(lx - 0.1, -0.5, za - 0.061)][::-1], 'emit_lamp', [(0, 0), (1, 0), (1, 1), (0, 1)])
        SPILL.append((F.p((x0 + x1) / 2, -0.6, za - 0.2), Vector((0, 0, -1)), (1.0, 0.75, 0.5), 30.0 * (x1 - x0), 'point'))
        awning = None
    elif awning == 'lightbox':   # the fascia as a deep lightbox in the sign's colour
        col = business['glow'] if business else (1.0, 0.7, 0.4)
        G.box(F.p((x0 + x1) / 2, -0.25, za + 0.1), F.x, F.y, (x1 - x0, 0.5, 0.5), 'metal_dark', faces=('left', 'right', 'top'))
        E.quad([F.p(x0, -0.501, za - 0.15), F.p(x1, -0.501, za - 0.15), F.p(x1, -0.501, za + 0.35), F.p(x0, -0.501, za + 0.35)],
               emit_colour('lightbox_%d%d%d' % tuple(int(c * 9) for c in col), tuple(0.3 + 0.7 * c for c in col), 3.0), [(0, 0), (1, 0), (1, 1), (0, 1)])
        awning = None
        za += 0.3
    if awning:
        out = 1.4
        G.quad([F.p(x0, 0, za + 0.55), F.p(x1, 0, za + 0.55), F.p(x1, -out, za), F.p(x0, -out, za)], awning)
        G.quad([F.p(x0, -out, za), F.p(x1, -out, za), F.p(x1, -out, za - 0.3), F.p(x0, -out, za - 0.3)], awning)
        G.quad([F.p(x0, 0, za + 0.55), F.p(x0, -out, za), F.p(x0, -out, za - 0.3), F.p(x0, 0, za - 0.3)], awning)
        G.quad([F.p(x1, -out, za), F.p(x1, 0, za + 0.55), F.p(x1, 0, za - 0.3), F.p(x1, -out, za - 0.3)], awning)
    if business and signed and business['style'] != 'blade':
        w = min(x1 - x0 - 0.4, 5.6)
        h = w * business['size'][1] / business['size'][0]
        h = min(h, 1.1)
        cx, cz = (x0 + x1) / 2, max(za + 0.75 + h / 2 if (awning or za > gz1 + 0.2) else gz1 + 0.75, gz1 + 0.75)
        G.box(F.p(cx, -0.09, cz), F.x, F.y, (w + 0.1, 0.18, h + 0.1), 'metal_dark', faces=('left', 'right', 'top', 'bottom'))
        E.quad([F.p(cx - w / 2, -0.181, cz - h / 2), F.p(cx + w / 2, -0.181, cz - h / 2), F.p(cx + w / 2, -0.181, cz + h / 2), F.p(cx - w / 2, -0.181, cz + h / 2)],
               emit_mat('emit_' + business['name'], business['name'], 10.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
        SIGNS.append((business['text'], tuple(F.p(cx, -0.2, cz))))


def blade_sign(G, E, F, x, z, business):
    """a vertical sign on a bracket, perpendicular to the facade, lettered on both faces"""
    w, h, t = 1.1, 5.2, 0.22
    c = F.p(x, -0.25 - w / 2, z)
    G.box(c, F.y, F.x, (w + 0.08, t, h + 0.08), 'metal_dark', faces=('top', 'bottom', 'left', 'right'))
    m = emit_mat('emit_' + business['name'], business['name'], 10.0).name
    for side in (-1, 1):
        n = F.x * side
        a = (-n).cross(Vector((0, 0, 1)))   # the right of a viewer facing this face
        p0 = c + n * (t / 2 + 0.001)
        G2 = E
        G2.quad([p0 - a * w / 2 + Vector((0, 0, -h / 2)), p0 + a * w / 2 + Vector((0, 0, -h / 2)), p0 + a * w / 2 + Vector((0, 0, h / 2)),
                 p0 - a * w / 2 + Vector((0, 0, h / 2))], m, [(0, 0), (1, 0), (1, 1), (0, 1)])
    for dz in (-h / 2 + 0.4, h / 2 - 0.4):
        G.box(F.p(x, -0.15, z + dz), F.x, F.y, (0.06, 0.3, 0.06), 'metal_dark')
    SIGNS.append((business['text'], tuple(c)))


PROPS = []   # (kind, matrix) of placed props: 'ac', 'fire_escape'


def steps(G, F, cx, w, g, top):
    """a flight of steps from the pavement (g) up to top, set into the building behind the facade at cx (a recessed entrance: the
    pavement in front of it is the game's course), w wide (0.17 m risers, 0.3 m treads); returns its run"""
    n = max(1, int(math.ceil((top - g) / 0.17)))
    rise = (top - g) / n
    for i in range(n):
        h = g + (i + 1) * rise
        G.box(F.p(cx, (i + 0.5) * 0.3, (g - 0.15 + h) / 2), F.x, F.y, (w, 0.3, h - (g - 0.15)), 'trim', faces=('front', 'top'))
    return n * 0.3


def plinth(G, F, x0, x1, gf, f, gap=None):
    """the plinth under a street floor, from the pavement (gf(x)) to the floor f, flush with the facade; a gap for recessed steps"""
    for a, b in ([(x0, x1)] if not gap else [(x0, gap[0]), (gap[1], x1)]):
        if b - a > 0.01:
            G.quad([F.p(a, 0, gf(a) - 0.3), F.p(b, 0, gf(b) - 0.3), F.p(b, 0, f), F.p(a, 0, f)], 'trim')


def railing(G, F, x0, x1, y, z0, h=0.95):
    G.box(F.p((x0 + x1) / 2, y, z0 + h), F.x, F.y, (x1 - x0, 0.05, 0.05), 'metal_dark')
    k = x0
    while k <= x1 + 1e-6:
        G.box(F.p(k, y, z0 + h / 2), F.x, F.y, (0.025, 0.025, h), 'metal_dark')
        k += 0.13


def street_floor(G, E, F, W, zt, wall, t, biz, awn):
    """the street floor along the slope: cut into parts no more than ~0.9 m apart in height, each part at its own floor level with
    its own way in from the pavement: a shop front (stepping down the hill), a door with steps, a stoop up to a raised floor with a
    basement window behind a railing, a garage door; under each floor a low stepped plinth to the pavement, never a blank wall"""
    ga, gb = F.ga, F.gb
    g = lambda x: ga + (gb - ga) * x / W
    rise = abs(gb - ga)
    # fronts of one to three bays (a bay 2.4-3.2 m), never more than 0.9 m of the slope apart
    xs = [0.0]
    while W - xs[-1] > 0.1:
        w = R.choice([1, 1, 2, 2, 3]) * R.uniform(2.4, 3.2)
        if rise > 0:
            w = min(w, max(2.4, 0.9 * W / rise))
        nxt = xs[-1] + w
        if W - nxt < 2.2:
            nxt = W
        xs.append(min(nxt, W))
    nseg = len(xs) - 1
    kinds = []
    for k in range(nseg):
        w = xs[k + 1] - xs[k]
        if t == 'tower' or t == 'tiled':
            kinds.append(R.choice(['shop', 'shop', 'door']) if w > 2.8 else 'door')
        else:
            kinds.append(R.choice(['shop', 'shop', 'shop', 'shop', 'door', 'door', 'garage', 'alley', 'blank']) if w > 3.4 else R.choice(['door', 'shop', 'blank']))
    if biz and 'shop' not in kinds:
        kinds[max(range(nseg), key=lambda k: xs[k + 1] - xs[k])] = 'shop'
    signed = False
    for k in range(nseg):
        x0, x1 = xs[k], xs[k + 1]
        f = max(g(x0), g(x1)) + 0.05
        cx = (x0 + x1) / 2
        kind = kinds[k]
        if kind != 'door' or g(cx) >= f - 0.12:
            plinth(G, F, x0, x1, g, f)
        if kind == 'shop':
            style = R.choice(['glass', 'glass', 'kick', 'recessed', 'shutter'])
            bulk = {'glass': 0.25, 'kick': 0.6, 'recessed': 0.35, 'shutter': 0.25}[style]
            top = min(f + R.uniform(2.8, 3.6), zt - 0.9)
            hx0, hx1 = x0 + R.uniform(0.25, 0.6), x1 - R.uniform(0.25, 0.6)
            wall_with_holes(G, F, x0, x1, f, zt, [(hx0, hx1, f + bulk, top)], wall)
            sb = biz if (biz and not signed) else next_business('box')   # every shop its own business, its own sign
            signed = True
            canopy = R.choice([None, None, 'fabric', 'fabric', 'metal', 'lightbox'])
            a = (awn or R.choice(['fabric_red', 'fabric_teal', 'fabric_maroon', 'fabric_black', 'fabric_navy', 'fabric_green'])) if canopy == 'fabric' else canopy
            if zt - top < 1.35:   # no room for an awning under the sign
                a = None
            storefront(G, E, F, hx0, hx1, f, wall, lit=style != 'shutter', awning=a, business=sb, top=top, style=style, bulk=bulk)
        elif kind == 'alley':   # a gated passage between the buildings: dark, a lamp over its gate
            gw = min(2.6, x1 - x0 - 0.8)
            wall_with_holes(G, F, x0, x1, f, zt, [(cx - gw / 2, cx + gw / 2, f, f + 3.2)], wall)
            for (a, b) in (((cx - gw / 2, f), (cx - gw / 2, f + 3.2)), ((cx + gw / 2, f + 3.2), (cx + gw / 2, f)), ((cx - gw / 2, f + 3.2), (cx + gw / 2, f + 3.2))):
                G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], 6.0, b[1]), F.p(a[0], 6.0, a[1])], 'brick_dark')
            G.quad([F.p(cx - gw / 2, 0, f), F.p(cx + gw / 2, 0, f), F.p(cx + gw / 2, 6.0, f), F.p(cx - gw / 2, 6.0, f)], 'road_patch_dark')
            G.quad([F.p(cx - gw / 2, 6.0, f), F.p(cx + gw / 2, 6.0, f), F.p(cx + gw / 2, 6.0, f + 3.2), F.p(cx - gw / 2, 6.0, f + 3.2)], 'metal_dark')
            gx = cx - gw / 2 + 0.06
            while gx < cx + gw / 2:
                G.box(F.p(gx, 0.25, f + 1.2), F.x, F.y, (0.025, 0.025, 2.4), 'metal_dark')
                gx += 0.13
            G.box(F.p(cx, 0.25, f + 2.4), F.x, F.y, (gw, 0.04, 0.06), 'metal_dark')
            SPILL.append((F.p(cx, 2.0, f + 3.0), Vector((0, 0, -1)), (1.0, 0.6, 0.3), 30.0, 'point'))
            INSERTS.append((F, cx - gw / 2, cx + gw / 2, f, f + 3.2, 'alley'))
        elif kind == 'blank':   # a plain stretch of wall (a side of a hall, a party wall)
            wall_with_holes(G, F, x0, x1, f, zt, [], wall)
        elif kind == 'door' and g(cx) < f - 0.12 and on_course(*[F.p(cx + a_, b_, g(cx) + c_) for a_ in (-0.6, 0, 0.6) for b_ in (0.05, 0.4, 0.8)
                                                                  for c_ in (0.2, 1.0, 2.0)]):
            wall_with_holes(G, F, x0, x1, f, zt, [], wall)   # steps set into the wall here would stand in the chase camera's reach
            plinth(G, F, x0, x1, g, f)
        elif kind == 'door':
            raised = g(cx) < f - 0.12
            vx = R.choice([x0 + 0.65, x1 - 0.65]) if (not raised and x1 - x0 > 3.4 and R.random() < 0.5) else None
            holes = [(cx - 0.6, cx + 0.6, f, f + 2.3), (cx - 0.6, cx + 0.6, f + 2.45, f + 2.95)]
            if vx is not None:
                holes.append((vx - 0.5, vx + 0.5, f, f + 2.0))
            wall_with_holes(G, F, x0, x1, f, zt, holes, wall)
            if raised:   # steps up to it, set into the building
                plinth(G, F, x0, x1, g, f, (cx - 0.6, cx + 0.6))
                run = steps(G, F, cx, 1.2, g(cx), f)
                door(G, E, F, cx, f, run + 0.4, g(cx))
            else:
                door(G, E, F, cx, f)
                if vx is not None:   # a drinks machine in a niche in the wall beside the door
                    vending(G, E, F, vx, f)
        else:   # a garage door
            gw = min(2.8, x1 - x0 - 0.7)
            wall_with_holes(G, F, x0, x1, f, zt, [(cx - gw / 2, cx + gw / 2, f, f + 2.6)], wall)
            for (a, b) in (((cx - gw / 2, f), (cx - gw / 2, f + 2.6)), ((cx + gw / 2, f + 2.6), (cx + gw / 2, f)), ((cx - gw / 2, f + 2.6), (cx + gw / 2, f + 2.6))):
                G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], 0.25, b[1]), F.p(a[0], 0.25, a[1])], 'trim')
            G.quad([F.p(cx - gw / 2, 0.25, f), F.p(cx + gw / 2, 0.25, f), F.p(cx + gw / 2, 0.25, f + 2.6), F.p(cx - gw / 2, 0.25, f + 2.6)], 'shutter')
            SPILL.append((F.p(cx, -0.3, f + 2.9), (-F.y + Vector((0, 0, -1.2))).normalized(), (1.0, 0.62, 0.3), 25.0, 'point'))


def vending(G, E, F, x, g):
    """a drinks vending machine in a niche in the facade (its front flush with the wall: the pavement is the game's course): the
    niche's reveals, the lit front, its cool light on the pavement"""
    for (a, b) in (((x - 0.5, g), (x - 0.5, g + 2.0)), ((x + 0.5, g + 2.0), (x + 0.5, g)), ((x - 0.5, g + 2.0), (x + 0.5, g + 2.0))):
        G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], 0.06, b[1]), F.p(a[0], 0.06, a[1])], 'metal_dark')
    img = R.choice(['vending_a', 'vending_b'])
    E.quad([F.p(x - 0.45, 0.06, g + 0.05), F.p(x + 0.45, 0.06, g + 0.05), F.p(x + 0.45, 0.06, g + 1.85), F.p(x - 0.45, 0.06, g + 1.85)],
           emit_mat('emit_' + img, img, 3.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
    SPILL.append((F.p(x, -1.1, g + 1.2), (-F.y + Vector((0, 0, -0.5))).normalized(), (0.75, 0.9, 1.0), 30.0, 'point'))


def door(G, E, F, cx, f, depth=0.4, bottom=None):
    """a recessed entrance door (depth behind the facade; its reveals down to `bottom` where steps lead up to it): reveals, the door,
    a lit transom above it, a wall lamp"""
    zb = f if bottom is None else bottom
    for (a, b) in (((cx - 0.6, zb), (cx - 0.6, f + 2.3)), ((cx + 0.6, f + 2.3), (cx + 0.6, zb)), ((cx - 0.6, f + 2.3), (cx + 0.6, f + 2.3))):
        G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], depth, b[1]), F.p(a[0], depth, a[1])], 'trim')
    if depth > 0.45:   # the landing
        G.box(F.p(cx, depth - 0.2, f - 0.1), F.x, F.y, (1.2, 0.4, 0.2), 'trim', faces=('top',))
    G.quad([F.p(cx - 0.6, depth, f), F.p(cx + 0.6, depth, f), F.p(cx + 0.6, depth, f + 2.3), F.p(cx - 0.6, depth, f + 2.3)], R.choice(['door_wood', 'door_dark']))
    G.box(F.p(cx, depth - 0.01, f + 0.15), F.x, F.y, (1.1, 0.02, 0.25), 'metal_grey', faces=('front', 'top'))
    G.box(F.p(cx, depth - 0.01, f + 1.6), F.x, F.y, (0.7, 0.02, 0.5), 'glass_dark', faces=('front',))
    G.box(F.p(cx + 0.35, depth - 0.04, f + 1.05), F.x, F.y, (0.05, 0.05, 0.3), 'metal_grey')
    # the transom over the door: a fanlight in its own opening (reveals, a frame, two glazing bars), the hall's warm light through
    # frosted glass: no picture of a room
    for (a, b) in (((cx - 0.6, f + 2.45), (cx - 0.6, f + 2.95)), ((cx + 0.6, f + 2.95), (cx + 0.6, f + 2.45)), ((cx - 0.6, f + 2.95), (cx + 0.6, f + 2.95)),
                   ((cx + 0.6, f + 2.45), (cx - 0.6, f + 2.45))):
        G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], 0.15, b[1]), F.p(a[0], 0.15, a[1])], 'trim')
    E.quad([F.p(cx - 0.6, 0.15, f + 2.45), F.p(cx + 0.6, 0.15, f + 2.45), F.p(cx + 0.6, 0.15, f + 2.95), F.p(cx - 0.6, 0.15, f + 2.95)], 'emit_fanlight', [(0, 0), (1, 0), (1, 1), (0, 1)])
    for bx in (cx - 0.2, cx + 0.2):
        G.box(F.p(bx, 0.13, f + 2.7), F.x, F.y, (0.04, 0.03, 0.5), 'metal_dark', faces=('front', 'left', 'right'))
    INSERTS.append((F, cx - 0.6, cx + 0.6, f + 2.45, f + 2.95, 'transom'))
    INSERTS.append((F, cx - 0.6, cx + 0.6, f, f + 2.3, 'door'))
    G.box(F.p(cx + 0.95, -0.08, f + 2.5), F.x, F.y, (0.18, 0.16, 0.28), 'metal_dark')
    E.quad([F.p(cx + 0.87, -0.161, f + 2.4), F.p(cx + 1.03, -0.161, f + 2.4), F.p(cx + 1.03, -0.161, f + 2.6), F.p(cx + 0.87, -0.161, f + 2.6)], 'emit_lamp', [(0, 0), (1, 0), (1, 1), (0, 1)])
    SPILL.append((F.p(cx + 0.95, -0.35, f + 2.4), (-F.y + Vector((0, 0, -1))).normalized(), (1.0, 0.6, 0.28), 18.0, 'point'))


def side_walls(G, E, F, W, D, zb, z_upper, top, fh, wall):
    """the two side walls; where a neighbour does not hide them they show, so their upper floors have plain punched windows
    (no frames) along the front two thirds"""
    for x, sgn in ((0.0, -1), (W, 1)):
        # a side wall in its own frame: u along +y (into the building) for x = W, along -y for x = 0 (outward normals)
        holes = []
        nf = int((top - z_upper) / fh)
        for f in range(nf):
            zz = z_upper + f * fh
            for k in range(max(1, int(D * 0.66 / 3.2))):
                c = 1.8 + k * 3.2
                holes.append((c - 0.6, c + 0.6, zz + 0.9, zz + 2.5))
        ys = sorted({0.0, D} | {h[0] for h in holes} | {h[1] for h in holes})
        zs = sorted({zb, top} | {h[2] for h in holes} | {h[3] for h in holes})
        for i in range(len(ys) - 1):
            for j in range(len(zs) - 1):
                cy, cz = (ys[i] + ys[i + 1]) / 2, (zs[j] + zs[j + 1]) / 2
                if any(h[0] < cy < h[1] and h[2] < cz < h[3] for h in holes):
                    continue
                q = [F.p(x, ys[i], zs[j]), F.p(x, ys[i + 1], zs[j]), F.p(x, ys[i + 1], zs[j + 1]), F.p(x, ys[i], zs[j + 1])]
                G.quad(q if sgn > 0 else [q[1], q[0], q[3], q[2]], wall)
        inset = F.x * (-0.2 * sgn)
        for (y0, y1, z0, z1) in holes:
            a, b = F.p(x, y0, z0), F.p(x, y1, z0)
            c, d = F.p(x, y1, z1), F.p(x, y0, z1)
            for (p, q) in ((a, b), (b, c), (c, d), (d, a)):
                G.quad([p, q, q + inset, p + inset] if sgn > 0 else [q, p, p + inset, q + inset], 'trim')
            back = [a + inset, b + inset, c + inset, d + inset]
            E.quad(back if sgn > 0 else [back[1], back[0], back[3], back[2]], 'emit_rooms', atlas_uv(R.randrange(16)))


FAMILY_TYPE = {'brick': 'brick', 'brick_brown': 'brick', 'stucco': 'plaster', 'stucco_warm': 'plaster', 'stucco_colour': 'plaster',
               'concrete': 'tiled', 'glass': 'tower'}


def lot_wall(li, t, P):
    """the facade material for a lot from the original's: its family's PBR set in the original's colour (a little deeper for the
    night): our own textures, the original's colour family"""
    fam, col = P['family'], np.array(P['colour'])
    base = {'brick': 'brick_red' if col[0] > col[2] * 1.25 else 'brick_brown', 'plaster': 'stucco' if col.mean() > 0.55 else 'painted',
            'tiled': 'stone', 'tower': 'concrete_panels'}[t]
    tid, tile = {'brick_red': ('brick_wall_10', 2.2), 'brick_brown': ('dark_brick_wall', 2.4), 'stucco': ('beige_wall_001', 2.4),
                 'painted': ('painted_plaster_wall', 2.5), 'stone': ('concrete_wall_003', 2.6), 'concrete_panels': ('concrete_tile_facade', 3.0)}[base]
    name = 'wall_lot%02d' % li
    if name not in TILE:
        tint = np.clip(col / max(col.max(), 1e-3) * min(0.9, 0.35 + col.max()), 0.12, 0.92) * (1.6 if base == 'concrete_panels' else 1.0)
        TILE[name] = (tid, tile, tuple(float(v) for v in np.clip(tint, 0.05, 1.6)), 0.85, 0.0)
    return name


def building(G, E, F, lot, feature=None, depth=None, P=None, li=0):
    """a lot's building; with P (the original's building there, measured: n64_remaster.lot_params) its type from the original's
    material family, its height and storeys from the original's, its wall in the original's colour family, its bays from the
    original's window density"""
    t = lot['type']
    if P:
        t = FAMILY_TYPE.get(P['family'], t)
        if P['family'] == 'glass' and P['height_m'] < 25:   # a dark facade low down: dark masonry, not a curtain wall
            t = 'tiled'
    W = F.width
    ga, gb = F.ga, F.gb
    zf = max(ga, gb) + 0.05
    zb = min(ga, gb) - 14.0   # the side and back walls down into the ground behind (a hill falls away behind a block)
    h64 = max(lot['n64_height'], 30) * FT
    gfh = 4.6
    fh = {'brick': 3.3, 'plaster': 3.3, 'tower': 3.7, 'tiled': 3.5}[t]
    if P:   # the original's height: its storeys at ours
        nf = max(1, int(round((P['height_m'] - gfh) / fh)))
    elif t == 'tower':
        nf = max(6, int((h64 + R.uniform(8, 30) - gfh) / fh))
    elif t == 'plaster':
        nf = max(2, min(4, int((h64 - gfh) / fh)))
    else:
        nf = max(3, min(7, int((h64 - gfh) / fh)))
    top = zf + gfh + nf * fh
    D = depth or (22.0 if t == 'tower' else 16.0)
    wall = {'brick': R.choice(['brick', 'brick_dark', 'brick_red', 'brick_brown']), 'plaster': R.choice(['plaster_ochre', 'plaster_teal', 'plaster_rose', 'plaster_grey', 'plaster_slate', 'plaster_weathered',
                                                                         'plaster_weathered', 'stucco', 'stucco']),
            'tower': 'concrete_panels', 'tiled': R.choice(['facade_tiles', 'tile_green', 'stone'])}[t]
    if P:
        wall = lot_wall(li, t, P)
    # sides and back (plain), the roof
    for (xa, xb) in ((0, 0), (W, W)):
        pass
    side_walls(G, E, F, W, D, zb, zf + gfh, top, fh, wall)
    G.quad([F.p(W, D, zb), F.p(0, D, zb), F.p(0, D, top), F.p(W, D, top)], wall)
    G.quad([F.p(0, 0, top), F.p(W, 0, top), F.p(W, D, top), F.p(0, D, top)], 'roof')
    # the street floor: stepped down the slope, every part with its way in (street_floor)
    lit = R.random() > 0.12
    biz = next_business('box') if lit else None
    awn = R.choice([None, 'fabric_red', 'fabric_green', 'fabric_navy', 'fabric_teal', 'fabric_maroon']) if t in ('brick', 'plaster') else None
    street_floor(G, E, F, W, zf + gfh, wall if t != 'tower' else 'trim', t, biz, awn)
    grime_band(G, F, W)
    # the upper floors: bays of windows
    bay = {'brick': 2.6, 'plaster': 3.0, 'tower': 3.2, 'tiled': 3.0}[t]
    if P and P['win_density'] > 0:   # the original's window rhythm: its windows per square metre as our bays
        bay = float(np.clip(1.0 / math.sqrt(P['win_density'] * 1.4), 2.0, 4.5))
    nb = max(1, int((W - 1.0) / bay))
    bw = (W - 1.0) / nb
    z = zf + gfh
    if t == 'tower':
        # ribbon windows: one long opening per floor, fins between the bays
        for f in range(nf):
            zz = z + f * fh
            h0, h1 = zz + 0.9, zz + fh - 0.35
            wall_with_holes(G, F, 0, W, zz, zz + fh, [(0.5, W - 0.5, h0, h1)], wall)
            for (a, b) in (((0.5, h0), (W - 0.5, h0)), ((W - 0.5, h1), (0.5, h1)), ((W - 0.5, h0), (W - 0.5, h1)), ((0.5, h1), (0.5, h0))):
                G.quad([F.p(a[0], 0, a[1]), F.p(b[0], 0, b[1]), F.p(b[0], 0.3, b[1]), F.p(a[0], 0.3, a[1])], 'trim')
            for k in range(nb):
                E.quad([F.p(0.5 + k * bw, 0.3, h0), F.p(0.5 + (k + 1) * bw, 0.3, h0), F.p(0.5 + (k + 1) * bw, 0.3, h1), F.p(0.5 + k * bw, 0.3, h1)],
                       'emit_rooms', atlas_uv(R.randrange(16)))
                INSERTS.append((F, 0.5 + k * bw, 0.5 + (k + 1) * bw, h0, h1, 'room behind a ribbon window'))
            for k in range(nb + 1):
                G.box(F.p(0.5 + k * bw, -0.11, zz + fh / 2), F.x, F.y, (0.18, 0.22 if zz < clear_z(F.p(0.5 + k * bw, -0.5, 0)) else 0.45, fh), 'metal_grey', faces=('front', 'left', 'right'))
        # the crown: a setback and a lit band
        G.box(F.p(W / 2, -0.15, top + 0.5), F.x, F.y, (W + 0.3, 0.6, 1.0), 'metal_grey', faces=('front', 'top', 'left', 'right', 'bottom'))
        if feature == 'screen':
            sw = min(W - 2, 12.0)
            sh = sw * 9 / 16
            cz = max(zf + gfh + min(nf * fh - sh - 2, 9), clear_z(F.p(W / 2 - sw / 2, -0.7, 0), F.p(W / 2 + sw / 2, -0.7, 0)) + 0.2) + sh / 2   # its frame clear of the chase camera
            G.box(F.p(W / 2, -0.35, cz), F.x, F.y, (sw + 0.6, 0.5, sh + 0.6), 'metal_dark', faces=('left', 'right', 'top', 'bottom', 'front'))
            E.quad([F.p(W / 2 - sw / 2, -0.61, cz - sh / 2), F.p(W / 2 + sw / 2, -0.61, cz - sh / 2), F.p(W / 2 + sw / 2, -0.61, cz + sh / 2),
                    F.p(W / 2 - sw / 2, -0.61, cz + sh / 2)], emit_mat('emit_screen', 'screen_nightfall', 5.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
            SIGNS.append(('big screen (NIGHTFALL)', tuple(F.p(W / 2, -0.6, cz))))
    else:
        depth = {'brick': 0.3, 'plaster': 0.22, 'tiled': 0.45}[t]
        wh = {'brick': 1.9, 'plaster': 1.7, 'tiled': 2.2}[t]
        ww = bw * {'brick': 0.5, 'plaster': 0.55, 'tiled': 0.72}[t]
        rows = []
        for f in range(nf):
            zz = z + f * fh
            holes = []
            for k in range(nb):
                cx = 0.5 + (k + 0.5) * bw
                holes.append((cx - ww / 2, cx + ww / 2, zz + 0.9, zz + 0.9 + wh))
            wall_with_holes(G, F, 0, W, zz, zz + fh, holes, wall)
            for hx0, hx1, hz0, hz1 in holes:
                window(G, E, F, hx0, hx1, hz0, hz1, depth, wall, lintel=(t == 'brick'))
                if R.random() < 0.45:   # rain streaks down from the sill
                    sl = R.uniform(0.9, 1.8)
                    u0 = R.random()
                    G.quad([F.p(hx0 + 0.05, -0.008, hz0 - 0.1 - sl), F.p(hx1 - 0.05, -0.008, hz0 - 0.1 - sl), F.p(hx1 - 0.05, -0.008, hz0 - 0.1),
                            F.p(hx0 + 0.05, -0.008, hz0 - 0.1)], 'cut_streaks', [(u0, 0), (u0 + (hx1 - hx0) / 1.2, 0), (u0 + (hx1 - hx0) / 1.2, 1), (u0, 1)])
                if t != 'tiled' and R.random() < 0.12:
                    PROPS.append(('ac', F.p((hx0 + hx1) / 2, -0.22, hz0 - 0.55), F.x))
            if t == 'tiled' and f % 2 == 1 and zz > clear_z(F.p(0.6, -1.3, 0), F.p(W / 2, -1.3, 0), F.p(W - 0.6, -1.3, 0)) + 0.1:   # balconies (clear of the chase camera): a slab and a rail
                G.box(F.p(W / 2, -0.6, zz + 0.1), F.x, F.y, (W - 1.2, 1.2, 0.2), 'trim')
                G.box(F.p(W / 2, -1.17, zz + 0.65), F.x, F.y, (W - 1.2, 0.04, 0.9), 'metal_dark', faces=('front', 'back', 'top'))
            rows.append(zz)
            # a string course between floors (brick, plaster)
            if t in ('brick', 'plaster'):
                G.box(F.p(W / 2, -0.05, zz + 0.05), F.x, F.y, (W, 0.1, 0.1), 'trim', faces=('front', 'top', 'bottom', 'left', 'right'))
        if t == 'tiled':
            for k in range(nb + 1):
                G.box(F.p(0.5 + k * bw, -0.1, z + nf * fh / 2), F.x, F.y, (0.12, 0.2, nf * fh), 'metal_dark', faces=('front', 'left', 'right'))
        # the cornice: a projecting band and a dentil course
        if t in ('brick', 'plaster'):
            deep = top - 0.5 > clear_z(F.p(0.2, -0.5, 0), F.p(W / 2, -0.5, 0), F.p(W - 0.2, -0.5, 0))   # shallow where the camera can reach it
            G.box(F.p(W / 2, -0.2 if deep else -0.12, top - 0.25), F.x, F.y, (W + 0.4, 0.5 if deep else 0.34, 0.5), 'trim', faces=('front', 'top', 'bottom', 'left', 'right'))
            G.box(F.p(W / 2, -0.1, top - 0.62), F.x, F.y, (W + 0.1, 0.22, 0.22), 'trim', faces=('front', 'bottom', 'left', 'right'))
        if t == 'brick' and nf >= 3 and W > 7 and R.random() < 0.7:
            PROPS.append(('fire_escape', F.p(W / 2, -0.75, max(z, clear_z(F.p(1.0, -1.6, 0), F.p(W / 2, -1.6, 0), F.p(W - 1.0, -1.6, 0)) + 0.2)), F.x, nf))   # its drop ladder raised, as they are
    # a blade sign on some fronts
    if t in ('brick', 'plaster', 'tiled', 'tower') and R.random() < 0.8 and nf >= 2:
        b = next_business('blade')
        bx = R.choice([0.6, W - 0.6])
        blade_sign(G, E, F, bx, max(zf + gfh + 2.9, clear_z(F.p(bx, -0.3, 0), F.p(bx, -0.9, 0), F.p(bx, -1.5, 0)) + 0.15 + 2.7), b)   # its foot clear of the chase camera
    # signs higher up: a wall box sign on the upper floors of most fronts, rooftop letters on some
    if nf >= 2 and W > 5 and R.random() < 0.75:
        b = next_business('box')
        zz = zf + gfh + fh * R.randint(1, max(1, min(nf - 1, 4))) - 0.4
        w = min(W - 1.2, 4.2)
        h = w * b['size'][1] / b['size'][0]
        cx = R.uniform(w / 2 + 0.6, W - w / 2 - 0.6) if W - w > 1.2 else W / 2
        G.box(F.p(cx, -0.12, zz), F.x, F.y, (w + 0.1, 0.24, h + 0.1), 'metal_dark', faces=('left', 'right', 'top', 'bottom'))
        E.quad([F.p(cx - w / 2, -0.241, zz - h / 2), F.p(cx + w / 2, -0.241, zz - h / 2), F.p(cx + w / 2, -0.241, zz + h / 2), F.p(cx - w / 2, -0.241, zz + h / 2)],
               emit_mat('emit_' + b['name'], b['name'], 10.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
        SIGNS.append((b['text'], tuple(F.p(cx, -0.25, zz))))
    if t != 'tower' and W > 8 and R.random() < 0.3:
        b = next_business('box')
        w = min(W - 1.0, 8.0)
        h = w * b['size'][1] / b['size'][0] * 1.3
        for dx in (-w * 0.35, w * 0.35):
            G.box(F.p(W / 2 + dx, 0.6, top + h / 2 + 0.3), F.x, F.y, (0.1, 0.1, h + 0.6), 'metal_grey')
        G.box(F.p(W / 2, 0.5, top + 0.6 + h / 2), F.x, F.y, (w + 0.1, 0.12, h + 0.1), 'metal_dark', faces=('back', 'left', 'right', 'top', 'bottom'))
        E.quad([F.p(W / 2 - w / 2, 0.439, top + 0.6), F.p(W / 2 + w / 2, 0.439, top + 0.6), F.p(W / 2 + w / 2, 0.439, top + 0.6 + h), F.p(W / 2 - w / 2, 0.439, top + 0.6 + h)],
               emit_mat('emit_' + b['name'], b['name'], 10.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
        SIGNS.append((b['text'] + ' (rooftop)', tuple(F.p(W / 2, 0.4, top + h))))
    # rooftop: a stair house, AC boxes, a water tank on some
    if t != 'tower' and R.random() < 0.6:
        G.box(F.p(W * R.uniform(0.3, 0.7), D * 0.6, top + 1.3), F.x, F.y, (min(3.5, W * 0.4), 3.0, 2.6), 'corrugated')
    return top


def billboard(G, E, F, top):
    """a billboard on a steel frame on the roof: legs, a catwalk, the print, three lamps lighting it"""
    W = min(F.width - 1, 11.0)
    h = W * 3 / 8
    z0 = top + 1.2
    for x in (F.width / 2 - W / 2 + 0.6, F.width / 2, F.width / 2 + W / 2 - 0.6):
        G.box(F.p(x, 1.2, top + 0.6), F.x, F.y, (0.2, 0.2, 1.2 + h), 'metal_grey')
        G.box(F.p(x, 2.0, top + h / 2), F.x, F.y, (0.12, 1.6, 0.12), 'metal_grey')
    G.box(F.p(F.width / 2, 0.6, z0 - 0.1), F.x, F.y, (W, 1.0, 0.08), 'metal_grey')
    G.box(F.p(F.width / 2, 1.2, z0 + h / 2), F.x, F.y, (W + 0.2, 0.15, h + 0.2), 'metal_dark', faces=('back', 'top', 'bottom', 'left', 'right'))
    m = mat_plain_image('billboard_print', 'billboard_solar')
    G.quad([F.p(F.width / 2 - W / 2, 1.12, z0), F.p(F.width / 2 + W / 2, 1.12, z0), F.p(F.width / 2 + W / 2, 1.12, z0 + h),
            F.p(F.width / 2 - W / 2, 1.12, z0 + h)], m.name, [(0, 0), (1, 0), (1, 1), (0, 1)])
    for k in (-1, 0, 1):
        p = F.p(F.width / 2 + k * W / 3, 0.1, z0 - 0.2)
        G.box(p, F.x, F.y, (0.4, 0.3, 0.15), 'metal_dark')
        SPILL.append((p + Vector((0, 0, 0.1)), (F.y + Vector((0, 0, 1.6))).normalized(), (1.0, 0.95, 0.85), 220.0, 'spot'))
    SIGNS.append(('billboard (SOLAR FIZZ)', tuple(F.p(F.width / 2, 1.1, z0 + h / 2))))


def mat_plain_image(name, img):
    if name in MATS:
        return MATS[name]
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    tex = nt.nodes.new('ShaderNodeTexImage')
    tex.image = image(os.path.join(ART, img + '.png'))
    tex.name = 'albedo'
    nt.links.new(tex.outputs['Color'], nt.nodes['Principled BSDF'].inputs['Base Color'])
    nt.nodes['Principled BSDF'].inputs['Roughness'].default_value = 0.5
    MATS[name] = m
    return m


SKIPPED_LOTS = []
LOT_PARAMS = {}       # lot index -> the original's building there, measured (n64_remaster.lot_params)
ORIGINAL_TOWERS = []  # the original's skyline towers, measured (n64_remaster.towers)


def build_buildings(col, bvh):
    G, E = Geo('buildings'), Geo('lit')
    Gn, En = Geo('buildings_n64'), Geo('lit_n64')
    emit_mat('emit_rooms', 'rooms', 1.4)
    emit_mat('emit_shops', 'shops', 1.7)
    emit_mat('emit_shops_dim', 'shops', 0.9)
    emit_mat('emit_shops_bright', 'shops', 2.6)
    emit_mat('emit_shops_off', 'shops', 0.06)
    emit_mat('emit_fanlight', 'lamp_lens', 0.9)
    emit_mat('emit_lamp', 'lamp_lens', 9.0)
    lots = L['lots']
    # the feature tower (the big screen): the tallest tower lot the hill straight looks at; the billboard: a low roof by the corner
    towers = [i for i, l in enumerate(lots) if l['type'] == 'tower']
    feature = max(towers, key=lambda i: lots[i]['n64_height']) if towers else -1
    low = [i for i, l in enumerate(lots) if l['type'] in ('plaster', 'brick') and l['s0'] < 700]
    board = low[0] if low else -1
    tops = []
    parts = []   # the lots, split where the original's roofline steps (a lower wing, a taller end): each part its own height
    for i, lot in enumerate(lots):
        P = LOT_PARAMS.get(i)
        rl = P.get('roofline_m') if P else None
        if rl and max(rl) - min(rl) > 3.5 and lot['s1'] - lot['s0'] > 30:
            k0 = 0
            for k in range(1, 4):
                if k == 3 or abs(rl[k] - rl[k0]) > 3.5:
                    sub = dict(lot, s0=lot['s0'] + (lot['s1'] - lot['s0']) * k0 / 3, s1=lot['s0'] + (lot['s1'] - lot['s0']) * k / 3)
                    parts.append((i, sub, dict(P, height_m=max(rl[k0:k]))))
                    k0 = k
        else:
            parts.append((i, lot, P))
    print('lots: %d, in %d parts by the original\'s roofline' % (len(lots), len(parts)))
    for i, lot, Pp in parts:
        F = Frame(lot, bvh)
        if F.width < 4:
            continue
        g0 = min(F.ga, F.gb)
        D = None
        for d in ((40.0, 30.0, 22.0, 16.0, 12.0, 9.0, 6.0, 4.0) if lot['type'] == 'tower' else (36.0, 26.0, 16.0, 12.0, 9.0, 6.0, 4.0)):   # the block runs back
            foot = [F.p(x, y, g0 + z) for x in np.linspace(-0.4, F.width + 0.4, 16) for y in np.linspace(0.3, d + 0.4, 12) for z in (0.3, 0.9, 1.5, 3.0, 6.0, 9.0)]
            if not on_course(*foot):   # as deep as the block is: the game's course may run behind it (another street)
                D = d
                break
        if D is None:   # the course runs into it: the game's building all the same (its lot is the N64 building line), kept apart
            SKIPPED_LOTS.append((i, lot['side'], round(lot['s0']), round(lot['s1'])))
            top = building(Gn, En, F, lot, feature='screen' if i == feature else None, depth=6.0)
            continue
        top = building(G, E, F, lot, feature='screen' if i == feature else None, depth=D, P=Pp, li=i)
        if i == board:
            billboard(G, E, F, top)
        tops.append((i, top))
    obs = [G.build(col), E.build(col)]
    if SKIPPED_LOTS:
        for ob in (Gn.build(col), En.build(col)):
            ob['n64_match'] = 'track4_layout.json lots ' + ', '.join(f'{i} ({sd} s {a}..{b})' for i, sd, a, b in SKIPPED_LOTS)
            N64_MATCHED[ob.name] = ob['n64_match']
    return obs


# ---------------------------------------------------------------- the original's buildings, remastered
N64_FAMILY = {   # the original texture's family -> (the rebuild's PBR set, tile metres, roughness, metallic)
    'brick': ('brick_wall_10', 2.2, 0.85, 0.0), 'brick_brown': ('dark_brick_wall', 2.4, 0.85, 0.0),
    'stucco': ('beige_wall_001', 2.4, 0.85, 0.0), 'stucco_warm': ('painted_plaster_wall', 2.5, 0.85, 0.0),
    'stucco_colour': ('painted_plaster_wall', 2.5, 0.85, 0.0), 'concrete': ('concrete_wall_003', 2.6, 0.8, 0.0),
    'glass': (None, 1.0, 0.08, 0.6), 'grass': ('leafy_grass', 2.0, 0.9, 0.0), 'sign': (None, 1.0, 0.5, 0.0)}


def n64_material(key, info):
    """the remaster's material for an original texture: its family's PBR set, tinted to the original's wall colour (a little deeper)"""
    name = 'n64m_%x' % key
    if name in MATS:
        return name
    fam = info['family'] if info else 'concrete'
    tid, tile, rough, metal = N64_FAMILY.get(fam, N64_FAMILY['concrete'])
    col = np.array(info['colour']) if info else np.array([0.4, 0.4, 0.42])
    tint = tuple(float(v) for v in np.clip(col * (1.15 if tid else 0.6), 0.02, 0.95))
    TILE[name] = (tid, tile, tint, rough, metal)
    MATS[name] = make_pbr(name, tid, tint, rough, metal)
    return name


def window_unit(G, E, P, n, up, w, h, lit, near=True):
    """a window on a remastered facade: the glass and the room behind it (lit or dark as the original's), a frame 6 cm proud, a sill"""
    right = up.cross(n).normalized()
    c = P + n * 0.03
    q = [c - right * w / 2 - up * h / 2, c + right * w / 2 - up * h / 2, c + right * w / 2 + up * h / 2, c - right * w / 2 + up * h / 2]
    E.quad(q, 'emit_rooms', atlas_uv(R.choice([0, 1, 2, 4, 6, 9]) if lit else R.choice([3, 5, 7, 11])))
    if not near:   # far off: the lit or dark glass alone (the frame would be under a pixel)
        return
    for (a, b, sz) in ((q[0], q[1], (w + 0.12, 0.06, 0.06)), (q[3], q[2], (w + 0.12, 0.06, 0.06))):
        G.box((a + b) / 2 + n * 0.03, right, n, sz, 'metal_dark')
    for (a, b) in ((q[0], q[3]), (q[1], q[2])):
        G.box((a + b) / 2 + n * 0.03, right, n, (0.06, 0.06, h), 'metal_dark')
    G.box((q[0] + q[1]) / 2 + n * 0.06 - up * 0.05, right, n, (w + 0.2, 0.12, 0.06), 'trim')


def build_n64_city(col, path):
    """every building, wall and hillside the original draws in and around the stretch (its scenery triangles from the dump: not its
    ground, trees, decals or race furniture), with its own massing, re-skinned in the PBR set of its texture's family and colour; its
    windows where its texture has them, each a real unit, lit as the original's; its signs and billboards with the rebuild's own
    designs over the same panels"""
    import n64_remaster as NR
    d = np.load(path, allow_pickle=True)
    info = NR.texture_info(d)
    T, M, U = d['tris'], d['meta'], d['uvs']
    cs = np.array([[s_['centre'][0], s_['centre'][2]] for s_ in L['stations']])
    c = T.mean(1)
    dist = np.min(np.hypot(c[:, None, 0] - cs[None, :, 0], c[:, None, 2] - cs[None, :, 1]), axis=1)
    furn = {tuple(np.round(np.array(q) * 4).astype(int)) for q in L.get('furniture', [])}
    keep = (dist < float(opt('--n64-far', '3000'))) & ~np.isin(M[:, 0], np.array(sorted(NR.GROUND_KEYS), np.uint64)) & (M[:, 2] == 0) & (M[:, 3] == 0)
    G, E = Geo('n64_city'), Geo('n64_city_lit')
    emit_mat('emit_rooms', 'rooms', 1.4)
    emit_mat('emit_shops', 'shops', 1.7)
    emit_mat('emit_fanlight', 'lamp_lens', 0.9)
    emit_mat('emit_lamp', 'lamp_lens', 9.0)
    nwin, nsign, signs = 0, 0, {}
    for i in np.flatnonzero(keep):
        t = T[i]
        if any(tuple(np.round(v * 4).astype(int)) in furn for v in t):
            continue   # the start's race furniture: the game's own (render2 draws it)
        key = int(M[i, 0])
        inf = info.get(key)
        P = [Vector(S.b(tuple(v))) for v in t]
        nrm = (P[1] - P[0]).cross(P[2] - P[0])
        if nrm.length < 1e-6:
            continue
        nrm.normalize()
        if inf and inf['family'] == 'sign':   # the rebuild's own sign over the original's panel (no brand, no copied art)
            b = signs.setdefault(key, next_business('box'))
            w_, h_ = inf['w'], inf['h']
            E.quad(P, emit_mat('emit_' + b['name'], b['name'], 6.0).name, [(q[0] / w_, 1 - q[1] / h_) for q in U[i]])
            nsign += 1
            continue
        G.quad(P, n64_material(key, inf))
        if not inf or not inf['windows'] or abs(nrm.z) > 0.3:
            continue
        # the windows: the texture's window rectangles, as often as the texture repeats over this triangle
        uv = U[i]
        A = np.array([[uv[1][0] - uv[0][0], uv[2][0] - uv[0][0]], [uv[1][1] - uv[0][1], uv[2][1] - uv[0][1]]])
        if abs(np.linalg.det(A)) < 1e-6:
            continue
        Ai = np.linalg.inv(A)
        w_, h_ = inf['w'], inf['h']
        u_lo, u_hi = uv[:, 0].min(), uv[:, 0].max()
        v_lo, v_hi = uv[:, 1].min(), uv[:, 1].max()
        for tx in range(int(np.floor(u_lo / w_)), int(np.ceil(u_hi / w_)) + 1):
            for ty in range(int(np.floor(v_lo / h_)), int(np.ceil(v_hi / h_)) + 1):
                for (x0, y0, x1, y1, lit) in inf['windows']:
                    um, vm = tx * w_ + (x0 + x1) / 2, ty * h_ + (y0 + y1) / 2
                    ab = Ai @ np.array([um - uv[0][0], vm - uv[0][1]])
                    if ab[0] < -1e-6 or ab[1] < -1e-6 or ab.sum() > 1 + 1e-6:
                        continue
                    world = lambda u_, v_: P[0] + (P[1] - P[0]) * float((Ai @ np.array([u_ - uv[0][0], v_ - uv[0][1]]))[0]) + \
                        (P[2] - P[0]) * float((Ai @ np.array([u_ - uv[0][0], v_ - uv[0][1]]))[1])
                    pc = world(um, vm)
                    pw = (world(tx * w_ + x1, vm) - world(tx * w_ + x0, vm)).length
                    ph = (world(um, ty * h_ + y1) - world(um, ty * h_ + y0)).length
                    if pw < 0.3 or ph < 0.4 or pw > 6 or ph > 6:
                        continue
                    window_unit(G, E, pc, nrm, Vector((0, 0, 1)), pw * 0.92, ph * 0.92, lit, near=dist[i] < 400)
                    nwin += 1
    print('n64 city: %d faces, %d windows, %d sign panels (%d signs)' % (int(keep.sum()), nwin, nsign, len(signs)))
    obs = [G.build(col), E.build(col)]
    for ob in obs:
        ob['n64_match'] = 'the original\'s buildings, walls and hillsides at their own places (remastered from the dump, which is not in git)'
        N64_MATCHED[ob.name] = ob['n64_match']
    return obs


# ---------------------------------------------------------------- the game's walls
def build_walls(col, fac):
    """every wall of the game's course in the rebuilt corridor gets a solid on it, so the car hits what it sees: where no rebuilt
    facade stands on it, a wall of its own height behind its plane (a low one a concrete barrier, a high one masonry). Matched to the
    game's walls (n64_match): they are the course's own edges"""
    k = ko()
    hw = L['stretch']['half_width']
    cs = np.array([[s_['centre'][0], s_['centre'][2]] for s_ in L['stations']])
    G = Geo('walls')
    seen, n_built, n_faced = set(), 0, 0
    for ax_, az_, bx_, bz_, y0, y1 in k.wall_segs:
        key = tuple(np.round([min(ax_, bx_), min(az_, bz_), max(ax_, bx_), max(az_, bz_)], 1))
        if key in seen:
            continue
        seen.add(key)
        mx, mz = (ax_ + bx_) / 2, (az_ + bz_) / 2
        if np.min(np.hypot(cs[:, 0] - mx, cs[:, 1] - mz)) > hw:
            continue
        d = np.array([bx_ - ax_, bz_ - az_])
        ln = np.linalg.norm(d)
        if ln < 0.5:
            continue
        nrm = np.array([-d[1], d[0]]) / ln
        side = None
        P_ = pk()
        for sg in (1, -1):   # which side is the course (the judge's course)
            for dd_ in (1.5, 3.0):
                qx, qz = mx + nrm[0] * sg * dd_, mz + nrm[1] * sg * dd_
                i, j = int((qx - P_.x0) / P_.cell), int((qz - P_.z0) / P_.cell)
                if 0 <= i < P_.course.shape[1] and 0 <= j < P_.course.shape[0] and P_.course[j, i]:
                    side = sg
                    break
            if side is not None:
                break
        if side is None:
            continue
        ym = (y0 + y1) / 2
        A, B = Vector(S.b((ax_, y0, az_))), Vector(S.b((bx_, y0, bz_)))
        At, Bt = Vector(S.b((ax_, y1, az_))), Vector(S.b((bx_, y1, bz_)))
        inward = Vector(S.b((mx + nrm[0] * side, ym, mz + nrm[1] * side))) - Vector(S.b((mx, ym, mz)))
        inward.z = 0
        inward.normalize()   # toward the course
        mid = Vector(S.b((mx, ym, mz)))
        hit = fac.ray_cast(mid + inward * 0.6, -inward, 0.85)   # a facade within 25 cm behind the wall's line stands on it (the judge: 30)
        if hit[0] is not None:
            n_faced += 1
            continue
        h = (y1 - y0) * FT
        m = 'trim' if h < 1.5 else 'brick_dark'
        back = -inward * 0.3
        G.quad([A, B, Bt, At] if (B - A).cross(At - A).dot(inward) > 0 else [B, A, At, Bt], m)
        G.quad([At, Bt, Bt + back, At + back], m)
        G.quad([B + back, A + back, At + back, Bt + back] if (B - A).cross(At - A).dot(inward) > 0 else [A + back, B + back, Bt + back, At + back], m)
        n_built += 1
    print('walls: %d of the game\'s wall edges faced by a rebuilt facade, %d given a wall of their own' % (n_faced, n_built))
    ob = G.build(col)
    ob['n64_match'] = 'the game\'s course walls (142_road_TRACK4.bin type 5 polys) with no rebuilt facade on them'
    N64_MATCHED[ob.name] = ob['n64_match']
    return ob


# ---------------------------------------------------------------- street: lamps, trees, props
LAMPS = []


def build_overhead(col, fac):
    """what spans the street, as a real one has it: wires between the facades every ~120 m, most of them carrying string lights (the
    bulbs on the wire itself), the rest bare; and over the hill straight a steel gantry with the district's banner, lit by its own
    lamps. No shop signs across the road and nothing hung off a wire."""
    G, E = Geo('overhead'), Geo('overhead_lit')
    r = random.Random(21)
    st = L['stations']
    S1 = st[-1]['s']
    sv = 120.0
    while sv < S1 - 40:
        x = C.station_at(L, sv)
        c = Vector(S.b(x['centre']))
        a, b = Vector(S.b(x['left'])), Vector(S.b(x['right']))
        across = (a - c).normalized()
        across.z = 0
        z = c.z + r.uniform(7.5, 9.5)
        pa, pb = c + across * ((a - c).length + 4.2), c - across * ((b - c).length + 4.2)
        pa.z = pb.z = z
        ha, hb = facade_behind(fac, Vector((c.x, c.y, z)), across, 40), facade_behind(fac, Vector((c.x, c.y, z)), -across, 40)
        if ha is not None and hb is not None:   # the wire runs facade to facade
            pa, pb = ha, hb
        z = max(z, max(clear_z(pa.lerp(pb, t)) + 1.1 * 4 * t * (1 - t) for t in np.linspace(0, 1, 25)) + 0.2)   # its sag clear of the camera
        pa.z = pb.z = z
        lit = r.random() < 0.7
        n = 36
        prev = None
        for k in range(n + 1):
            t = k / n
            p = pa.lerp(pb, t) - Vector((0, 0, 1.1 * 4 * t * (1 - t)))   # the wire's sag
            if prev is not None:
                G.box((p + prev) / 2, (p - prev).normalized(), Vector((0, 0, 1)).cross((p - prev).normalized()), ((p - prev).length, 0.02, 0.02), 'metal_dark')
            if lit and 0 < k < n and k % 2 == 0:   # a bulb in its holder, on the wire
                G.box(p + Vector((0, 0, -0.03)), (1, 0, 0), (0, 1, 0), (0.035, 0.035, 0.04), 'metal_dark')
                E.box(p + Vector((0, 0, -0.085)), (1, 0, 0), (0, 1, 0), (0.06, 0.06, 0.07), emit_mat('emit_bulb', 'lamp_lens', 14.0).name)
            prev = p
        for q in (pa, pb):   # the wire's anchor plates on the facades
            G.box(q, across, Vector((0, 0, 1)).cross(across), (0.04, 0.16, 0.16), 'metal_grey')
        sv += r.uniform(110, 150)
    sv = S1 * 0.62   # the district gantry
    x = C.station_at(L, sv)
    c = Vector(S.b(x['centre']))
    a, b = Vector(S.b(x['left'])), Vector(S.b(x['right']))
    across = (a - c)
    across.z = 0
    across.normalize()
    fwd = across.cross(Vector((0, 0, -1)))
    # the truss spans facade to facade (its feet would stand on the pavement, the game's course), held by wall brackets
    zg = max(7.2, clear_z(*[c + across * t for t in np.linspace(-16, 16, 33)]) - c.z + 0.3)   # the truss's foot over the road
    ha = facade_behind(fac, c + Vector((0, 0, zg + 0.5)), across, 40)
    hb = facade_behind(fac, c + Vector((0, 0, zg + 0.5)), -across, 40)
    if ha is None or hb is None:
        return [G.build(col), E.build(col)]
    la, lb = (ha - c).to_2d().length, (hb - c).to_2d().length
    for p, sg in ((c + across * la, -1), (c - across * lb, 1)):
        for dz in (zg - 0.3, zg + 1.4):
            G.box(Vector((p.x, p.y, c.z + dz)) + across * sg * 0.04, across, fwd, (0.08, 0.6, 0.6), 'metal_grey')
    span = la + lb
    mid = c + across * (la - lb) / 2 + Vector((0, 0, zg))
    for dz in (0, 1.1):
        G.box(mid + Vector((0, 0, dz)), across, fwd, (span, 0.18, 0.18), 'metal_grey')
    for k in range(int(span / 1.1)):   # the truss's diagonals
        p0 = mid - across * span / 2 + across * (k + 0.5) * 1.1
        d = (across * (0.55 if k % 2 else -0.55) + Vector((0, 0, 1.1)))
        G.box(p0 + Vector((0, 0, 0.55)), d.normalized(), fwd, (d.length, 0.08, 0.08), 'metal_grey')
    w = min(11.0, span * 0.55)
    h = w / 4
    sc = mid + Vector((0, 0, 1.25 + h / 2))
    G.box(sc, across, fwd, (w + 0.2, 0.12, h + 0.2), 'metal_dark', faces=('left', 'right', 'top', 'bottom'))
    m = mat_plain_image('banner_district', 'banner_lantern_hill').name
    for sg in (-1, 1):
        f = fwd * sg
        rr = (-f).cross(Vector((0, 0, 1)))
        q = sc + f * 0.061
        G.quad([q - rr * w / 2 - Vector((0, 0, h / 2)), q + rr * w / 2 - Vector((0, 0, h / 2)), q + rr * w / 2 + Vector((0, 0, h / 2)),
                q - rr * w / 2 + Vector((0, 0, h / 2))], m, [(0, 0), (1, 0), (1, 1), (0, 1)])
        for k in (-1, 1):   # its lamps on the truss, aimed up at each face
            lp = mid + across * k * w * 0.3 + f * 0.7 + Vector((0, 0, 0.1))
            G.box(lp, across, fwd, (0.3, 0.25, 0.15), 'metal_dark')
            SPILL.append((lp + Vector((0, 0, 0.1)), (-f * 0.5 + Vector((0, 0, 1))).normalized(), (1.0, 0.9, 0.75), 160.0, 'spot'))
    SIGNS.append(('district banner (LANTERN HILL)', tuple(sc)))
    return [G.build(col), E.build(col)]


def cyl(G, a, b, ra, rb, m, sides=12, caps=True):
    """a closed tapered cylinder from a to b"""
    tube(G, a, b, ra, rb, m, sides)
    if caps:
        d = (b - a).normalized()
        u = d.cross(Vector((0, 0, 1)))
        if u.length < 1e-3:
            u = Vector((1, 0, 0))
        u.normalize()
        v = d.cross(u)
        ring = lambda c, r: [c + (u * math.cos(2 * math.pi * k / sides) + v * math.sin(2 * math.pi * k / sides)) * r for k in range(sides)]
        G.quad(ring(b, rb), m)
        G.quad(ring(a, ra)[::-1], m)


def loft(G, sections, m):
    """a closed loft through rings of points (each ring the same count), capped"""
    for s0, s1 in zip(sections, sections[1:]):
        n = len(s0)
        for k in range(n):
            G.quad([s0[k], s1[k], s1[(k + 1) % n], s0[(k + 1) % n]], m)
    G.quad(sections[0][::-1], m)
    G.quad(sections[-1], m)


def lamp_post(G, base, hz, toward, reach=1.8):
    """a street light as made: a concrete footing, a cast base plate held by four anchor bolts and nuts, a fluted base shroud with its
    access door, a tapered round pole with collars, a curved arm on a clamped bracket, and a cobra head luminaire (a shaped housing,
    the flat lens under it, a photocell on top)"""
    to = Vector((toward.x - base.x, toward.y - base.y, 0)).normalized()
    side = Vector((-to.y, to.x, 0))
    Z = Vector((0, 0, 1))
    o = Vector((base.x, base.y, base.z))
    G.box(o + Z * -0.05, to, side, (0.62, 0.62, 0.12), 'trim')   # the footing flush with the pavement
    z0 = 0.11
    P = lambda z, out=0.0, sd=0.0: o + Z * z + to * out + side * sd
    cyl(G, P(z0), P(z0 + 0.03), 0.21, 0.21, 'lamp_paint', 16)
    for k in range(4):
        ang = math.pi / 4 + k * math.pi / 2
        q = P(z0 + 0.03, 0.165 * math.cos(ang), 0.165 * math.sin(ang))
        cyl(G, q, q + Z * 0.07, 0.014, 0.014, 'metal_grey', 6)
        cyl(G, q, q + Z * 0.028, 0.03, 0.03, 'metal_grey', 6)
    cyl(G, P(z0 + 0.03), P(z0 + 0.08), 0.185, 0.18, 'lamp_paint', 16)
    cyl(G, P(z0 + 0.08), P(z0 + 0.85), 0.165, 0.118, 'lamp_paint', 16)
    cyl(G, P(z0 + 0.85), P(z0 + 0.9), 0.135, 0.135, 'lamp_paint', 16)
    G.box(P(z0 + 0.45, -0.145), to, side, (0.03, 0.12, 0.3), 'lamp_paint')
    za = hz - 0.75   # the arm's root
    cyl(G, P(z0 + 0.9), P(za + 0.25), 0.1, 0.07, 'lamp_paint', 16)
    cyl(G, P(za + 0.25), P(za + 0.33), 0.07, 0.04, 'lamp_paint', 16)
    for zc in (z0 + 2.6, za - 0.08, za + 0.12):   # collars and the bracket's clamps
        cyl(G, P(zc), P(zc + 0.05), 0.092, 0.092, 'lamp_paint', 16)
    G.box(P(za + 0.02, 0.09), to, side, (0.06, 0.1, 0.3), 'lamp_paint')
    pts = [P(za, 0.07)]
    for k in range(1, 9):   # the arm: a quarter circle up and out, then nearly level to the head
        a = math.pi / 2 * k / 8
        pts.append(P(za + 0.6 * math.sin(a), 0.07 + 0.6 * (1 - math.cos(a))))
    s0 = max(0.75, reach - 0.4)   # a longer mast arm where the pole stands back from the kerb
    pts.append(P(za + 0.66, s0 + 0.05))
    for a, b in zip(pts, pts[1:]):
        tube(G, a, b, 0.045, 0.045, 'lamp_paint', 10)
    lamp_head(G, P, to, side, za + 0.68, s0)


def lamp_head(G, P, to, side, hzc, s0):
    """the cobra head luminaire from s0 (metres along `to` from P's origin) to s0 + 0.8, its centre line at hzc: the shaped
    housing, the flat lens under it, a photocell on top; its light"""
    secs = []
    for s, hw, top, bot in ((0.0, 0.05, 0.05, 0.05), (0.1, 0.12, 0.085, 0.06), (0.28, 0.17, 0.115, 0.07), (0.52, 0.175, 0.105, 0.07),
                            (0.7, 0.13, 0.07, 0.06), (0.8, 0.06, 0.035, 0.04)):
        ring = []
        for k in range(14):
            t = 2 * math.pi * k / 14
            zz = math.sin(t) * (top if math.sin(t) > 0 else bot * 0.45)
            ring.append(P(hzc + zz - s * 0.04, s0 + s, math.cos(t) * hw))
        secs.append(ring)
    loft(G, secs, 'lamp_paint')
    lc = P(hzc - 0.032 - 0.016, s0 + 0.4)
    lens = []
    uvs = []
    for k in range(16):
        t = 2 * math.pi * k / 16
        lens.append(lc + to * math.cos(t) * 0.24 + side * math.sin(t) * 0.12)
        uvs.append((0.5 + 0.5 * math.cos(t), 0.5 + 0.5 * math.sin(t)))
    G.quad(lens[::-1], emit_mat('emit_lamp', 'lamp_lens', 9.0).name, uvs[::-1])
    cyl(G, P(hzc + 0.1, s0 + 0.6), P(hzc + 0.15, s0 + 0.6), 0.035, 0.03, 'metal_grey', 10)
    LAMPS.append((lc + Vector((0, 0, -0.2)), (1.0, 0.52, 0.2)))   # sodium amber, ~2100 K


def lamp_wall(G, wall, head, hz):
    """a street light on a facade (the pavement under it is the game's course: no pole there): a cast wall plate with four bolts,
    a braced arm out over the pavement, the cobra head at the game's lamp head"""
    to = Vector((head.x - wall.x, head.y - wall.y, 0))
    reach = to.length
    to.normalize()
    side = Vector((-to.y, to.x, 0))
    Z = Vector((0, 0, 1))
    o = Vector((wall.x, wall.y, 0))
    P = lambda z, out=0.0, sd=0.0: o + Z * z + to * out + side * sd
    s0 = max(0.6, reach - 0.4)
    G.box(P(hz - 0.5, 0.03), to, side, (0.06, 0.32, 0.95), 'lamp_paint')
    for dz in (-0.35, 0.35):
        for sd in (-0.1, 0.1):
            q = P(hz - 0.5 + dz, 0.06, sd)
            cyl(G, q, q + to * 0.04, 0.025, 0.025, 'metal_grey', 6)
    for a, b in zip([P(hz - 0.08, 0.06)], [P(hz - 0.08, s0 + 0.02)]):
        tube(G, a, b, 0.045, 0.045, 'lamp_paint', 10)
    n = 8   # the brace: a curve from the plate's foot up to the arm
    pts = [P(hz - 0.9 + 0.82 * math.sin(math.pi / 2 * k / n), 0.06 + min(1.4, s0 * 0.6) * (1 - math.cos(math.pi / 2 * k / n))) for k in range(n + 1)]
    for a, b in zip(pts, pts[1:]):
        tube(G, a, b, 0.028, 0.028, 'lamp_paint', 8)
    lamp_head(G, P, to, side, hz, s0)


def facade_behind(fac, p, away, maxd=14.0):
    """the facade the ray from p (horizontal, along away) meets first, within maxd: the point on it, or None"""
    d = Vector((away.x, away.y, 0)).normalized()
    hit = fac.ray_cast(p, d, maxd)
    return hit[0]


def street_light(G, bvh, fac, head, ground_z, toward_road):
    """a street light with its head at `head`: on a pole where its foot is off the course, else on the facade behind it (the
    pavement is the game's course), else none"""
    away = Vector((head.x - toward_road.x, head.y - toward_road.y, 0))
    hz = max(head.z, clear_z(*[head - away.normalized() * t for t in np.linspace(0, 3.0, 7)]) + 1.0)   # head, arm and brace clear of the camera
    w = facade_behind(fac, Vector((head.x, head.y, hz - 0.5)), away)
    if w is not None:
        lamp_wall(G, w, Vector((head.x, head.y, hz)), hz)
        return True
    for t in np.arange(1.8, 16.01, 0.4):   # no facade: a pole standing back off the course, its mast arm (up to 16 m) reaching out to the head
        base = on_ground(Vector((head.x, head.y, ground_z)) - away.normalized() * t)
        ring = [base + Vector((dx, dy, dz)) for dx in (-0.45, 0, 0.45) for dy in (-0.45, 0, 0.45) for dz in (0.05, 0.3, 2.0, 5.0)]
        if not on_course(*ring):
            lamp_post(G, base, hz, toward_road, t)
            return True
    return False


TREES_MATCHED = []


def build_street(col, bvh, fac):
    G = Geo('street')
    skipped = {'lamps': 0, 'trees': 0}
    lamp_obs = []
    for k, lp in enumerate(L['lamps']):   # the game's street lamps, where it has them, at their height: each its own object lamp_NN
        head = Vector(S.b(lp['head']))
        hit = bvh.ray_cast(head + Vector((0, 0, 1)), Vector((0, 0, -1)))
        gz = hit[0].z if hit[0] else S.b([0, lp['ground'], 0])[2]
        st = min(L['stations'], key=lambda s: (s['centre'][0] - lp['head'][0]) ** 2 + (s['centre'][2] - lp['head'][2]) ** 2)
        c = Vector(S.b(st['centre']))
        to = Vector((c.x - head.x, c.y - head.y, 0)).normalized()
        Gl = Geo(f'lamp_{k:02d}')
        lamp_post(Gl, on_ground(Vector((head.x, head.y, gz)) - to * 1.2), head.z, c, 1.2)
        ob = Gl.build(col)
        ob['n64_match'] = f'track4_layout.json lamps[{k}] (head {[round(v, 1) for v in lp["head"]]})'
        N64_MATCHED[ob.name] = ob['n64_match']
        lamp_obs.append(ob)
    # fill lamps: where the game's lamps leave more than ~24 m of a pavement unlit
    for p, o, al, sv in kerb_spots(6.0, 0.6, bvh):
        if all((p - l[0]).to_2d().length > 24 for l in LAMPS):
            street_light(G, bvh, fac, p + Vector((0, 0, 7.0)) - o * 0.0, p.z, p - o * 10)
    trunks = Geo('trees')
    for k, t in enumerate(L['trees']):
        p = Vector(S.b(t['base']))
        hit = bvh.ray_cast(p + Vector((0, 0, 30)), Vector((0, 0, -1)))
        if not hit[0]:
            continue
        base = hit[0]
        tree(trunks, base, R.uniform(8.0, 10.0), k)   # the game's tree, where it has it
        TREES_MATCHED.append(f'trees[{k}] at {[round(v, 1) for v in t["base"]]}')
        trunks.quad([on_ground(base + Vector(d_), 0.006) for d_ in ((-0.6, -0.6, 0), (0.6, -0.6, 0), (0.6, 0.6, 0), (-0.6, 0.6, 0))],
                    'grate', [(0, 0), (1, 0), (1, 1), (0, 1)])
    # the original's tree walls (its forest cards, kind 2 in the dump): rows of our trees along their feet, at their heights
    dump = opt('--n64', os.path.join(C.LANE, 'work', 'layout.npz'))
    if os.path.exists(dump):
        d_ = np.load(dump, allow_pickle=True)
        cs_ = np.array([[x['centre'][0], x['centre'][2]] for x in L['stations']])
        placed = [Vector(S.b(t['base'])) for t in L['trees']]
        nrow = 0
        for t in d_['tris'][d_['meta'][:, 3] == 2]:
            c_ = t.mean(0)
            if np.min(np.hypot(cs_[:, 0] - c_[0], cs_[:, 1] - c_[2])) > L['stretch']['half_width']:
                continue
            lo = t[np.argsort(t[:, 1])[:2]]
            h_ = (t[:, 1].max() - t[:, 1].min()) * FT
            a_, b_ = Vector(S.b(tuple(lo[0]))), Vector(S.b(tuple(lo[1])))
            nn = max(1, int((a_ - b_).to_2d().length / 7.0))
            for q in range(nn):
                p_ = a_.lerp(b_, (q + 0.5) / nn)
                if any((p_ - o_).to_2d().length < 5.0 for o_ in placed):
                    continue
                base = p_   # (the card's foot is on the original's hillside)
                tree(trunks, base, float(np.clip(h_, 6.0, 14.0)), 1000 + nrow)
                placed.append(p_)
                nrow += 1
        print('trees: %d along the original\'s tree walls' % nrow)
    # the start: floodlights on the facades over the grid (the race's own lighting), cool white, aimed down at the road
    for sv in (0, 10, 70, 130, 190, 250):
        x = C.station_at(L, sv)
        c = Vector(S.b(x['centre']))
        a = Vector(S.b(x['left'])) - c
        a.z = 0
        a.normalize()
        for sg in (1, -1):
            h = facade_behind(fac, c + Vector((0, 0, 8.5)), a * sg, 40)
            if h is None:   # open ground beside the start: a floodlight mast standing off the course
                for t in np.arange(8.0, 45.0, 1.0):
                    b = on_ground(c + a * sg * t)
                    ring = [b + Vector((dx, dy, dz)) for dx in (-0.9, -0.45, 0, 0.45, 0.9) for dy in (-0.9, -0.45, 0, 0.45, 0.9) for dz in (0.05, 0.3, 2.0, 6.0, 10.0)]
                    if not on_course(*ring):
                        G.box(b + Vector((0, 0, 0.15)), a, Vector((0, 0, 1)).cross(a), (0.8, 0.8, 0.3), 'trim')
                        cyl(G, b + Vector((0, 0, 0.3)), b + Vector((0, 0, 13.0)), 0.16, 0.1, 'lamp_paint', 12)
                        h = b + Vector((0, 0, 13.2)) + a * sg * 0.25
                        break
                if h is None:
                    continue
            q = h - a * sg * 0.25
            q.z = max(q.z, clear_z(*[q.lerp(c, t) for t in np.linspace(0, 0.3, 4)]) + 0.5)
            G.box(q, a, Vector((0, 0, 1)).cross(a), (0.3, 0.6, 0.35), 'lamp_paint')
            hd = Vector(S.b([x['centre'][0] + x['heading'][0], x['centre'][1], x['centre'][2] + x['heading'][1]])) - c
            hd.z = 0
            aim = c if sv > 20 else on_ground(c - hd.normalized() * 14.0)   # the first pair over the grid's foreground, behind the line
            SPILL.append((q - a * sg * 0.2, (aim - q).normalized(), (0.78, 0.84, 1.0), 1400.0 if sv > 20 else 3200.0, 'spot'))
    # the start's grid under the first look of the race (the f1150 view): the two street lamps nearest it carry a second, wider
    # head aimed at the grid in front of the cars (the race's own lighting)
    eye, fwd = C.camera_at(L, C.REVIEW_FRAMES['f1150_start_line'])
    e, f = Vector(S.b(eye)), Vector(C.look_dir_blender(fwd))
    f.z = 0
    tgt = on_ground(e + f.normalized() * 9.0)
    for lp in sorted(L['lamps'], key=lambda q: (Vector(S.b(q['head'])) - tgt).to_2d().length)[:2]:
        h = Vector(S.b(lp['head']))
        SPILL.append((h + Vector((0, 0, -0.3)), (tgt - h).normalized(), (1.0, 0.62, 0.32), 2600.0, 'spot'))
    print('street: not placed (on the course)', skipped)
    obs = [G.build(col), trunks.build(col)] + lamp_obs
    obs[1]['n64_match'] = 'track4_layout.json trees: ' + '; '.join(TREES_MATCHED)
    N64_MATCHED[obs[1].name] = obs[1]['n64_match']
    for ob in obs:   # round things smooth, edges sharper than 35 degrees kept
        ob.data.shade_smooth()
        ob.data.set_sharp_from_angle(angle=math.radians(35))
    return obs


def kerb_spots(spacing, inset, bvh):
    """points on the pavement along each kerb every `spacing` metres, `inset` metres in from the road edge: (point, out, along, s)"""
    st = L['stations']
    out = []
    for side in ('left', 'right'):
        acc = 0.0
        for k in range(1, len(st)):
            a, b = Vector(S.b(st[k - 1][side])), Vector(S.b(st[k][side]))
            acc += (b - a).to_2d().length
            if acc < spacing:
                continue
            acc = 0.0
            if any(abs(gs - st[k]['s']) < 30 and gside == side for gs, gside in GAPS):
                continue
            c = Vector(S.b(st[k]['centre']))
            o = Vector((b.x - c.x, b.y - c.y, 0)).normalized()
            p = b + o * inset
            hit = bvh.ray_cast(Vector((p.x, p.y, p.z + 5)), Vector((0, 0, -1)))
            if hit[0] is None:
                continue
            out.append((hit[0], o, Vector((-o.y, o.x, 0)), st[k]['s']))
    return out


def clear(p, others, r):
    return all((p - q).to_2d().length > r for q in others)


def build_furniture(col, bvh):
    """the eye-level layer: parking meters and bollards along the kerbs, benches and newspaper boxes, signal poles with mast arms at
    the intersections (where the kerb breaks), a bus shelter on the hill straight"""
    G, E = Geo('furniture'), Geo('furniture_lit')
    taken = [l[0] for l in LAMPS] + [Vector(S.b(t['base'])) for t in L['trees']]
    n = 0
    for p, o, al, sv in ([] if pk().course.any() else kerb_spots(9.0, 0.55, bvh)):   # (the pavement is the game's course: no kerbside furniture)
        if not clear(p, taken, 1.6) or on_course(*[p + al * a_ + o * b_ + Vector((0, 0, c_)) for a_ in (-1.3, 0, 1.3) for b_ in (-0.3, 0.6, 1.4, 2.0)
                                                   for c_ in (0.2, 1.0, 2.0)]):
            continue   # (on the pavement the cars drive on: nothing stands there)
        n += 1
        if n % 4 == 0:   # a bollard pair
            for d in (-0.6, 0.6):
                G.box(p + al * d + Vector((0, 0, 0.45)), al, o, (0.16, 0.16, 0.9), 'metal_dark')
        elif n % 4 == 2:   # a parking meter
            G.box(p + Vector((0, 0, 0.6)), al, o, (0.07, 0.07, 1.2), 'metal_grey')
            G.box(p + Vector((0, 0, 1.35)), al, o, (0.22, 0.16, 0.34), 'metal_dark')
        elif n % 8 == 1:   # a bench facing the road, set back
            q = p + o * 1.6
            G.box(q + Vector((0, 0, 0.45)), al, o, (1.8, 0.45, 0.06), 'corrugated')
            G.box(q + o * 0.22 + Vector((0, 0, 0.75)), al, o, (1.8, 0.05, 0.4), 'corrugated')
            for d in (-0.8, 0.8):
                G.box(q + al * d + Vector((0, 0, 0.22)), al, o, (0.06, 0.45, 0.45), 'metal_dark')
        elif n % 8 == 3:   # newspaper boxes
            q = p + o * 1.2
            for d, m in ((-0.3, 'fabric_navy'), (0.3, 'fabric_red')):
                G.box(q + al * d + Vector((0, 0, 0.55)), al, o, (0.5, 0.45, 1.0), m)
        elif n % 8 == 5:   # a planter: a concrete trough with a shrub
            q = p + o * 0.5
            G.box(q + Vector((0, 0, 0.3)), al, o, (1.4, 0.6, 0.6), 'trim')
            rr = random.Random(n)
            for k in range(14):   # a shrub: fronds splaying up and out of the soil
                a = 2 * math.pi * k / 14 + rr.uniform(-0.2, 0.2)
                frond(G, q + al * rr.uniform(-0.5, 0.5) + Vector((0, 0, 0.58)),
                      Vector((math.cos(a) * 0.7, math.sin(a) * 0.7, rr.uniform(0.5, 1.0))), rr.uniform(0.45, 0.65), rr)
        elif n % 8 == 7:   # a bike rack: three steel hoops along the kerb
            for d in (-0.8, 0.0, 0.8):
                b = p + o * 0.3 + al * d
                tube(G, b - o * 0.3, b - o * 0.3 + Vector((0, 0, 0.8)), 0.025, 0.025, 'rail_steel', 5)
                tube(G, b + o * 0.3, b + o * 0.3 + Vector((0, 0, 0.8)), 0.025, 0.025, 'rail_steel', 5)
                tube(G, b - o * 0.3 + Vector((0, 0, 0.8)), b + o * 0.3 + Vector((0, 0, 0.8)), 0.025, 0.025, 'rail_steel', 5)
        taken.append(p)
    # signal poles: at each kerb gap (a cross street), one pole each side at the gap's ends, arm over the road
    gaps = sorted(GAPS)
    runs = []
    for sv, side in gaps:
        if runs and runs[-1][1] == side and sv - runs[-1][0][-1] < 20:
            runs[-1][0].append(sv)
        else:
            runs.append(([sv], side))
    for svs, side in runs:
        if len(svs) < 3 or svs[-1] - svs[0] > 160:
            continue
        for sv in (svs[0] - 10, svs[-1] + 10):
            x = C.station_at(L, sv)
            e = Vector(S.b(x[side]))
            c = Vector(S.b(x['centre']))
            o = Vector((e.x - c.x, e.y - c.y, 0)).normalized()
            p = e + o * 0.6
            hit = bvh.ray_cast(Vector((p.x, p.y, p.z + 5)), Vector((0, 0, -1)))
            if hit[0] is None:
                continue
            p = hit[0]
            al = Vector((-o.y, o.x, 0))
            if on_course(p + Vector((0, 0, 0.5)), p + Vector((0, 0, 5.6)) - o * 2.6):
                continue
            G.box(p + Vector((0, 0, 3.0)), al, o, (0.2, 0.2, 6.0), 'metal_grey')
            arm = p + Vector((0, 0, 5.6)) - o * 2.6
            G.box(arm, o, al, (5.2, 0.12, 0.12), 'metal_grey')
            for k, d in enumerate((2.0, 4.6)):
                h = p + Vector((0, 0, 5.0)) - o * d
                G.box(h, al, o, (0.36, 0.3, 1.0), 'metal_dark', faces=('back', 'left', 'right', 'top', 'bottom', 'front'))
                face = h + al * 0.0 - o * 0.0
                for j, (m, img) in enumerate((('emit_sig_red', 'sig_red'), ('emit_sig_amber', 'sig_amber'), ('emit_sig_green', 'sig_green'))):
                    z = 0.3 - j * 0.3
                    lens = face + Vector((0, 0, z))
                    fwd = al  # the lenses face along the street (the oncoming traffic)
                    rgt = fwd.cross(Vector((0, 0, 1)))
                    q = [lens + fwd * 0.181 - rgt * 0.11 - Vector((0, 0, 0.11)), lens + fwd * 0.181 + rgt * 0.11 - Vector((0, 0, 0.11)),
                         lens + fwd * 0.181 + rgt * 0.11 + Vector((0, 0, 0.11)), lens + fwd * 0.181 - rgt * 0.11 + Vector((0, 0, 0.11))]
                    E.quad(q, emit_mat(m, img, 8.0 if img != 'sig_amber' else 1.0).name, [(0, 0), (1, 0), (1, 1), (0, 1)])
    # a bus shelter: the first clear stretch of pavement on the hill straight's left side past s 1000
    for p, o, al, sv in kerb_spots(3.0, 1.2, bvh):
        if sv < 1000 or not clear(p, taken, 3.5) or on_course(*[p + al * a_ + o * b_ + Vector((0, 0, c_)) for a_ in (-2.6, -1.3, 0, 1.3, 2.6)
                                                                for b_ in (-0.2, 0.5, 1.2, 1.9) for c_ in (0.3, 1.3, 2.7)]):
            continue
        q = p + o * 0.3
        roof = q + Vector((0, 0, 2.6)) + o * 0.8
        G.box(roof, al, o, (4.6, 1.8, 0.12), 'metal_grey')
        for d in (-2.2, 2.2):
            G.box(q + al * d + o * 1.5 + Vector((0, 0, 1.3)), al, o, (0.08, 0.08, 2.6), 'metal_dark')
        G.box(q + o * 1.6 + Vector((0, 0, 1.35)), al, o, (4.4, 0.03, 2.0), 'glass_dark')
        G.box(q + o * 1.2 + Vector((0, 0, 0.45)), al, o, (2.8, 0.4, 0.06), 'metal_grey')
        ad = q + al * 2.25 + o * 0.8 + Vector((0, 0, 1.3))
        G.box(ad, o, al, (1.4, 0.18, 1.9), 'metal_dark', faces=('left', 'right', 'top', 'bottom'))
        for sgn in (-1, 1):
            nrm = al * sgn
            rgt = (-nrm).cross(Vector((0, 0, 1)))
            c = ad + nrm * 0.091
            E.quad([c - rgt * 0.65 - Vector((0, 0, 0.9)), c + rgt * 0.65 - Vector((0, 0, 0.9)), c + rgt * 0.65 + Vector((0, 0, 0.9)),
                    c - rgt * 0.65 + Vector((0, 0, 0.9))], emit_mat('emit_ad', 'screen_nightfall', 3.0).name, [(0.25, 0), (0.75, 0), (0.75, 1), (0.25, 1)])
        SPILL.append((ad + Vector((0, 0, 0.4)) - o * 0.2, -o, (0.9, 0.85, 1.0), 40.0))
        break
    return [G.build(col), E.build(col)]


def tube(G, a, b, ra, rb, m, sides=6):
    """a tapered tube from a (radius ra) to b (radius rb)"""
    d = (b - a).normalized()
    u = d.cross(Vector((0, 0, 1)))
    if u.length < 1e-3:
        u = Vector((1, 0, 0))
    u.normalize()
    v = d.cross(u)
    for k in range(sides):
        t0, t1 = 2 * math.pi * k / sides, 2 * math.pi * (k + 1) / sides
        c0, c1 = u * math.cos(t0) + v * math.sin(t0), u * math.cos(t1) + v * math.sin(t1)
        G.quad([a + c0 * ra, a + c1 * ra, b + c1 * rb, b + c0 * rb], m)


def clump(G, c, r, rnd):
    """a leaf clump: a lumpy low sphere (foliage) and leaf cards on its surface facing out (alpha cut out): the canopy's mass and its
    broken edge"""
    bm = bmesh.new()
    bmesh.ops.create_icosphere(bm, subdivisions=1, radius=r)
    for v in bm.verts:
        v.co *= rnd.uniform(0.78, 1.12)
        v.co.z *= 0.8
    for f in bm.faces:
        G.quad([c + v.co for v in f.verts], 'foliage')
    for f in list(bm.faces)[::3]:
        n = f.normal.normalized()
        p = c + f.calc_center_median() * 1.05
        a = n.cross(Vector((0, 0, 1)))
        if a.length < 1e-3:
            a = Vector((1, 0, 0))
        a.normalize()
        b = n.cross(a)
        sz = r * 0.5
        G.quad([p - a * sz - b * sz, p + a * sz - b * sz, p + a * sz + b * sz, p - a * sz + b * sz], 'cut_leaves', atlas_uv(rnd.randrange(4), 2, 0.0))
    bm.free()


# the leaf cards' fronds in leaf_fronds.png (Poly Haven's jacaranda fronds): uv rectangle (u0, v0, u1, v1), the stem at u0 (or u1 if
# flipped), width / length
FRONDS = [((0.146, 0.521, 0.996, 0.98), False, 0.54), ((0.0, 0.297, 0.43, 0.678), False, 0.89), ((0.244, 0.014, 1.0, 0.424), True, 0.54)]


def frond(G, p, d, L, rnd):
    """a leaf card: a frond from its stem at p along d, L long, turned about d at random"""
    (u0, v0, u1, v1), flip, asp = rnd.choice(FRONDS)
    a = d.normalized()
    b = a.cross(Vector((rnd.uniform(-1, 1), rnd.uniform(-1, 1), rnd.uniform(-1, 1)))).normalized()
    w = L * asp
    q = [p - b * w / 2, p + a * L - b * w / 2, p + a * L + b * w / 2, p + b * w / 2]
    uv = [(u0, v0), (u1, v0), (u1, v1), (u0, v1)] if not flip else [(u1, v0), (u0, v0), (u0, v1), (u1, v1)]
    G.quad(q, 'cut_fronds', uv)


def tree(G, base, h, seed):
    """a street tree grown as one: a leaning, tapering trunk to its crown break; four to six scaffold limbs, each branching twice
    more, every branch bending as it grows (up toward the light, the outer twigs arching); the twigs carry leaf cards (scanned
    fronds), seven or so each, splayed out and drooping: a crown of leaves, a canopy you can see branches through"""
    r = random.Random(seed)
    sides = (9, 7, 5, 4)
    kids = ((4, 6), (3, 4), (3, 4))
    spread = ((0.55, 0.95), (0.5, 0.9), (0.45, 0.85))
    fac = (0.42, 0.55, 0.6)

    def grow(p0, d, length, rad, level):
        segs = (4, 3, 2, 2)[level]
        pts, dirs = [p0], []
        dv = d.normalized()
        for i in range(segs):
            bend = Vector((r.gauss(0, 0.14), r.gauss(0, 0.14), (0.1, 0.06, 0.02, -0.12)[level]))
            dv = (dv + bend).normalized()
            pts.append(pts[-1] + dv * length / segs)
            dirs.append(dv)
        rads = [rad * (1 - 0.45 * i / segs) for i in range(segs + 1)]
        for i in range(segs):
            tube(G, pts[i], pts[i + 1], rads[i], rads[i + 1], 'bark', sides[level])
        if level == 3:
            for k in range(r.randint(22, 28)):
                t = r.uniform(0.2, 1.0)
                i = min(int(t * segs), segs - 1)
                q = pts[i].lerp(pts[i + 1], t * segs - i)
                out = (dirs[i] * 0.6 + Vector((r.uniform(-1, 1), r.uniform(-1, 1), r.uniform(-0.6, 0.4)))).normalized()
                frond(G, q, out, r.uniform(0.8, 1.2), r)
            return
        lo, hi = kids[level]
        n = r.randint(lo, hi)
        az0 = r.uniform(0, 2 * math.pi)
        for k in range(n):
            t = r.uniform(0.82, 1.0) if level == 0 else r.uniform(0.3, 1.0)
            i = min(int(t * segs), segs - 1)
            q = pts[i].lerp(pts[i + 1], t * segs - i)
            pd = dirs[i]
            u = pd.cross(Vector((0, 0, 1)))
            if u.length < 1e-3:
                u = Vector((1, 0, 0))
            u.normalize()
            v = pd.cross(u)
            az = az0 + 2 * math.pi * k / n + r.uniform(-0.4, 0.4)
            el = r.uniform(*spread[level])
            cd = (pd * math.cos(el) + (u * math.cos(az) + v * math.sin(az)) * math.sin(el)).normalized()
            grow(q, cd, length * fac[level] * r.uniform(0.85, 1.15) * (1.0 if level else 2.1), rads[i] * 0.62, level + 1)
        if level == 2:   # leaves at the branch's own tip too
            for k in range(10):
                frond(G, pts[-1], (dirs[-1] + Vector((r.uniform(-1, 1), r.uniform(-1, 1), r.uniform(-0.5, 0.3)))).normalized(), r.uniform(0.5, 0.75), r)

    lean = Vector((r.uniform(-0.08, 0.08), r.uniform(-0.08, 0.08), 1))
    grow(base + Vector((0, 0, -0.1)), lean, h * 0.4, 0.2, 0)


def import_prop(name, keep=None, ratio=None):
    """a Poly Haven glTF prop, imported into the scene, joined, decimated to ratio; the original kept hidden as the template"""
    import glob
    g = glob.glob(os.path.join(DL, name, '*.gltf'))
    if not g:
        return None
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=g[0])
    obs = [o for o in bpy.data.objects if o not in before and o.type == 'MESH']
    if keep:
        for o in obs:
            if not any(k in o.name for k in keep):
                bpy.data.objects.remove(o)
        obs = [o for o in bpy.data.objects if o.name in {x.name for x in obs if x.name in bpy.data.objects}]
        obs = [o for o in bpy.data.objects if o not in before and o.type == 'MESH']
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = obs[0]
    if len(obs) > 1:
        bpy.ops.object.join()
    ob = bpy.context.view_layer.objects.active
    bpy.ops.object.transform_apply(location=False, rotation=True, scale=True)
    if ratio:
        dm = ob.modifiers.new('dec', 'DECIMATE')
        dm.ratio = ratio
        bpy.ops.object.modifier_apply(modifier='dec')
    for o in [o for o in bpy.data.objects if o not in before and o != ob]:
        bpy.data.objects.remove(o)
    ob.name = 'tpl_' + name
    ob.hide_render = True
    ob.hide_viewport = True
    return ob


def place(tpl, loc, x_axis, col, name, scale=1.0):
    ob = tpl.copy()
    ob.data = tpl.data
    ob.name = name
    ob.hide_render = ob.hide_viewport = False
    x = Vector(x_axis).normalized()
    y = Vector((0, 0, 1)).cross(x)
    m = Matrix((x, y, Vector((0, 0, 1)))).transposed().to_4x4()
    ob.matrix_world = Matrix.Translation(loc) @ m @ Matrix.Scale(scale, 4)
    col.objects.link(ob)
    return ob


def build_props(col, bvh):
    ac = import_prop('exterior_aircon_unit', keep=['exterior_aircon_unit'], ratio=0.06)
    fe = import_prop('modular_fire_escape', ratio=0.5)
    bin_ = import_prop('metal_trash_can', ratio=0.25)
    hyd = import_prop('fire_hydrant', ratio=0.06)
    out = []
    for k, pr in enumerate(PROPS):
        side = Vector((0, 0, 1)).cross(Vector(pr[2]))
        if on_course(pr[1], pr[1] + side * 0.6, pr[1] - side * 0.6):
            continue   # it would hang where the chase camera goes
        ob = None
        if pr[0] == 'ac' and ac:
            ob = place(ac, pr[1], pr[2], col, f'ac_{k:03d}', 0.5)
        elif pr[0] == 'fire_escape' and fe:
            ob = place(fe, pr[1], pr[2], col, f'fire_escape_{k:03d}', 0.62)
        if ob is not None:
            bb = [ob.matrix_world @ Vector(c) for c in ob.bound_box]
            lo_, hi_ = Vector([min(q[i] for q in bb) for i in range(3)]), Vector([max(q[i] for q in bb) for i in range(3)])
            grid = [Vector((lo_.x + (hi_.x - lo_.x) * a, lo_.y + (hi_.y - lo_.y) * b, lo_.z + (hi_.z - lo_.z) * c))
                    for a in np.linspace(0, 1, 5) for b in np.linspace(0, 1, 5) for c in np.linspace(0, 1, 6)]
            if on_course(*grid):   # its box reaches over the pavement under the chase camera's height
                bpy.data.objects.remove(ob)
                continue
            out.append(ob)
    # bins and hydrants along the pavements: every few lamps, on the building side of the lamp
    for k, lp in enumerate(L['lamps']):
        head = Vector(S.b(lp['head']))
        hit = bvh.ray_cast(head + Vector((0, 0, 1)), Vector((0, 0, -1)))
        if not hit[0]:
            continue
        st = min(L['stations'], key=lambda s: (s['centre'][0] - lp['head'][0]) ** 2 + (s['centre'][2] - lp['head'][2]) ** 2)
        c = Vector(S.b(st['centre']))
        away = Vector((hit[0].x - c.x, hit[0].y - c.y, 0)).normalized()
        along = Vector((-away.y, away.x, 0))
        p = hit[0] + away * 0.9 + along * 2.5
        h2 = bvh.ray_cast(p + Vector((0, 0, 2)), Vector((0, 0, -1)))
        if not h2[0] or on_course(h2[0] + Vector((0, 0, 0.3))):
            continue
        if True:   # (bins and hydrants stood on the pavement, the game's course: none)
            continue
        if k % 3 == 0 and bin_:
            out.append(place(bin_, h2[0], along, col, f'bin_{k:02d}', 0.5))
        elif k % 3 == 1 and hyd:
            out.append(place(hyd, h2[0], along, col, f'hydrant_{k:02d}', 0.9))
    return out


# ---------------------------------------------------------------- skyline
def sky_facade(kind):
    """a distant tower's facade material: its tile's albedo (wall, frames, glass with the sky in it), its lit rooms as emission
    (gen_art.py skyline_facades); glass smooth (it mirrors the sky), the rest matte"""
    name = 'sky_' + kind
    if name in MATS:
        return name
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    a = nt.nodes.new('ShaderNodeTexImage')
    a.image = image(os.path.join(ART, f'skyline_{kind}_albedo.png'))
    a.name = 'albedo'
    e = nt.nodes.new('ShaderNodeTexImage')
    e.image = image(os.path.join(ART, f'skyline_{kind}_emit.png'))
    nt.links.new(a.outputs['Color'], b.inputs['Base Color'])
    nt.links.new(e.outputs['Color'], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = 2.2
    b.inputs['Roughness'].default_value = 0.12 if kind == 'glass' else 0.8
    m['emit'] = 2.2
    MATS[name] = m
    return name


def emit_colour(name, rgb, strength):
    if name not in MATS:
        m = bpy.data.materials.new(name)
        m.use_nodes = True
        b = m.node_tree.nodes['Principled BSDF']
        b.inputs['Base Color'].default_value = (*rgb, 1)
        b.inputs['Emission Color'].default_value = (*rgb, 1)
        b.inputs['Emission Strength'].default_value = strength
        m['emit'] = strength
        MATS[name] = m
    return name


ACCENTS = [('accent_cyan', (0.25, 0.85, 1.0)), ('accent_magenta', (1.0, 0.25, 0.75)), ('accent_amber', (1.0, 0.62, 0.2)), (None, None)]


def tower(G, base, ax, ay, w, dd, h, r, kind=None):
    """a distant building with its own architecture on its footprint (base centre, axes, width, depth, height): a podium, the shaft
    (set back on a tall one) and a crown; a facade tile per kind at real scale (1.5 m bays, 3.5 m floors: 12 x 28 m a tile), lit rooms
    in clusters; a lit accent band at the crown on some (the scene's cyan, magenta, amber), and on the roof a water tank, plant, an
    antenna with its red aviation light"""
    kind = kind or (r.choice(['glass', 'glass', 'concrete', 'apartment']) if h > 70 else r.choice(['concrete', 'brick', 'apartment', 'brick']))
    fac = sky_facade(kind)
    if h > 60:
        parts = [(1.0, 0.0, min(12.0, h * 0.12)), (0.88, min(12.0, h * 0.12), h * 0.82), (0.7, h * 0.82, h)]
    else:
        parts = [(1.0, 0.0, h)]
    u0 = r.random()
    for k, (sc, h0, h1) in enumerate(parts):
        X, Y = ax * w / 2 * sc, ay * dd / 2 * sc
        c0, c1 = base + Vector((0, 0, h0)), base + Vector((0, 0, h1))
        u = u0
        for (a0, b0, ln) in ((-X - Y, X - Y, w * sc), (X - Y, X + Y, dd * sc), (X + Y, -X + Y, w * sc), (-X + Y, -X - Y, dd * sc)):
            uv = [(u, h0 / 28.0), (u + ln / 12.0, h0 / 28.0), (u + ln / 12.0, h1 / 28.0), (u, h1 / 28.0)]
            G.quad([c0 + a0, c0 + b0, c1 + b0, c1 + a0], fac, uv)
            u += ln / 12.0
        G.quad([c1 - X - Y, c1 + X - Y, c1 + X + Y, c1 - X + Y], 'roof')
        if k < len(parts) - 1 or len(parts) == 1:   # a ledge where it steps back, a parapet on top
            G.box(c1 + Vector((0, 0, 0.5)), ax, ay, (w * sc + 0.4, dd * sc + 0.4, 1.0), 'concrete_panels', faces=('front', 'back', 'left', 'right', 'top'))
    top = base + Vector((0, 0, h))
    sc = parts[-1][0]
    acc = r.choice(ACCENTS)
    if acc[0] and h > 40:
        G.box(top + Vector((0, 0, -1.6)), ax, ay, (w * sc + 0.1, dd * sc + 0.1, 0.5), emit_colour(acc[0], acc[1], 6.0), faces=('front', 'back', 'left', 'right'))
    if kind != 'glass':
        tk = top + ax * w * sc * 0.25 + ay * dd * sc * 0.2
        cyl(G, tk + Vector((0, 0, 1.0)), tk + Vector((0, 0, 4.0)), 1.5, 1.5, 'corrugated', 12)
        for lg in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            G.box(tk + (ax * lg[0] + ay * lg[1]) * 1.0 + Vector((0, 0, 0.5)), ax, ay, (0.15, 0.15, 1.0), 'metal_dark')
    G.box(top - ax * w * sc * 0.2 + Vector((0, 0, 1.0)), ax, ay, (min(6.0, w * sc * 0.3), min(4.0, dd * sc * 0.3), 2.0), 'corrugated')
    if h > 60:
        an = top + ay * dd * sc * 0.25
        cyl(G, an, an + Vector((0, 0, 9.0)), 0.12, 0.05, 'metal_grey', 6)
        G.box(an + Vector((0, 0, 9.2)), ax, ay, (0.35, 0.35, 0.35), emit_colour('aviation_red', (1.0, 0.05, 0.03), 12.0))


def footprint_on_course(base, X, Y, h, step=1.0):
    """does a box (its base centre, half axes X, Y, height h, Blender metres) reach into the game's course anywhere over its
    footprint (sampled every `step` metres): the course's surface there, up its clearance, against the box's foot and top"""
    nx, ny = max(2, int(2 * X.length / step) + 1), max(2, int(2 * Y.length / step) + 1)
    pts = [base + X * (2 * i / (nx - 1) - 1) + Y * (2 * j / (ny - 1) - 1) for i in range(nx) for j in range(ny)]
    g = to_game([tuple(q) for q in pts])
    P = pk()   # the judge's: a column of the box over a course cell up to the envelope's top, or down to the ground
    ii = ((g[:, 0] - P.x0) / P.cell).astype(int)
    jj = ((g[:, 2] - P.z0) / P.cell).astype(int)
    ok = (ii >= 0) & (ii < P.course.shape[1]) & (jj >= 0) & (jj < P.course.shape[0])
    top = P.top[jj[ok], ii[ok]]
    gr = P.ground[jj[ok], ii[ok]]
    on = P.course[jj[ok], ii[ok]]
    y0 = g[ok, 1]
    y1 = y0 + h / FT
    gr = np.where(np.isfinite(gr), gr, top - 12.0)
    return bool((on & np.isfinite(top) & (y0 < top) & (y1 > gr - 1.0)).any())


def build_skyline(col, bvh=None):
    """the city beyond the stretch: towers with lit window grids (skyline_windows: 16 px a floor of 3.5 m, 12 px a 3 m bay) beyond
    the corridor (never inside it: the N64 scenery there is not hidden), most of them in the hill straight's vista, and a landmark: a
    tall tower with a lit crown and a spire at the end of the vista"""
    E = Geo('skyline')
    m = emit_mat('emit_skyline', 'skyline_windows', 1.6).name
    st = L['stations']
    end = st[-1]
    hw = L['stretch']['half_width'] * FT
    e = Vector(S.b(end['centre']))
    hd = Vector(S.b([end['centre'][0] + end['heading'][0], end['centre'][1], end['centre'][2] + end['heading'][1]])) - e
    hd.z = 0
    hd.normalize()
    side = Vector((-hd.y, hd.x, 0))
    r = random.Random(7)
    spots = []
    if ORIGINAL_TOWERS:   # the original's own towers, where it has them, at their height and footprint, in their material family
        kinds = {'glass': 'glass', 'concrete': 'concrete', 'brick': 'brick', 'brick_brown': 'brick', 'stucco': 'apartment',
                 'stucco_warm': 'apartment', 'stucco_colour': 'apartment'}
        n_ = 0
        for tw in ORIGINAL_TOWERS:
            if tw['depth_ft'] < 15 or tw['width_ft'] < 15:
                continue   # a flat backdrop card, not a tower
            cs_ = np.array([[x['centre'][0], x['centre'][2]] for x in L['stations']])
            if np.min(np.hypot(cs_[:, 0] - tw['centre'][0], cs_[:, 1] - tw['centre'][2])) - max(tw['width_ft'], tw['depth_ft']) * 0.75 < 200:
                continue   # its footprint would reach the street's own blocks (they are the lots)
            base = Vector(S.b(tw['centre']))
            ax = Vector(S.b((tw['centre'][0] + tw['axis'][0], tw['centre'][1], tw['centre'][2] + tw['axis'][1]))) - base
            ax.z = 0
            ax.normalize()
            ay = Vector((-ax.y, ax.x, 0))
            w = float(np.clip(tw['width_ft'] * FT, 12, 70))
            dd = float(np.clip(tw['depth_ft'] * FT, 12, 70))
            h = tw['height_m']
            if footprint_on_course(base - Vector((0, 0, 40)), ax * w / 2 * 1.05, ay * dd / 2 * 1.05, h + 40):
                continue
            tower(E, base - Vector((0, 0, 40.0)), ax, ay, w, dd, h + 40.0, random.Random(n_), kind=kinds.get(tw['family'], 'concrete'))
            n_ += 1
        print('skyline: %d of the original\'s towers' % n_)
        return E.build(col)
    # the vista past the end (the runtime hides the N64 buildings there): three layers, tall enough to clear the hill's crest from
    # the straight (eye ~30 m up at f1600, the crest ~48 m higher 170 m on: a slope of ~0.28)
    for (n_, d0, d1, h0, h1) in ((10, 110, 260, 50, 110), (16, 260, 600, 150, 280), (16, 600, 1400, 260, 480)):
        for k in range(n_):
            d = r.uniform(d0, d1)
            spots.append((e + hd * d + side * r.uniform(-1, 1) * (40 + 0.55 * d), (h0, h1), d))
    for k in range(18):   # either side of the hill straight, behind the rebuilt blocks
        stt = st[r.randrange(len(st) // 3, len(st))]
        c = Vector(S.b(stt['centre']))
        n = Vector(S.b([stt['centre'][0] + stt['normal'][0], stt['centre'][1], stt['centre'][2] + stt['normal'][1]])) - c
        n.z = 0
        n.normalize()
        spots.append((c + n * r.choice([-1, 1]) * r.uniform(hw + 30, hw + 300), (70, 200), 0))
    # the back row: mid-rise blocks between the rebuilt lots and the corridor's edge (the N64 there is hidden)
    for k in range(0, len(st), 4):
        stt = st[k]
        c = Vector(S.b(stt['centre']))
        n = Vector(S.b([stt['centre'][0] + stt['normal'][0], stt['centre'][1], stt['centre'][2] + stt['normal'][1]])) - c
        n.z = 0
        n.normalize()
        for sg in (-1, 1):
            spots.append((c + n * sg * r.uniform(58, hw - 8), (22, 60), -1))
    zend = S.b([0, end['centre'][1] - 200, 0])[2]
    for k, (p, (h0, h1), d) in enumerate(spots):
        near = min(((Vector(S.b(x['centre'])) - p).to_2d().length for x in st))
        if d == -1:
            if near < 55:
                continue
        elif d == 0 and near < hw + 20:
            continue
        w, dd, h = r.uniform(20, 46), r.uniform(20, 40), r.uniform(h0, h1)
        if d == -1:
            w, dd = r.uniform(18, 26), r.uniform(14, 20)
        a = r.uniform(0, math.pi) if d != -1 else math.atan2(hd.y, hd.x)
        ax = Vector((math.cos(a), math.sin(a), 0))
        ay = Vector((-ax.y, ax.x, 0))
        hit = bvh.ray_cast(Vector((p.x, p.y, 500)), Vector((0, 0, -1))) if bvh else (None,)
        z0 = (hit[0].z - 2) if hit[0] is not None else (S.b([0, C.station_at(L, 0)['centre'][1], 0])[2] if d == -1 else zend)
        if d == -1 and hit[0] is None:
            near_st = min(st, key=lambda x: (Vector(S.b(x['centre'])) - p).to_2d().length)
            z0 = S.b(near_st['centre'])[2] - 3
            h += 3
        c = Vector((p.x, p.y, z0 + h / 2))
        X, Y, Z = ax * w / 2, ay * dd / 2, Vector((0, 0, h / 2))
        if footprint_on_course(Vector((p.x, p.y, z0)), X * (1 + 0.8 / w), Y * (1 + 0.8 / dd), h):
            continue   # the game's course runs there (the track beyond the stretch)
        tower(E, Vector((p.x, p.y, z0 - 40.0)), ax, ay, w, dd, h + 40.0, r)   # its base down into the ground (never floating)
    # the landmark: on the vista's axis, far
    z0 = S.b([0, end['centre'][1] - 200, 0])[2]
    for dist in range(950, 2000, 60):   # on the vista's axis, past wherever the game's course runs
        p = e + hd * dist
        if not footprint_on_course(Vector((p.x, p.y, z0)), hd * 36, side * 36, 620):
            break
    for (w, h0, h1) in ((70, 0, 420), (50, 420, 540), (34, 540, 600)):
        c = Vector((p.x, p.y, z0 + (h0 + h1) / 2))
        X, Y, Z = hd * w / 2, side * w / 2, Vector((0, 0, (h1 - h0) / 2))
        u0 = 0.3
        for (a0, b0) in ((c - X - Y, c + X - Y), (c + X - Y, c + X + Y), (c + X + Y, c - X + Y), (c - X + Y, c - X - Y)):
            uv = [(u0, h0 / 28.0), (u0 + w / 12.0, h0 / 28.0), (u0 + w / 12.0, h1 / 28.0), (u0, h1 / 28.0)]
            E.quad([a0 - Z, b0 - Z, b0 + Z, a0 + Z], sky_facade('glass'), uv)
            u0 += w / 12.0
        E.quad([c - X - Y + Z, c + X - Y + Z, c + X + Y + Z, c - X + Y + Z], 'metal_dark')
    ring = emit_mat('emit_crown', 'lamp_lens', 6.0).name
    c = Vector((p.x, p.y, z0 + 602))
    for k in range(16):   # the crown's lit fins, then the spire
        a0, a1 = 2 * math.pi * k / 16, 2 * math.pi * (k + 0.55) / 16
        q0 = c + Vector((math.cos(a0), math.sin(a0), 0)) * 15
        q1 = c + Vector((math.cos(a1), math.sin(a1), 0)) * 15
        E.quad([q0, q1, q1 + Vector((0, 0, 14)), q0 + Vector((0, 0, 14))], ring, [(0, 0), (1, 0), (1, 1), (0, 1)])
    E.box(c + Vector((0, 0, 60)), (1, 0, 0), (0, 1, 0), (1.5, 1.5, 120), 'metal_grey')
    E.box(c + Vector((0, 0, 121)), (1, 0, 0), (0, 1, 0), (2.0, 2.0, 2.0), ring)
    return E.build(col)


# ---------------------------------------------------------------- lights, world
def build_lights(col):
    for k, (p, c) in enumerate(LAMPS):
        ld = bpy.data.lights.new(f'light_lamp_{k:02d}', 'SPOT')
        ld.energy = 1600
        ld.color = c
        ld.spot_size = math.radians(140)
        ld.spot_blend = 0.6
        ld.shadow_soft_size = 0.25
        ob = bpy.data.objects.new(ld.name, ld)
        ob.location = p
        col.objects.link(ob)
        ld2 = bpy.data.lights.new(f'light_lamp_{k:02d}_glow', 'POINT')
        ld2.energy = 60
        ld2.color = c
        ld2.shadow_soft_size = 0.3
        ob2 = bpy.data.objects.new(ld2.name, ld2)
        ob2.location = p + Vector((0, 0, 0.3))
        col.objects.link(ob2)
    for k, sp in enumerate(SPILL):
        p, d, c, e = sp[:4]
        kind = sp[4] if len(sp) > 4 else 'area'
        if kind == 'point':
            ld = bpy.data.lights.new(f'door_{k:02d}', 'POINT')
            ld.energy = e
            ld.shadow_soft_size = 0.2
        elif kind == 'spot':
            ld = bpy.data.lights.new(f'board_{k:02d}', 'SPOT')
            ld.spot_size = math.radians(70)
            ld.energy = e
        else:
            ld = bpy.data.lights.new(f'shop_{k:02d}', 'AREA')
            ld.shape = 'RECTANGLE'
            ld.size, ld.size_y = 2.5, 1.8
            ld.energy = e
        ld.color = c
        ob = bpy.data.objects.new(ld.name, ld)
        ob.location = p
        ob.rotation_euler = Vector(d).to_track_quat('-Z', 'Y').to_euler()
        col.objects.link(ob)
    # the moon: a faint cool key from high behind the corner
    sun = bpy.data.lights.new('moon', 'SUN')
    sun.energy = 0.55
    sun.color = (0.45, 0.55, 1.0)
    sun.angle = math.radians(1.5)
    ob = bpy.data.objects.new('moon', sun)
    ob.rotation_euler = (math.radians(55), 0, math.radians(200))
    col.objects.link(ob)


def build_world(fog=True):
    """a rainy night city sky: violet-magenta light pollution at the horizon, deep blue-violet overhead, low clouds lit from
    below; and the air: a height fog over the stretch (denser at street level, thinning upward) that scatters the lamps' and
    signs' light (stills only: the bake leaves it out, the runtime's lit haze is the game's own)"""
    sc = bpy.context.scene
    w = bpy.data.worlds.new('night')
    sc.world = w
    w.use_nodes = True
    nt = w.node_tree
    bg = nt.nodes['Background']
    tc = nt.nodes.new('ShaderNodeTexCoord')
    sep = nt.nodes.new('ShaderNodeSeparateXYZ')
    nt.links.new(tc.outputs['Generated'], sep.inputs[0])
    ramp = nt.nodes.new('ShaderNodeValToRGB')
    el = ramp.color_ramp.elements
    el[0].position, el[0].color = 0.47, (0.1, 0.04, 0.17, 1)
    el[1].position, el[1].color = 0.8, (0.004, 0.007, 0.04, 1)
    e2 = el.new(0.53); e2.color = (0.06, 0.03, 0.15, 1)
    e3 = el.new(0.62); e3.color = (0.015, 0.02, 0.09, 1)
    nt.links.new(sep.outputs['Z'], ramp.inputs['Fac'])
    # low clouds: noise over the lower sky, lit warm from below
    nz = nt.nodes.new('ShaderNodeTexNoise')
    nz.inputs['Scale'].default_value = 3.0
    nz.inputs['Detail'].default_value = 6.0
    nt.links.new(tc.outputs['Generated'], nz.inputs['Vector'])
    cl = nt.nodes.new('ShaderNodeValToRGB')
    cl.color_ramp.elements[0].position, cl.color_ramp.elements[0].color = 0.5, (0, 0, 0, 1)
    cl.color_ramp.elements[1].position, cl.color_ramp.elements[1].color = 0.8, (0.05, 0.03, 0.1, 1)
    nt.links.new(nz.outputs['Fac'], cl.inputs['Fac'])
    band = nt.nodes.new('ShaderNodeMapRange')
    band.inputs['From Min'].default_value, band.inputs['From Max'].default_value = 0.66, 0.5
    nt.links.new(sep.outputs['Z'], band.inputs['Value'])
    mul = nt.nodes.new('ShaderNodeMix'); mul.data_type = 'RGBA'; mul.blend_type = 'MULTIPLY'
    mul.inputs['Factor'].default_value = 1.0
    nt.links.new(cl.outputs['Color'], mul.inputs['A'])
    nt.links.new(band.outputs['Result'], mul.inputs['B'])
    add = nt.nodes.new('ShaderNodeMix'); add.data_type = 'RGBA'; add.blend_type = 'ADD'
    add.inputs['Factor'].default_value = 1.0
    nt.links.new(ramp.outputs['Color'], add.inputs['A'])
    nt.links.new(mul.outputs['Result'], add.inputs['B'])
    nt.links.new(add.outputs['Result'], bg.inputs['Color'])
    bg.inputs['Strength'].default_value = 1.0
    if not fog:
        return
    # the height fog: a box over the stretch, its density falling off with height above the street
    zs = [S.b(x['centre'])[2] for x in L['stations']]
    xs = [S.b(x['centre'])[0] for x in L['stations']]
    ys = [S.b(x['centre'])[1] for x in L['stations']]
    bpy.ops.mesh.primitive_cube_add(location=((min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2, min(zs) + 60))
    box = bpy.context.active_object
    box.name = 'fog_volume'
    box.scale = ((max(xs) - min(xs)) / 2 + 900, (max(ys) - min(ys)) / 2 + 900, 140)
    m = bpy.data.materials.new('fog')
    m.use_nodes = True
    mt = m.node_tree
    for n in list(mt.nodes):
        if n.type == 'BSDF_PRINCIPLED':
            mt.nodes.remove(n)
    vol = mt.nodes.new('ShaderNodeVolumePrincipled')
    vol.inputs['Color'].default_value = (0.42, 0.48, 1.0, 1)
    vol.inputs['Anisotropy'].default_value = 0.55
    tco = mt.nodes.new('ShaderNodeTexCoord')
    sp = mt.nodes.new('ShaderNodeSeparateXYZ')
    mt.links.new(tco.outputs['Object'], sp.inputs[0])
    dens = mt.nodes.new('ShaderNodeMapRange')   # object z -1 (bottom) .. 1 (top): dense low, thin high
    dens.inputs['From Min'].default_value, dens.inputs['From Max'].default_value = -0.6, 0.6
    dens.inputs['To Min'].default_value, dens.inputs['To Max'].default_value = 0.01, 0.0006
    mt.links.new(sp.outputs['Z'], dens.inputs['Value'])
    mt.links.new(dens.outputs['Result'], vol.inputs['Density'])
    mt.links.new(vol.outputs[0], mt.nodes['Material Output'].inputs['Volume'])
    box.data.materials.append(m)
    box['still_only'] = 1


# ---------------------------------------------------------------- the course check
GROUND_OBJECTS = ('ground', 'road_marks')   # the N64 surface itself and the decals on it


def judge_intrudes(g):
    """the parity judge's own keep-out test (tools/parity/keepout.py, through tools/rebuild/parity_envelope.py --test: it needs
    scipy and the game's ground query, so it runs in its Python) on the points near the course or the camera (game feet)"""
    import subprocess
    import tempfile
    P_ = pk()
    i = ((g[:, 0] - P_.x0) / P_.cell).astype(int)
    j = ((g[:, 2] - P_.z0) / P_.cell).astype(int)
    ok = (i >= 0) & (i < P_.course.shape[1]) & (j >= 0) & (j < P_.course.shape[0])
    near = np.zeros(len(g), bool)
    top = np.full(len(g), -np.inf)
    top[ok] = P_.top[j[ok], i[ok]]
    gr = np.full(len(g), np.nan)
    gr[ok] = P_.ground[j[ok], i[ok]]
    near[ok] = (g[ok, 1] < top[ok] + 3.0) & ((g[ok, 1] > gr[ok] - 3.0) | ~np.isfinite(gr[ok]))
    if not near.any():
        return np.zeros(len(g), bool)
    if '_GROWN' not in globals():   # the course grown 3 ft, for the points beside it
        c_ = P_.course.copy()
        for _ in range(3):
            c_ = c_ | np.roll(c_, 1, 0) | np.roll(c_, -1, 0) | np.roll(c_, 1, 1) | np.roll(c_, -1, 1)
        globals()['_GROWN'] = c_
    near[ok] &= np.isfinite(top[ok]) | _GROWN[j[ok], i[ok]]
    idx = np.flatnonzero(near)
    if not len(idx):
        return np.zeros(len(g), bool)
    d = tempfile.mkdtemp()
    np.save(os.path.join(d, 'pts.npy'), g[idx])
    subprocess.run(['nice', '-n', '19', opt('--judge-python', '/opt/homebrew/bin/python3.13'), '-I', os.path.join(HERE_DIR, 'parity_envelope.py'),
                    os.path.join(d, 'mask.npy'), '--test', os.path.join(d, 'pts.npy')], check=True, capture_output=True)
    m = np.load(os.path.join(d, 'mask.npy'))
    out = np.zeros(len(g), bool)
    out[idx] = m[:, 0] | m[:, 1]
    return out


HERE_DIR = os.path.dirname(os.path.abspath(__file__))


def keepout_check():
    """every solid of the scene (every mesh but the ground and its decals) against the game's course and its chase camera's space
    (keepout.py): the vertices, the face centres, and big faces sampled every ~1.5 m. Writes OUT/keepout_report.json; returns the
    intruding objects (name -> count, the materials, a point in Blender metres)"""
    dg = bpy.context.evaluated_depsgraph_get()
    bad, batch = {}, []
    for ob in bpy.data.objects:
        if ob.type != 'MESH' or ob.hide_render or ob.name in GROUND_OBJECTS or ob.get('still_only') or ob.get('n64_match'):
            continue   # (the game's own trees, lamps and buildings, where it has them: the original car meets them there too)
        me = ob.evaluated_get(dg).to_mesh()
        nv, nf = len(me.vertices), len(me.polygons)
        co = np.zeros(nv * 3)
        me.vertices.foreach_get('co', co)
        co = co.reshape(-1, 3)
        cen = np.zeros(nf * 3)
        me.polygons.foreach_get('center', cen)
        cen = cen.reshape(-1, 3)
        area = np.zeros(nf)
        me.polygons.foreach_get('area', area)
        mi = np.zeros(nf, np.int64)
        me.polygons.foreach_get('material_index', mi)
        pts, mat = [co, cen], [np.full(nv, -1), mi]
        for k in np.flatnonzero(area > 2.0):   # big faces: a grid over them (fans from the centre)
            vs = co[list(me.polygons[k].vertices)]
            n = int(min(40, max(2, math.sqrt(area[k]) / 1.5)))
            u = np.linspace(0, 1, n + 1)[1:, None, None, None]
            v = np.linspace(0, 1, n + 1)[None, :, None, None]
            a, b = vs[None, None], np.roll(vs, -1, 0)[None, None]
            g = (cen[k] + (a + (b - a) * v - cen[k]) * u).reshape(-1, 3)
            pts.append(g)
            mat.append(np.full(len(g), mi[k]))
        P = np.concatenate(pts)
        M = np.concatenate(mat)
        W = np.asarray(ob.matrix_world)
        P = P @ W[:3, :3].T + W[:3, 3]
        names = [m_.name if m_ else '(none)' for m_ in me.materials]
        batch.append((ob.name, P, M, names))
        ob.evaluated_get(dg).to_mesh_clear()
    allP = np.concatenate([b_[1] for b_ in batch]) if batch else np.zeros((0, 3))
    hits = judge_intrudes(to_game(allP)) if len(allP) else np.zeros(0, bool)   # one call: the judge's own test
    o_ = 0
    for name, P, M, names in batch:
        hit = hits[o_:o_ + len(P)]
        o_ += len(P)
        if hit.any():
            per = {}
            for m in sorted(set(M[hit].tolist())):
                sel = hit & (M == m)
                nm = names[m] if 0 <= m < len(names) else '(vertex)'
                per[nm] = {'points': int(sel.sum()), 'at_blender_m': [round(v, 2) for v in P[sel][0]]}
            bad[name] = {'points': int(hit.sum()), 'materials': per}
    json.dump({'keepout': 'the parity judge\'s (tools/parity/keepout.py, run by tools/rebuild/parity_envelope.py --test)',
               'intruding': bad, 'n64_matched_exempt': N64_MATCHED}, open(os.path.join(OUT, 'keepout_report.json'), 'w'), indent=1)
    json.dump(N64_MATCHED, open(os.path.join(OUT, 'n64_matched.json'), 'w'), indent=1)
    return bad


# ---------------------------------------------------------------- stages
REMASTER = [False]


def scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    col = bpy.data.collections.new('rebuild')
    sc.collection.children.link(col)
    build_ground(col)
    bvh = ground_bvh()
    dump = opt('--n64', os.path.join(C.LANE, 'work', 'layout.npz'))
    REMASTER[0] = os.path.exists(dump) and '--remaster-faces' in argv   # (the face re-skin: kept behind its flag)
    if os.path.exists(dump) and '--procedural' not in argv:   # the original's buildings and towers, measured, drive ours
        import n64_remaster as NR
        d_ = np.load(dump, allow_pickle=True)
        inf_ = NR.texture_info(d_)
        LOT_PARAMS.update(NR.lot_params(d_, inf_, L))
        ORIGINAL_TOWERS.extend(NR.towers(d_, inf_, L))
        print('the original, measured: %d lots, %d towers' % (len(LOT_PARAMS), len(ORIGINAL_TOWERS)))
    build_terrain(col)
    if REMASTER[0]:   # the original's own buildings, remastered (the dump is local: without it, the procedural blocks)
        bobs = build_n64_city(col, dump)
    else:
        bobs = build_buildings(col, bvh)
    fac = BVHTree.FromObject(bobs[0], bpy.context.evaluated_depsgraph_get())
    build_walls(col, fac)
    build_street(col, bvh, fac)
    build_props(col, bvh)
    build_furniture(col, bvh)
    build_overhead(col, fac)
    if not REMASTER[0]:
        build_skyline(col, bvh)   # (remastered: the original's own towers are in the city)
    lights = bpy.data.collections.new('lights')
    sc.collection.children.link(lights)
    build_lights(lights)
    build_world()
    json.dump({'signs': SIGNS, 'lamps': len(LAMPS), 'shops_lit': len(SPILL)}, open(os.path.join(OUT, 'placed.json'), 'w'), indent=1)
    bad = keepout_check()
    missing = sorted({f'{m.name}: {n.image.name if n.image else "(no image)"}' for m in bpy.data.materials if m.use_nodes for n in m.node_tree.nodes
                      if n.type == 'TEX_IMAGE' and (n.image is None or not n.image.has_data and not (n.image.filepath and os.path.exists(bpy.path.abspath(n.image.filepath))) and n.image.source == 'FILE')})
    if missing:
        bad['missing textures (magenta)'] = {'points': len(missing), 'materials': {}, 'list': missing[:40]}
    print('textures: %d missing' % len(missing))
    mis = opening_check()
    if mis:
        bad['misplaced door / window / interior'] = {'points': len(mis), 'materials': {}, 'list': mis[:40]}
    iou = marking_check()
    if iou is not None and iou < 0.9:
        bad['road markings unlike the original\'s (IoU %.3f < 0.9)' % iou] = {'points': 1, 'materials': {}}
    if GROUND.get('road_seams'):
        bad['road seams (not road, off the game\'s height, or a step, seen from above on the road grid)'] = {'points': len(GROUND['road_seams']), 'materials': {}, 'list': GROUND['road_seams']}
    if GROUND.get('holes'):
        bad['ground holes (no ground over the course)'] = {'points': len(GROUND['holes']), 'materials': {}, 'spots_blender_m': GROUND['holes'][:40]}
    rep_ = json.load(open(os.path.join(OUT, 'keepout_report.json')))
    rep_['intruding'] = bad
    json.dump(rep_, open(os.path.join(OUT, 'keepout_report.json'), 'w'), indent=1, default=float)
    bpy.ops.wm.save_as_mainfile(filepath=BLEND)
    print('lots the course runs into (kept: the game\'s buildings, buildings_n64):', SKIPPED_LOTS)
    print('scene saved', BLEND, 'signs', len(SIGNS), 'lamps', len(LAMPS), 'spill', len(SPILL))
    if bad:
        for k, v in bad.items():
            print('KEEPOUT', k, v)
        if '--keepout-warn' not in argv:
            raise SystemExit('the rebuilt scene stands on the game\'s course or in its chase camera\'s space: %d objects (keepout_report.json)' % len(bad))
    else:
        print('keepout: clear')


def cycles(samples):
    sc = bpy.context.scene
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = THREADS
    sc.cycles.samples = samples
    sc.cycles.use_denoising = True
    sc.cycles.max_bounces = 4
    sc.cycles.volume_bounces = 0
    sc.cycles.volume_step_rate = 4.0
    sc.view_settings.view_transform = 'AgX'
    try:
        sc.view_settings.look = 'AgX - Punchy'
    except TypeError:
        pass
    sc.view_settings.exposure = 1.2


def review_cameras():
    """the review cameras: lane look's three frames (the game's eye and heading), a pavement-level side angle across the hill
    straight's facades, and an aerial down the straight from above the corner: name -> (eye, direction, vertical fov), Blender space"""
    cams = {}
    for name, frame in C.REVIEW_FRAMES.items():
        eye, fwd = C.camera_at(L, frame)
        cams[name] = (Vector(S.b(eye)), Vector(C.look_dir_blender(fwd)), C.CAMERA_FOV_Y)
    a = C.station_at(L, 760)
    c = Vector(S.b(a['centre']))
    n = Vector(S.b([a['centre'][0] + a['normal'][0], a['centre'][1], a['centre'][2] + a['normal'][1]])) - c
    hd = Vector(S.b([a['centre'][0] + a['heading'][0], a['centre'][1], a['centre'][2] + a['heading'][1]])) - c
    n.z = hd.z = 0
    eye = c - n.normalized() * 6.0 + Vector((0, 0, 1.7))
    cams['side_street_level'] = (eye, (n.normalized() * 1.0 + hd.normalized() * 0.9 + Vector((0, 0, 0.32))), 50.0)
    b = C.station_at(L, 330)
    e2 = Vector(S.b(b['centre'])) + Vector((0, 0, 70)) - hd.normalized() * 40
    t2 = Vector(S.b(C.station_at(L, 1000)['centre']))
    cams['aerial'] = (e2, t2 - e2, 45.0)
    # close-ups: two shopfronts on the hill straight (their signs from placed.json) from the far side of the road, and the start
    # line's chequer from a driver's eye a few metres before it (the f1150 heading)
    placed = os.path.join(OUT, 'placed.json')
    if os.path.exists(placed):
        shops = [(t, Vector(p)) for t, p in json.load(open(placed))['signs'] if '(' not in t]
        picks = []
        for t, p in shops:
            st = min(L['stations'], key=lambda x: (Vector(S.b(x['centre'])) - p).to_2d().length)
            if 820 < st['s'] < 1300 and all(abs(st['s'] - q) > 120 for q, *_ in picks):
                picks.append((st['s'], st, p))
        for k, (sv, st, p) in enumerate(picks[:2]):
            c = Vector(S.b(st['centre']))
            d = (p - c)
            d.z = 0
            d.normalize()
            hd = Vector(S.b([st['centre'][0] + st['heading'][0], st['centre'][1], st['centre'][2] + st['heading'][1]])) - c
            hd.z = 0
            eye = c - d * 4.0 - hd.normalized() * 2.0 + Vector((0, 0, 1.6))
            cams['shopfront_close' + ('_b' if k else '')] = (eye, p - Vector((0, 0, 1.8)) - eye, 45.0)
    # the owner's frame in the game at 5.58 s (~/Downloads/rush-owner-notes/68.png): the chase camera behind a car on the right-hand
    # pavement, looking up the street with the left-hand shops beyond the road
    a = C.station_at(L, 420)
    c = Vector(S.b(a['centre']))
    n = Vector(S.b([a['centre'][0] + a['normal'][0], a['centre'][1], a['centre'][2] + a['normal'][1]])) - c
    hd = Vector(S.b([a['centre'][0] + a['heading'][0], a['centre'][1], a['centre'][2] + a['heading'][1]])) - c
    n.z = hd.z = 0
    eye = c - n.normalized() * 8.0 - hd.normalized() * 5.0 + Vector((0, 0, 2.6))
    cams['owner_f340_left_shops'] = (eye, hd.normalized() * 1.0 + n.normalized() * 0.12 + Vector((0, 0, -0.1)), C.CAMERA_FOV_Y)
    # the owner's race-time frames from the game's own camera (the dump's eye path; race time t s ~ look frame 205 + 60 t):
    # 4.41 s at the first corner (73_road_f441.png), 5.58 s (68.png), 12.25 s the jump (69.png)
    for name, lf in (('f441_corner', 470), ('owner_f558', 540), ('jump_f1225', 940)):
        e_, f_ = C.camera_at(L, lf)
        cams[name] = (Vector(S.b(e_)), Vector(C.look_dir_blender(f_)), C.CAMERA_FOV_Y)
    for name, eye, d in high_cameras():
        if name.startswith('crest'):
            cams[name] = (eye, d, C.CAMERA_FOV_Y)
    # a street tree and a street light, close, from the road
    def across(target, s_min):
        st = min((x for x in L['stations'] if x['s'] > s_min), key=lambda x: (Vector(S.b(x['centre'])) - target).to_2d().length)
        c = Vector(S.b(st['centre']))
        d = target - c
        d.z = 0
        hd = Vector(S.b([st['centre'][0] + st['heading'][0], st['centre'][1], st['centre'][2] + st['heading'][1]])) - c
        hd.z = 0
        return c, d.length, d.normalized(), hd.normalized()
    def nearest_road(p):
        return min((Vector(S.b(x['centre'])) - p).to_2d().length for x in L['stations'] if x['s'] > 500)
    tr = min(L['trees'], key=lambda t: nearest_road(Vector(S.b(t['base']))))
    b = Vector(S.b(tr['base']))
    c, dist, d, hd = across(b, 500)
    eye = c - d * 2.0 - hd * 7.0 + Vector((0, 0, 1.7))
    cams['tree_close'] = (eye, b + Vector((0, 0, 4.0)) - eye, 60.0)
    lp = min(L['lamps'], key=lambda q: nearest_road(Vector(S.b(q['head']))) + 100 * (nearest_road(Vector(S.b(q['head']))) > 40))
    hpos = Vector(S.b(lp['head']))
    c, dist, d, hd = across(hpos, 500)
    eye = c - d * 2.0 - hd * 6.0 + Vector((0, 0, 1.7))
    cams['lamp_close'] = (eye, hpos - Vector((0, 0, 2.5)) - eye, 60.0)
    g = bpy.data.objects.get('ground')
    if g:
        me = g.data
        ids = [i for i, m in enumerate(me.materials) if m and m.name == 'start_check']
        fs = [p for p in me.polygons if ids and p.material_index == ids[0]]
        if fs:
            zmin = min(p.center.z for p in fs)
            fs = [p for p in fs if p.center.z < zmin + 1.0]   # the chequer on the road (not the start gantry's tops)
            c = sum((p.center * p.area for p in fs), Vector()) / sum(p.area for p in fs)
            _, fwd = C.camera_at(L, C.REVIEW_FRAMES['f1150_start_line'])
            f = Vector(C.look_dir_blender(fwd))
            f.z = 0
            f.normalize()
            eye = c - f * 9.0 + Vector((0, 0, 1.5))
            cams['start_checker'] = (eye, c - eye, 55.0)
    return cams


def high_cameras():
    """cameras high over the stretch, where the car flies a crest or the camera rides up: one every ~45 m, 14 m over the road and 10 m
    back, looking along and down it; one at each recorded eye (tools/rebuild/camera_eyes.json); the owner's jump at 12.25 s
    (~/Downloads/rush-owner-notes/69.png: over the crest at the stretch's end, high, looking down the next street)"""
    out = []
    S1 = L['stations'][-1]['s']
    for sv in np.arange(0.0, S1, 150.0):
        a = C.station_at(L, sv)
        c = Vector(S.b(a['centre']))
        hd = Vector(S.b([a['centre'][0] + a['heading'][0], a['centre'][1], a['centre'][2] + a['heading'][1]])) - c
        hd.z = 0
        hd.normalize()
        out.append((f'high_{int(sv):04d}', c + Vector((0, 0, 14.0)) - hd * 10.0, hd + Vector((0, 0, -0.45))))
    if os.path.exists(keepout.EYES):
        for k, e in enumerate(json.load(open(keepout.EYES))['eyes']):
            p = Vector(S.b(e))
            st = min(L['stations'], key=lambda x: (Vector(S.b(x['centre'])) - p).to_2d().length)
            if (Vector(S.b(st['centre'])) - p).to_2d().length > 40.0:
                continue   # an eye out on the rest of the track (the game's own scenery there, not the rebuild)
            c = Vector(S.b(st['centre']))
            hd = Vector(S.b([st['centre'][0] + st['heading'][0], st['centre'][1], st['centre'][2] + st['heading'][1]])) - c
            hd.z = 0
            out.append((f'eye_{k}', p, hd.normalized() + Vector((0, 0, -0.3))))
    a = C.station_at(L, S1 - 30)
    c = Vector(S.b(a['centre']))
    hd = Vector(S.b([a['centre'][0] + a['heading'][0], a['centre'][1], a['centre'][2] + a['heading'][1]])) - c
    hd.z = 0
    hd.normalize()
    out.append(('crest_1225', c + Vector((0, 0, 16.0)) - hd * 6.0, hd + Vector((0, 0, -0.42))))
    return out


def voidcheck():
    """renders the stretch from the high cameras (Workbench, flat, the sky transparent) and counts the void: pixels with nothing
    drawn that look below the horizon (the ground missing, a building standing on nothing). Writes OUT/void_<camera>.png (the void in
    magenta) and OUT/void_report.json; fails past 0.2 % of a frame"""
    bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
    sc = bpy.context.scene
    for o in bpy.data.objects:
        if o.get('still_only'):
            o.hide_render = True
    sc.render.engine = 'BLENDER_WORKBENCH'
    sc.render.film_transparent = True
    sc.display.shading.light = 'FLAT'
    sc.display.shading.color_type = 'SINGLE'
    W_, H_ = 320, 180
    sc.render.resolution_x, sc.render.resolution_y = W_, H_
    sc.render.resolution_percentage = 100
    rep_, worst = {}, 0.0
    for name, eye, d in high_cameras():
        cd = bpy.data.cameras.new(name)
        cd.sensor_fit = 'VERTICAL'
        cd.angle_y = math.radians(C.CAMERA_FOV_Y)
        cd.clip_start, cd.clip_end = 0.3, 4000
        ob = bpy.data.objects.new(name, cd)
        sc.collection.objects.link(ob)
        ob.location = eye
        ob.rotation_euler = Vector(d).to_track_quat('-Z', 'Y').to_euler()
        sc.camera = ob
        bpy.context.view_layer.update()
        path = os.path.join(OUT, f'void_{name}.png')
        sc.render.filepath = path
        bpy.ops.render.render(write_still=True)
        im = bpy.data.images.load(path)
        px = np.array(im.pixels[:], np.float32).reshape(H_, W_, 4)
        fr = [ob.matrix_world.to_3x3() @ v for v in cd.view_frame(scene=sc)]   # top-right, bottom-right, bottom-left, top-left
        u = np.linspace(0, 1, W_)[None, :, None]
        v = np.linspace(0, 1, H_)[:, None, None]   # row 0 the bottom
        tr, br, bl, tl = [np.array(q) for q in fr]
        dirs = (bl * (1 - u) + br * u) * (1 - v) + (tl * (1 - u) + tr * u) * v
        below = dirs[..., 2] / np.linalg.norm(dirs, axis=2) < -0.03
        void = (px[..., 3] < 0.5) & below
        frac = float(void.mean())
        worst = max(worst, frac)
        px[void] = (1, 0, 1, 1)
        im.pixels.foreach_set(px.ravel())
        im.save()
        rep_[name] = round(frac * 100, 3)
    json.dump({'void_percent': rep_, 'worst_percent': round(worst * 100, 3)}, open(os.path.join(OUT, 'void_report.json'), 'w'), indent=1)
    print('void check: worst %.3f %% (%s)' % (worst * 100, ', '.join(f'{k} {v}' for k, v in rep_.items() if v > 0.2)))
    if worst > 0.002 and '--void-warn' not in argv:
        raise SystemExit('void below the horizon from the high cameras: %.3f %% (void_report.json)' % (worst * 100))


def n64ref():
    """the original, as reference: every N64 triangle the dump saw (tools/rebuild/extract.py's layout.npz, --n64; never in git) with
    its own texels, unlit (the N64's textures carry its light), shot from the review cameras: OUT/n64_<camera>.png beside the rebuild's
    lit_<camera>.png. For looking and modelling only: nothing of it goes into the rebuild's files"""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    d = np.load(opt('--n64', os.path.join(C.LANE, 'work', 'layout.npz')), allow_pickle=True)
    tris, meta, uvs = d['tris'], d['meta'], d['uvs']
    tex = {int(k): (int(w), int(h), hx) for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex'])}
    mats, idx = {}, {}
    for key in sorted(set(int(k) for k in meta[:, 0])):
        m = bpy.data.materials.new('n64_%x' % key)
        m.use_nodes = True
        nt = m.node_tree
        for n in list(nt.nodes):
            if n.type != 'OUTPUT_MATERIAL':
                nt.nodes.remove(n)
        out = next(n for n in nt.nodes if n.type == 'OUTPUT_MATERIAL')
        em = nt.nodes.new('ShaderNodeEmission')
        tr = nt.nodes.new('ShaderNodeBsdfTransparent')
        mix = nt.nodes.new('ShaderNodeMixShader')
        if key in tex:
            w, h, hx = tex[key]
            a = np.frombuffer(bytes.fromhex(hx), np.uint8).reshape(h, w, 4).astype(np.float32) / 255
            im = bpy.data.images.new('n64tex_%x' % key, w, h, alpha=True)
            im.pixels.foreach_set(a[::-1].ravel())
            t = nt.nodes.new('ShaderNodeTexImage')
            t.image = im
            t.interpolation = 'Closest'
            nt.links.new(t.outputs['Color'], em.inputs['Color'])
            gt = nt.nodes.new('ShaderNodeMath')
            gt.operation = 'GREATER_THAN'
            gt.inputs[1].default_value = 0.5
            nt.links.new(t.outputs['Alpha'], gt.inputs[0])
            nt.links.new(gt.outputs[0], mix.inputs['Fac'])
            mats[key] = (m, w, h)
        else:
            em.inputs['Color'].default_value = (0.3, 0.3, 0.3, 1)
            mix.inputs['Fac'].default_value = 1.0
            mats[key] = (m, 1, 1)
        nt.links.new(tr.outputs[0], mix.inputs[1])
        nt.links.new(em.outputs[0], mix.inputs[2])
        nt.links.new(mix.outputs[0], out.inputs['Surface'])
    vs, fs, fm, fuv = [], [], [], []
    keys = list(mats)
    kidx = {k: i for i, k in enumerate(keys)}
    for t, mt, uv in zip(tris, meta, uvs):
        k = int(mt[0])
        b = len(vs)
        vs += [S.b(tuple(v)) for v in t]
        fs.append((b, b + 1, b + 2))
        fm.append(kidx[k])
        _, w, h = mats[k]
        fuv.append([(q[0] / w, 1 - q[1] / h) for q in uv])
    me = bpy.data.meshes.new('n64')
    me.from_pydata(vs, [], fs)
    for k in keys:
        me.materials.append(mats[k][0])
    for poly, mi in zip(me.polygons, fm):
        poly.material_index = mi
    ul = me.uv_layers.new(name='UVMap')
    for poly, uv in zip(me.polygons, fuv):
        for li, q in zip(poly.loop_indices, uv):
            ul.data[li].uv = q
    ob = bpy.data.objects.new('n64', me)
    bpy.context.scene.collection.objects.link(ob)
    sc = bpy.context.scene
    sc.world = bpy.data.worlds.new('n64sky')
    sc.world.color = (0.02, 0.02, 0.05)
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = THREADS
    sc.cycles.samples = 8
    sc.cycles.max_bounces = 0
    sc.view_settings.view_transform = 'Standard'
    w, h = map(int, opt('--res', '960x540').split('x'))
    sc.render.resolution_x, sc.render.resolution_y = w, h
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'n64_ref.blend'))
    shoot_all('n64')


def shoot_all(prefix):
    sc = bpy.context.scene
    only = opt('--only', '')
    for name, (eye, d, fov) in review_cameras().items():
        if only and not any(o in name for o in only.split(',')):
            continue
        cd = bpy.data.cameras.new(name)
        cd.sensor_fit = 'VERTICAL'
        cd.angle_y = math.radians(fov)
        cd.clip_start = 0.3
        cd.clip_end = 4000
        ob = bpy.data.objects.new(name, cd)
        sc.collection.objects.link(ob)
        ob.location = eye
        ob.rotation_euler = Vector(d).to_track_quat('-Z', 'Y').to_euler()
        sc.camera = ob
        sc.render.filepath = os.path.join(OUT, f'{prefix}_{name}.png')
        bpy.ops.render.render(write_still=True)
        print('wrote', sc.render.filepath)


def still():
    bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
    sc = bpy.context.scene
    cycles(int(opt('--samples', '64')))
    w, h = map(int, opt('--res', '1600x900').split('x'))
    sc.render.resolution_x, sc.render.resolution_y = w, h
    shoot_all('lit')


def clay():
    """the rebuilt geometry as grey clay (Workbench: one grey, cavity, soft studio light; the signs and lit windows grey too)"""
    bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
    sc = bpy.context.scene
    sc.render.engine = 'BLENDER_WORKBENCH'
    sh = sc.display.shading
    sh.light = 'STUDIO'
    sh.color_type = 'SINGLE'
    sh.single_color = (0.62, 0.62, 0.6)
    sh.show_cavity = True
    sh.cavity_type = 'BOTH'
    sh.show_shadows = True
    sh.shadow_intensity = 0.5
    sc.display.light_direction = (0.35, -0.45, 0.82)
    sc.view_settings.view_transform = 'Standard'
    sc.world.color = (0.1, 0.11, 0.13)
    w, h = map(int, opt('--res', '1600x900').split('x'))
    sc.render.resolution_x, sc.render.resolution_y = w, h
    shoot_all('clay')


if STAGE == 'scene':
    scene()
elif STAGE == 'still':
    still()
elif STAGE == 'n64ref':
    n64ref()
elif STAGE == 'voidcheck':
    voidcheck()
elif STAGE == 'clay':
    clay()
elif STAGE == 'import':
    pass   # (imported as a library: tools/rebuild/oneframe.py)
else:
    import build_bake  # noqa: E402  (bake / export: tools/rebuild/build_bake.py)
    build_bake.run(STAGE, OUT, BLEND, THREADS, L, S, opt)
