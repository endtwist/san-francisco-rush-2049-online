"""tools/rebuild/oneframe_export.py -- the one-frame scene (oneframe.py's remaster.blend, v2b) cut back into the game's pieces and
written as a render2 scene (render2/src/r2_assets.c), as oneframe_reslice.md describes.

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/oneframe_export.py -- REMASTER.blend OUT_DIR
          [--grass-cards N] [--exposure-ev EV]

OUT_DIR (Rush2049-Mac/Resources/render2/track4: render2/web/stage.sh stages it as the game's scene/track4):
  track4_stretch.gltf, .bin, textures/   the scene: glTF 2.0 in render2's world (metres, y up, about the stretch's origin:
                                         x = -(gx - ox) * ft, y = (gy - oy) * ft, z = (gz - oz) * ft; Blender's own glTF exporter,
                                         its 'SPEC' light units, as tools/rebuild/export_v2.py)
  render2.json                           the manifest: the model, the sky (sky.r2hdr: the scene's night gradient), the moon, the look
  sky.r2hdr                              'R2HF', width, height, 0, RGBA half floats, row 0 the top

The re-slicing (oneframe_reslice.md):
  1. grouped by segment: the scene's root nodes are seg_<n> (n: the collision resource's segment), each holding the objects whose
     n64_seg is n; every node keeps its tags (n64_tex, n64_piece, n64_seg, replaces, replaces_all) in its extras
  2. same-face objects (road, pavement, grass bank, walls, fence, board, facades) export as they are, one primitive per material
  3. grown objects that are one mesh across segments (the cable car tracks, the kerb, the fence's posts and rails, the grass cards)
     are cut: each triangle goes to the segment nearest its centroid; trees and lamps go whole with the segment of their foot
  4. lights: KHR_lights_punctual on their nodes under their segment, and each seg_<n> node's extras.lights lists them; the area
     lights become spots of the same power and aim (export_v2.py); the facades' lights (their warm spill and cool wash, light-linked to
     the facades in Cycles, which glTF cannot say: in render2 they would light the cars passing too) are left out, their lit windows
     carry them; the street lamps' floods, their sleeves and the board's light at LAMP_SCALE, SLEEVE_SCALE, BOARD_SCALE of
     their Cycles power (at full power they wash out the cars passing them in render2)
  5. materials: the new PBR sets in place of the original's textures. World-projected sets (Cycles' box projection on object
     coordinates) get real uvs of the same projection and scale; procedural ones are made textures or constants: the chain link's
     wire (its alpha), the lit rooms' glow (its mean), the wet road's puddle roughness (its mean). The road's paint is a decal layer
     over the asphalt (the same triangles at the same height, alpha cut out: render2 draws cut_* depth biased). The grass blades (Geometry Nodes tufts, millions of them)
     become crossed cards at a real-time budget, densest near the frame's eye
  6. contact (tools/rebuild/contact_fit.py, on the written glTF): the drivable surfaces laid on the game's collision polys, overlapping
     road pieces cut to one surface, the rails and slot drawn as decals, so the cars' tyres meet the road drawn
"""
import json
import math
import os
import random
import struct
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import common as C  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:]
BLEND, OUT = argv[0], argv[1]


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


GRASS_CARDS = int(opt('--grass-cards', '60000'))
LAMP_SCALE = float(opt('--lamp-scale', '1.0'))
# the lamps' amber sleeves and the board's light: scales of their Cycles power (1: as v2b; the cars' wash at fields 1380-1410 came from
# render2's own lights on the game's draws, track_lights, not from these)
SLEEVE_SCALE = float(opt('--sleeve-scale', '1.0'))
# the facades' lights (their warm spill from the street and soft wash: light-linked to the facades in Cycles, here lighting what stands near
# them too): kept, the facades read as in v2b
# --bake: v2b's lighting baked into a lightmap (oneframe_bake.py): the facades' lights are in it (and out of the export), no spills
BAKE = '--bake' in argv
BAKE_SIZE = int(opt('--bake-size', '4096'))
BAKE_SAMPLES = int(opt('--bake-samples', '512'))
LIGHTMAP = []
FACADE_LIGHTS = '--no-facade-lights' not in argv and not BAKE
SPILL_SCALE = float(opt('--spill-scale', '0'))   # the facades' warm spill from the street (render2 has no bounce light: the walls' fill)
WASH_SCALE = float(opt('--wash-scale', '0'))     # their wash: the street's light over the whole wall (facade_spills; 0: none)
WASH_RANGE = float(opt('--wash-range', '30.0'))
WASH_OUT = float(opt('--wash-out', '14.0'))         # metres out from the wall, on its street side
SPILL_RANGE = float(opt('--spill-range', '12.0'))  # the spills' reach (render2 otherwise derives it from the power: 100 m and more)
SPILL_OUT = float(opt('--spill-out', '0.8'))     # metres out from the wall's foot
SPILL_STEP = float(opt('--spill-step', '10.0'))   # metres between the facades' spills along a facade's foot
# the night sky: the original's (its dark navy teal overhead, near-black teal low: sampled off the game's own frames, sRGB 0..255)
SKY_TOP = [float(x) for x in opt('--sky-top', '8,28,64').split(',')]
SKY_LOW = [float(x) for x in opt('--sky-low', '14,30,40').split(',')]
BOARD_SCALE = float(opt('--board-scale', '2.5'))
BOARD_TILT = float(opt('--board-tilt', '35'))   # degrees below level the board's light aims
BOARD_STEP = float(opt('--board-step', '6'))    # metres between the board's spots
TEXDIR = os.path.join(OUT, 'textures')
os.makedirs(TEXDIR, exist_ok=True)
GEN = os.path.join(OUT, 'textures', 'generated')
os.makedirs(GEN, exist_ok=True)


def lin2srgb(c):
    c = np.clip(np.asarray(c, np.float64), 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055)


def new_image(name, rgba, colour=True):
    """an image from an (h, w, 4) array (row 0 the top), saved as PNG under textures/generated"""
    h, w = rgba.shape[:2]
    im = bpy.data.images.new(name, w, h, alpha=True)
    im.pixels.foreach_set(np.ascontiguousarray(rgba[::-1]).astype(np.float32).ravel())
    im.filepath_raw = os.path.join(GEN, name + '.png')
    im.file_format = 'PNG'
    if not colour:
        im.colorspace_settings.name = 'Non-Color'
    im.save()
    return im


# ---------------------------------------------------------------- reading the scene's materials
def bsdf_of(m):
    return next((n for n in m.node_tree.nodes if n.type == 'BSDF_PRINCIPLED'), None) if m and m.node_tree else None


def src_node(sock_):
    return sock_.links[0].from_node if sock_.is_linked else None


def tex_mode(t):
    """how an image node is placed: ('box', scale xyz) on object coordinates, ('chevron',) the board's uv swizzle, ('uv',)"""
    v = t.inputs['Vector']
    n = src_node(v)
    if n is None or n.type == 'UVMAP':
        return ('uv',)
    if n.type == 'MAPPING':
        return ('box', tuple(n.inputs['Scale'].default_value))
    if n.type == 'COMBXYZ':
        return ('chevron',)
    return ('uv',)


def read_material(m):
    """a material's export spec: base (image, mode, tint or colour), normal, roughness (image + factor or constant), metallic,
    alpha (None, 'tex': the base image's alpha, 'opacity': a separate image, 'wire': the chain link's procedural wire), emission"""
    b = bsdf_of(m)
    sp = {'name': m.name, 'base_img': None, 'mode': ('uv',), 'tint': (1, 1, 1), 'colour': (0.5, 0.5, 0.5), 'normal_img': None,
          'rough_img': None, 'rough': 0.5, 'metal': 0.0, 'alpha': None, 'opacity_img': None, 'emit_img': None,
          'emit': (0, 0, 0), 'emit_strength': 0.0}
    if b is None:
        return sp
    sp['metal'] = b.inputs['Metallic'].default_value
    sp['rough'] = b.inputs['Roughness'].default_value
    c = b.inputs['Base Color']
    n = src_node(c)
    if n is None:
        sp['colour'] = tuple(c.default_value[:3])
    else:
        if n.type == 'MIX' and n.blend_type == 'MULTIPLY':
            a_ = next(x for x in n.inputs if x.name == 'A' and x.type == 'RGBA')
            b_ = next(x for x in n.inputs if x.name == 'B' and x.type == 'RGBA')
            sp['tint'] = tuple(b_.default_value[:3]) if not b_.is_linked else (1, 1, 1)
            n = src_node(a_)
        elif n.type == 'MIX':   # the road: asphalt (multiplied) under the paint (over): the asphalt
            a_ = next(x for x in n.inputs if x.name == 'A' and x.type == 'RGBA')
            n2 = src_node(a_)
            if n2 is not None and n2.type == 'MIX':
                b_ = next(x for x in n2.inputs if x.name == 'B' and x.type == 'RGBA')
                sp['tint'] = tuple(b_.default_value[:3])
                n = src_node(next(x for x in n2.inputs if x.name == 'A' and x.type == 'RGBA'))
        if n is not None and n.type == 'TEX_IMAGE' and n.image:
            sp['base_img'] = n.image
            sp['mode'] = tex_mode(n)
        elif n is not None and n.type == 'VALTORGB':   # (a ramp: its middle colour)
            els = n.color_ramp.elements
            sp['colour'] = tuple(sum(e.color[k] for e in els) / len(els) for k in range(3))
    nn = src_node(b.inputs['Normal'])
    if nn is not None and nn.type == 'NORMAL_MAP':
        t = src_node(nn.inputs['Color'])
        if t is not None and t.type == 'TEX_IMAGE':
            sp['normal_img'] = t.image
    r = src_node(b.inputs['Roughness'])
    if r is not None and r.type == 'MATH' and r.operation == 'MULTIPLY':
        t = src_node(r.inputs[0])
        if t is not None and t.type == 'TEX_IMAGE':
            sp['rough_img'] = t.image
            sp['rough'] = r.inputs[1].default_value
    elif r is not None and r.type == 'MAP_RANGE':
        sp['rough'] = (r.inputs['To Min'].default_value + r.inputs['To Max'].default_value) / 2
    al = b.inputs['Alpha']
    a = src_node(al)
    if a is not None:
        if a.type == 'TEX_IMAGE':
            out = al.links[0].from_socket.name
            if out == 'Alpha' and a.image == sp['base_img']:
                sp['alpha'] = 'tex'
            else:
                sp['alpha'] = 'opacity'
                sp['opacity_img'] = a.image
                sp['opacity_channel'] = out
        else:
            sp['alpha'] = 'wire'
    e = src_node(b.inputs['Emission Color'])
    if e is not None and e.type == 'TEX_IMAGE':
        sp['emit_img'] = e.image
        sp['emit_mode'] = tex_mode(e)
    else:
        sp['emit'] = tuple(b.inputs['Emission Color'].default_value[:3])
    s = b.inputs['Emission Strength']
    sn = src_node(s)
    sp['emit_strength'] = (sn.inputs['To Min'].default_value + sn.inputs['To Max'].default_value) / 2 if sn is not None and sn.type == 'MAP_RANGE' else s.default_value
    return sp


# ---------------------------------------------------------------- uvs for the exporter
def box_uv(co, normal, scale):
    """Cycles' box projection (blend aside) of an object-space point: the axis the normal faces most, the other two axes"""
    ax = max(range(3), key=lambda k: abs(normal[k]))
    p = (co[0] * scale[0], co[1] * scale[1], co[2] * scale[2])
    if ax == 0:
        return (p[1] if normal[0] > 0 else -p[1], p[2])
    if ax == 1:
        return (-p[0] if normal[1] > 0 else p[0], p[2])
    return (p[0], p[1] if normal[2] > 0 else -p[1])


def make_uvx(ob, specs):
    """one uv layer 'UVX' on the mesh: per face its material's placement (box projection, the board's swizzle, or the mesh's uv)"""
    me = ob.data
    src = me.uv_layers.get('UVMap') or (me.uv_layers[0] if me.uv_layers else None)
    ux = me.uv_layers.get('UVX') or me.uv_layers.new(name='UVX')
    for p in me.polygons:
        m = ob.material_slots[p.material_index].material if p.material_index < len(ob.material_slots) else None
        sp = specs.get(m.name) if m else None
        mode = sp['mode'] if sp else ('uv',)
        if sp and sp['base_img'] is None and sp.get('emit_img') is not None:
            mode = sp['emit_mode']
        for li in p.loop_indices:
            if mode[0] == 'box':
                ux.data[li].uv = box_uv(me.vertices[me.loops[li].vertex_index].co, p.normal, mode[1])
            elif mode[0] == 'chevron' and src is not None:
                u, v = src.data[li].uv
                ux.data[li].uv = (v * 128 / 40.0, u * 0.5)
            elif src is not None:
                ux.data[li].uv = src.data[li].uv
            else:
                ux.data[li].uv = (0, 0)
    me.uv_layers.active = ux
    # UVX the only set: render2 samples every texture on TEXCOORD_0 (TEXCOORD_1 is its lightmap's), whatever texCoord says
    for l in [l for l in me.uv_layers if l.name != 'UVX']:
        me.uv_layers.remove(l)


# ---------------------------------------------------------------- the exporter's materials
def rgba_with_alpha(img, opa, channel):
    """the base image with a separate opacity image as its alpha (the tree packs): a new PNG"""
    key = 'rgba_' + os.path.splitext(img.name)[0] + '__' + os.path.splitext(opa.name)[0]
    if key in bpy.data.images:
        return bpy.data.images[key]
    w, h = img.size
    a = np.empty(w * h * 4, np.float32)
    img.pixels.foreach_get(a)
    a = a.reshape(h, w, 4)[::-1].copy()
    ow, oh = opa.size
    o = np.empty(ow * oh * 4, np.float32)
    opa.pixels.foreach_get(o)
    o = o.reshape(oh, ow, 4)[::-1]
    if (ow, oh) != (w, h):
        ys = (np.arange(h) * oh // h)
        xs = (np.arange(w) * ow // w)
        o = o[ys][:, xs]
    a[..., 3] = o[..., 3] if channel == 'Alpha' else o[..., 0]
    return new_image(key, a)


def wire_image():
    """the chain link's wire: 8 x FENCE_FINE diamonds across a uv unit, 16 x FENCE_FINE up it; alpha where the wire is"""
    if 'of_chainlink_wire' in bpy.data.images:
        return bpy.data.images['of_chainlink_wire']
    W, H = 512, 1024
    yy, xx = (np.mgrid[0:H, 0:W] + 0.5)
    u, v = xx / W, 1 - yy / H
    x, y = u * 8 * FENCE_FINE, v * 16 * FENCE_FINE   # (the original's 8 across a half bay drew diamonds a hand wide: a real fence's are finer)
    wire = np.zeros((H, W))
    for s in (x + y, x - y):
        d = np.abs((s % 1.0) - 0.5)
        wire = np.maximum(wire, np.clip((d - 0.445) / (0.462 - 0.445), 0, 1))
    a = np.zeros((H, W, 4))
    a[..., :3] = lin2srgb(0.42)
    a[..., 3] = wire
    return new_image('of_chainlink_wire', a)


def grass_card_image():
    """a tuft of grass blades for the cards: 40 tapered, bent blades from the foot, green to straw, darker at the root"""
    if 'of_grass_card' in bpy.data.images:
        return bpy.data.images['of_grass_card']
    W = H = 256
    r = np.random.default_rng(5)
    a = np.zeros((H, W, 4))
    yy, xx = np.mgrid[0:H, 0:W] + 0.5
    for k in range(40):
        x0 = W * r.uniform(0.25, 0.75)
        lean = r.uniform(-0.45, 0.45)
        L = H * r.uniform(0.55, 0.98)
        w0 = r.uniform(2.0, 4.5)
        u_ = r.uniform(0, 1)
        col = np.array([0.1, 0.22, 0.05]) * (1 - u_) + np.array([0.3, 0.36, 0.12]) * u_
        t = (H - yy) / L
        inside = (t >= 0) & (t <= 1)
        cx = x0 + lean * L * t ** 2
        half = w0 * (1 - t) + 0.3
        m = inside & (np.abs(xx - cx) < half)
        shade = (0.5 + 0.5 * np.clip(t, 0, 1))[..., None]
        a[m, :3] = lin2srgb(col * shade[m])
        a[m, 3] = 1.0
    return new_image('of_grass_card', a)


def export_material(sp):
    """a plain node tree the glTF exporter reads: images on the 'UVX' uv, factors patched in the JSON afterwards"""
    m = bpy.data.materials.new('x_' + sp['name'])
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    uv = nt.nodes.new('ShaderNodeUVMap')
    uv.uv_map = 'UVX'

    def tex(img, colour=True):
        t = nt.nodes.new('ShaderNodeTexImage')
        t.image = img
        if not colour:
            img.colorspace_settings.name = 'Non-Color'
        nt.links.new(uv.outputs['UV'], t.inputs['Vector'])
        return t
    base = sp['base_img']
    if sp['alpha'] == 'opacity' and base is not None and sp.get('opacity_img') is not None:
        base = rgba_with_alpha(base, sp['opacity_img'], sp.get('opacity_channel', 'Color'))
    if sp['alpha'] == 'wire':
        base = wire_image()
    if base is not None:
        t = tex(base)
        nt.links.new(t.outputs['Color'], b.inputs['Base Color'])
        if sp['alpha']:
            nt.links.new(t.outputs['Alpha'], b.inputs['Alpha'])
    else:
        b.inputs['Base Color'].default_value = (*sp['colour'], 1)
    if sp['normal_img'] is not None:
        t = tex(sp['normal_img'], False)
        nm = nt.nodes.new('ShaderNodeNormalMap')
        nt.links.new(t.outputs['Color'], nm.inputs['Color'])
        nt.links.new(nm.outputs['Normal'], b.inputs['Normal'])
    if sp['rough_img'] is not None:
        t = tex(sp['rough_img'], False)
        sc = nt.nodes.new('ShaderNodeSeparateColor')
        nt.links.new(t.outputs['Color'], sc.inputs['Color'])
        nt.links.new(sc.outputs['Green'], b.inputs['Roughness'])
    b.inputs['Metallic'].default_value = sp['metal']
    if sp['emit_img'] is not None:
        t = tex(sp['emit_img'])
        nt.links.new(t.outputs['Color'], b.inputs['Emission Color'])
        b.inputs['Emission Strength'].default_value = sp['emit_strength']
    elif sp['emit_strength'] > 0 and sum(sp['emit']) > 0:
        b.inputs['Emission Color'].default_value = (*sp['emit'], 1)
        b.inputs['Emission Strength'].default_value = sp['emit_strength']
    m['x_spec'] = json.dumps({'tint': list(sp['tint']) if base is not None else None, 'rough': sp['rough'] if sp['rough_img'] is not None else None,
                              'rough_const': sp['rough'], 'metal': sp['metal'], 'mask': bool(sp['alpha'])})
    return m


# ---------------------------------------------------------------- the game's keep-out (tools/parity/keepout.py, through a Python with
# numpy and scipy: Blender's has no scipy)
PY = os.environ.get('REBUILD_PYTHON', 'python3')
S_ = C.Space(C.load_layout())


def ground_y(points_blender):
    """the game's collision ground's height (Blender z, metres; nan where none) under Blender points (tools/rebuild/keepout_flags.py)"""
    import subprocess
    pts = np.array([S_.game(tuple(p)) for p in points_blender], np.float64).reshape(-1, 3)
    if not len(pts):
        return np.zeros(0)
    src, dst = os.path.join(GEN, '_gy_in.npy'), os.path.join(GEN, '_gy_out.npy')
    np.save(src, pts)
    r = subprocess.run([PY, '-I', os.path.join(HERE, 'keepout_flags.py'), src, dst, '--ground-y'], capture_output=True, text=True)
    print(r.stdout.strip() or r.stderr[-500:])
    y = np.load(dst)
    os.remove(src); os.remove(dst)
    return (y - S_.o[1]) * C.FT


GROUND_MATS = ('of_pavement', 'of_sidewalk', 'of_plaza', 'of_grass', 'of_far', 'of_kerb')


def raise_ground(col):
    """the pavements, verges, kerbs and grass onto the game's collision surface: the original drew them up to 15 cm under what its
    wheels stand on (the parity judge's surface check; the cars' tyres sank into them). Each vertex to the collision height under it
    where the game has ground within 0.45 m; where it has none (off the drivable area), as it was"""
    obs = [o for o in col.objects if o.type == 'MESH' and o.data.materials and o.data.materials[0]
           and o.data.materials[0].name.startswith(GROUND_MATS) and not o.data.materials[0].name.startswith('of_grass_cards')]
    vs, owner = [], []
    for o in obs:
        if o.data.users > 1:
            o.data = o.data.copy()
        mw = o.matrix_world
        for v in o.data.vertices:
            vs.append(mw @ v.co)
            owner.append(o)
    gz = ground_y(vs)
    moved, k = 0, 0
    for o in obs:
        inv = o.matrix_world.inverted()
        for v in o.data.vertices:
            p, z = vs[k], gz[k]
            k += 1
            if np.isfinite(z) and -0.1 < z - p.z < 0.45:
                v.co = inv @ Vector((p.x, p.y, float(z)))
                moved += 1
        o.data.update()
    print('GROUND raised', moved, 'of', len(vs), 'vertices on', len(obs), 'objects')


def keepout(points_blender, ground=False, wheels=False):
    """(car, eye) flags for Blender points: the game's cars' volume, its chase camera's eye (tools/rebuild/keepout_flags.py)"""
    import subprocess
    pts = np.array([S_.game(tuple(p)) for p in points_blender], np.float64).reshape(-1, 3)
    if not len(pts):
        return np.zeros((0, 2), bool)
    src, dst = os.path.join(GEN, '_ko_in.npy'), os.path.join(GEN, '_ko_out.npy')
    np.save(src, pts)
    r = subprocess.run([PY, '-I', os.path.join(HERE, 'keepout_flags.py'), src, dst] + (['--ground'] if ground else []) + (['--wheels'] if wheels else []), capture_output=True, text=True)
    print(r.stdout.strip() or r.stderr[-500:])
    out = np.load(dst)
    os.remove(src); os.remove(dst)
    return out


# ---------------------------------------------------------------- the scene, made exportable
def segments():
    sys.path.insert(0, os.path.join(C.ROOT, 'tools', 'xtrack'))
    import n64road
    segs = n64road.parse(open(os.path.join(C.ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res', '142_road_TRACK4.bin'), 'rb').read())['segs']
    return np.asarray(segs, np.float64)


def grass_cards(col, eye):
    """the Geometry Nodes tufts as crossed cards: every tuft instance is a candidate, kept with a chance that falls with its
    distance from the frame's eye so that about GRASS_CARDS stay (all of them within ~10 m)"""
    dg = bpy.context.evaluated_depsgraph_get()
    pts = []
    for inst in dg.object_instances:
        if inst.is_instance and inst.parent and inst.parent.original.modifiers.get('grass'):   # (a Geometry Nodes instance names its owner)
            mw = inst.matrix_world.copy()
            pts.append((mw, inst.parent.original))
    if not pts:
        return []
    d = np.array([(mw.translation - eye).length for mw, _ in pts])
    w = 1.0 / np.maximum(d, 10.0) ** 2
    keep_p = np.minimum(1.0, w * GRASS_CARDS / w.sum())
    rnd = np.random.default_rng(7).random(len(pts))
    mat = None
    by_parent = {}
    for (mw, parent), k_, r_ in zip(pts, keep_p, rnd):
        if r_ < k_:
            by_parent.setdefault(parent.name, []).append(mw)
    # where a card stands on ground a car can reach (the game's own ground query finds a drivable poly under it: the drive runs up
    # the bank), it is cut to lawn height: the cars' volume begins 0.15 m over the ground, nothing of the grass in a car's way
    allm = [mw for mws in by_parent.values() for mw in mws]
    flags = keepout([mw.translation for mw in allm], ground=True) | keepout([mw.translation for mw in allm], wheels=True)
    on_course = {id(mw): bool(f[0]) for mw, f in zip(allm, flags)}
    obs = []
    for pname, mws in by_parent.items():
        parent = bpy.data.objects[pname]
        vs, fs, uvs = [], [], []
        for mw in mws:
            loc, rot, scl = mw.decompose()
            h = 0.36 * scl.z if not on_course[id(mw)] else min(0.13, 0.36 * scl.z)
            hw = 0.17 * max(scl.x, 0.3)
            ang = rot.to_euler().z
            for a in (ang, ang + math.pi / 2):
                ex = Vector((math.cos(a), math.sin(a), 0)) * hw
                k = len(vs)
                vs += [loc - ex, loc + ex, loc + ex + Vector((0, 0, h)), loc - ex + Vector((0, 0, h))]
                fs.append((k, k + 1, k + 2, k + 3))
                uvs += [(0, 0), (1, 0), (1, 1), (0, 1)]
        me = bpy.data.meshes.new('of_grasscards_' + pname)
        me.from_pydata([tuple(v) for v in vs], [], fs)
        ul = me.uv_layers.new(name='UVMap')
        for li, l in enumerate(me.loops):
            ul.data[li].uv = uvs[l.vertex_index]
        if mat is None:
            mat = bpy.data.materials.new('of_grass_cards')
            mat.use_nodes = True
            bb = mat.node_tree.nodes['Principled BSDF']
            t = mat.node_tree.nodes.new('ShaderNodeTexImage')
            t.image = grass_card_image()
            mat.node_tree.links.new(t.outputs['Color'], bb.inputs['Base Color'])
            mat.node_tree.links.new(t.outputs['Alpha'], bb.inputs['Alpha'])
            bb.inputs['Roughness'].default_value = 0.55
        me.materials.append(mat)
        ob = bpy.data.objects.new(me.name, me)
        for k in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces'):
            if k in parent:
                ob[k] = parent[k]
        col.objects.link(ob)
        obs.append(ob)
    print('GRASS cards', sum(len(m) for m in by_parent.values()) * 2, 'of', len(pts), 'tufts;', sum(on_course.values()), 'on the course cut to 0.13 m')
    return obs


def cut_by_segment(ob, segs, col):
    """a grown mesh across segments cut: each face to the segment nearest its centroid (game x, z); one object per segment"""
    S = C.Space(C.load_layout())
    me = ob.data
    seg_of = []
    for p in me.polygons:
        g = S.game(tuple(ob.matrix_world @ p.center))
        seg_of.append(int(np.argmin(np.hypot(segs[:, 0] - g[0], segs[:, 2] - g[2]))))
    ids = sorted(set(seg_of))
    if len(ids) < 2:
        if ids:
            ob['n64_seg'] = ids[0]
        return [ob]
    out = []
    for sid in ids:
        m2 = me.copy()
        bm = bmesh.new()
        bm.from_mesh(m2)
        bm.faces.ensure_lookup_table()
        bmesh.ops.delete(bm, geom=[f for f in bm.faces if seg_of[f.index] != sid], context='FACES')
        bm.to_mesh(m2)
        bm.free()
        o2 = bpy.data.objects.new(f'{ob.name}_s{sid}', m2)
        o2.matrix_world = ob.matrix_world
        for k in ob.keys():
            o2[k] = ob[k]
        o2['n64_seg'] = sid
        for mod in ob.modifiers:
            if mod.type == 'BEVEL':
                nm = o2.modifiers.new(mod.name, 'BEVEL')
                nm.width, nm.segments = mod.width, mod.segments
        col.objects.link(o2)
        out.append(o2)
    bpy.data.objects.remove(ob, do_unlink=True)
    return out


def road_decals(ob, paint_mat, col):
    """the road's paint as a decal: the road's own triangles (no lift: render2 draws a cut_* material depth biased toward the eye), the
    paint on the original's uv, cut out"""
    me = ob.data.copy()
    me.name = 'of_paint_' + ob.name[3:]
    me.materials.clear()
    me.materials.append(paint_mat)
    o2 = bpy.data.objects.new(me.name, me)
    o2.matrix_world = ob.matrix_world
    for k in ob.keys():
        o2[k] = ob[k]
    col.objects.link(o2)
    return o2


def area_to_spot(o):
    """an area light as a spot of the same power and aim (export_v2.py)"""
    sp = bpy.data.lights.new(o.name + '_spot', 'SPOT')
    sp.energy, sp.color = o.data.energy, o.data.color
    sp.spot_size = math.radians(150)
    sp.spot_blend = 0.8
    o.data = sp


def facade_spills(col, segs):
    """the facades' warm spill from the street, made again for render2: Blender's (oneframe.py facade_lights) faced the f1429 camera,
    so a facade seen from further down the street (field 1600) was lit from behind or not at all. Here each facade is lit from its
    street side (the side nearer the game's road: the stretch's stations), a spot every SPILL_STEP m along its foot aimed up the wall"""
    keys, tmpl = [], None
    for o in list(col.objects):
        if o.type == 'LIGHT' and o.name.startswith('of_facade_wash'):   # (Blender's faced the f1429 camera: made again below)
            bpy.data.objects.remove(o, do_unlink=True)
            continue
        if o.type == 'LIGHT' and o.name.startswith('of_facade_spill'):
            k = o.get('replaces')
            if k and k not in keys:
                keys.append(k)
            if tmpl is None:
                tmpl = {t: o[t] for t in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces') if t in o}
                energy, colour = o.data.energy, tuple(o.data.color)
            bpy.data.objects.remove(o, do_unlink=True)
    if tmpl is None:
        return
    # every rebuilt facade (Blender lit only those in the f1429 frame)
    for o in col.objects:
        k = o.get('replaces')
        if o.type == 'MESH' and k and k not in keys and any(s.material and s.material.name.startswith('of_fac_') for s in o.material_slots):
            keys.append(k)
    up = Vector((0, 0, 1))
    # the road: the stretch's stations (their centre and edges, game feet); a point's distance to it, and the street's height beside it
    st = C.load_layout()['stations']
    edges = np.array([s_[k] for s_ in st for k in ('left', 'centre', 'right')], np.float64)
    road = lambda p: float(np.hypot(edges[:, 0] - p[0], edges[:, 2] - p[2]).min())
    street_z = lambda p: S_.b(tuple(edges[int(np.argmin(np.hypot(edges[:, 0] - p[0], edges[:, 2] - p[2])))]))[2]
    n = 0
    for key in keys:
        src = bpy.data.objects.get(key)
        if src is None or src.type != 'MESH' or not src.data.polygons:
            continue
        mw = src.matrix_world
        vs = [mw @ v.co for v in src.data.vertices]
        big = max(src.data.polygons, key=lambda p_: p_.area)
        nrm = (mw.to_3x3() @ big.normal)
        nrm.z = 0
        if nrm.length < 1e-6:
            continue
        nrm.normalize()
        c = sum(vs, Vector()) / len(vs)
        z0, z1 = min(v.z for v in vs), max(v.z for v in vs)
        foot = Vector((c.x, c.y, z0))
        if road(S_.game(tuple(foot + nrm * 4.0))) > road(S_.game(tuple(foot - nrm * 4.0))):
            nrm = -nrm
        right = up.cross(nrm).normalized()
        xs = [(v - c).dot(right) for v in vs]
        w = max(xs) - min(xs)
        if w < 2 or z1 - z0 < 2:
            continue
        m = max(1, int(round(w / SPILL_STEP)))
        for i in range(m):
            x = min(xs) + w * (i + 0.5) / m
            ld = bpy.data.lights.new(f'of_facade_spill_{n:03d}', 'SPOT')
            ld.energy = energy * (w / m) / 8.0   # (Blender's: one every 8 m)
            ld.color = colour
            ld.spot_size = math.radians(130)
            ld.spot_blend = 0.9
            lo = bpy.data.objects.new(ld.name, ld)
            base = c + right * x
            # its foot: the street's height there (the piece's lowest corner is metres under the pavement at a hill's top end)
            zf = max(z0, street_z(S_.game(tuple(base))))
            lo.location = Vector((base.x, base.y, zf + 0.3)) + nrm * SPILL_OUT   # (close to the wall: 2.5 m out it sat where the cars drive and lit the fence's foot cream-white beside them)
            lo.rotation_euler = (-nrm * 0.55 + up * 0.85).normalized().to_track_quat('-Z', 'Y').to_euler()
            for t, v in tmpl.items():
                lo[t] = src.get(t, v) if t != 'replaces' else key
            col.objects.link(lo)
            n += 1
        # the wash: the street's light over the whole wall (render2 has no bounce: without it a wall above the spills is black), a
        # wide spot from across the street at the wall's middle height, warm-neutral
        if WASH_SCALE > 0:
            zm = (max(z0, street_z(S_.game(tuple(c)))) + z1) / 2
            ld = bpy.data.lights.new(f'of_facade_wash_{n:03d}', 'SPOT')
            ld.energy = 40.0 * w * (z1 - z0) * WASH_SCALE * (WASH_OUT / 7.0) ** 2   # (the same light on the wall from further out)
            ld.color = (1.0, 0.93, 0.85)
            ld.spot_size = math.radians(140)
            ld.spot_blend = 1.0
            lo = bpy.data.objects.new(ld.name, ld)
            lo.location = Vector((c.x, c.y, zm)) + nrm * WASH_OUT
            lo.rotation_euler = (-nrm).to_track_quat('-Z', 'Y').to_euler()
            for t, v in tmpl.items():
                lo[t] = src.get(t, v) if t != 'replaces' else key
            col.objects.link(lo)
            n += 1
    print('SPILLS', n, 'over', len(keys), 'facades')


def board_lights(col):
    """the chevron board's light, made again as a row of spots along the board (one every BOARD_STEP m, its power shared), BOARD_TILT
    below level onto the lawn and the road in front of it: Blender's one area light at the board's middle, as one spot, lit a patch of
    road by the board's end and left the lawn under its other end black"""
    boards = {o.get('replaces'): o for o in col.objects if o.type == 'MESH' and any(s_.material and s_.material.name == 'of_chevron' for s_ in o.material_slots)}
    n = 0
    for o in [o for o in col.objects if o.type == 'LIGHT' and o.name.startswith('of_chevron_light')]:
        ob = boards.get(o.get('replaces'))
        d = o.matrix_world.to_3x3() @ Vector((0, 0, -1))
        h = Vector((d.x, d.y, 0))
        if ob is None or h.length < 1e-3:
            continue
        h.normalize()
        vs = [ob.matrix_world @ v.co for v in ob.data.vertices]
        right = Vector((0, 0, 1)).cross(h).normalized()
        c = sum(vs, Vector()) / len(vs)
        xs = [(v - c).dot(right) for v in vs]
        z0, z1 = min(v.z for v in vs), max(v.z for v in vs)
        w = max(xs) - min(xs)
        m = max(1, int(round(w / BOARD_STEP)))
        t = math.radians(BOARD_TILT)
        nd = (h * math.cos(t) + Vector((0, 0, -math.sin(t)))).normalized()
        energy, colour, size = o.data.energy, tuple(o.data.color), o.data.spot_size if o.data.type == 'SPOT' else math.radians(150)
        tags = {k: o[k] for k in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces') if k in o}
        for i in range(m):
            x = min(xs) + w * (i + 0.5) / m
            ld = bpy.data.lights.new(f'of_chevron_light_{n:02d}', 'SPOT')
            ld.energy = energy / m
            ld.color = colour
            ld.spot_size = math.radians(140)
            ld.spot_blend = 0.8
            lo = bpy.data.objects.new(ld.name, ld)
            lo.location = c + right * x + h * 0.6 + Vector((0, 0, (z0 + z1) / 2 - c.z))
            lo.rotation_euler = nd.to_track_quat('-Z', 'Y').to_euler()
            for k, v in tags.items():
                lo[k] = v
            col.objects.link(lo)
            n += 1
        bpy.data.objects.remove(o, do_unlink=True)
    print('BOARD_LIGHTS', n)


def main():
    bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
    sc = bpy.context.scene
    col = bpy.data.collections['remaster']
    eye = sc.camera.matrix_world.translation.copy()
    segs = segments()
    raise_ground(col)
    # the grass blades -> cards; their Geometry Nodes off
    cards = grass_cards(col, eye)
    for o in list(col.objects):
        for mod in list(o.modifiers):
            if mod.type == 'NODES':
                o.modifiers.remove(mod)
    # the road's paint layer, before the road's material becomes asphalt only
    paint_mats = {}
    for o in list(col.objects):
        if o.type != 'MESH' or not o.data.materials or not o.data.materials[0] or not o.data.materials[0].name.startswith('of_road_'):
            continue
        rm = o.data.materials[0]
        t = next((n for n in rm.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image and n.image.name.startswith('of_road_paint')), None)
        if t is None:
            continue
        if rm.name not in paint_mats:
            pm = bpy.data.materials.new('of_paint_' + rm.name[8:])
            pm.use_nodes = True
            bb = pm.node_tree.nodes['Principled BSDF']
            tt = pm.node_tree.nodes.new('ShaderNodeTexImage')
            tt.image = t.image
            pm.node_tree.links.new(tt.outputs['Color'], bb.inputs['Base Color'])
            pm.node_tree.links.new(tt.outputs['Alpha'], bb.inputs['Alpha'])
            bb.inputs['Roughness'].default_value = 0.45
            paint_mats[rm.name] = pm
        road_decals(o, paint_mats[rm.name], col)
    # the grown meshes across segments, cut
    for o in list(col.objects):
        if o.type == 'MESH' and o.name.startswith(('of_tracks_', 'of_kerb_', 'of_fenceposts_', 'of_grasscards_')):
            cut_by_segment(o, segs, col)
    # the grown trees off the N64's tree places (the forest walls' rows) that would stand in a car's or the chase camera's way: out
    trees = [o for o in col.objects if o.name.startswith('of_tree_') and not o.get('model', '').startswith('broad_')]
    samples, owner = [], []
    for o in trees:
        vs = o.data.vertices
        step = max(1, len(vs) // 80)
        for v in list(vs)[::step]:
            samples.append(o.matrix_world @ v.co)
            owner.append(o.name)
    flags = keepout(samples)
    bad = {n for n, f in zip(owner, flags) if f[0] or f[1]}
    for n in bad:
        bpy.data.objects.remove(bpy.data.objects[n], do_unlink=True)
    print('TREES', len(trees) - len(bad), 'kept,', len(bad), 'left out (in the game\'s open space)')
    label(col)
    # the original's signs, banners, logo discs, girder and hedges stay the original's (common.KEEP_ORIGINAL): the game draws them
    gone = 0
    for o in list(col.objects):
        k = o.get('n64_tex')
        if k and int(k, 16) in C.KEEP_ORIGINAL:
            bpy.data.objects.remove(o, do_unlink=True)
            gone += 1
    print('KEPT_ORIGINAL', gone, 'rebuilt objects dropped')
    # materials -> the exporter's, uvs -> UVX
    obs = [o for o in col.objects if o.type == 'MESH' and not o.hide_render]
    specs = {}
    for o in obs:
        for s in o.material_slots:
            if s.material and s.material.name not in specs:
                specs[s.material.name] = read_material(s.material)
    xmats = {n: export_material(sp) for n, sp in specs.items()}
    done = set()
    for o in obs:
        if o.data.name in done:
            continue
        done.add(o.data.name)
        make_uvx(o, specs)
        for i, s in enumerate(o.data.materials):
            if s and s.name in xmats:
                o.data.materials[i] = xmats[s.name]
    # the light baked (v2b's: its lamps, sleeves, board, the facades' light-linked lights, the lit rooms, the moon and sky, every
    # bounce) into the static surfaces' lightmap (oneframe_bake.py); then the lights render2 keeps for their specular and the cars
    if BAKE:
        import oneframe_bake as BK
        LIGHTMAP[:], _ = BK.bake(col, OUT, size=BAKE_SIZE, samples=BAKE_SAMPLES, keep=opt('--bake-keep', None))
    if SPILL_SCALE > 0 or WASH_SCALE > 0:
        facade_spills(col, segs)
    board_lights(col)

    # lights: the facades' wash out (light-linked in Cycles: glTF cannot), areas to spots; the street lamps' floods at LAMP_SCALE of
    # their Cycles power (render2 at full power washes out the cars passing under them)
    for o in list(col.objects):
        for pre, k in (('of_lamp_flood', LAMP_SCALE), ('of_lamp_sleeve', SLEEVE_SCALE), ('of_chevron_light', BOARD_SCALE), ('of_facade_spill', SPILL_SCALE)):
            if o.type == 'LIGHT' and o.name.startswith(pre):
                o.data = o.data.copy()
                o.data.energy *= k
        if o.type == 'LIGHT':
            if not FACADE_LIGHTS and o.name.startswith(('of_facade_wash', 'of_facade_spill')):
                bpy.data.objects.remove(o, do_unlink=True)
            elif o.data.type == 'AREA':
                area_to_spot(o)
    # export: the remaster's meshes and lights (not the hidden original pieces, not the moon: render2.json has it)
    bpy.ops.object.select_all(action='DESELECT')
    for o in col.objects:
        if (o.type == 'MESH' and not o.hide_render) or (o.type == 'LIGHT' and not o.name.startswith('of_moon')):
            o.select_set(True)
    path = os.path.join(OUT, 'track4_stretch.gltf')
    bpy.ops.export_scene.gltf(filepath=path, export_format='GLTF_SEPARATE', export_texture_dir='textures', use_selection=True,
                              export_apply=True, export_yup=True, export_texcoords=True, export_normals=True, export_tangents=False,
                              export_materials='EXPORT', export_image_format='AUTO', export_cameras=False, export_extras=True,
                              export_lights=True, export_import_convert_lighting_mode='SPEC', export_vertex_color='NONE')
    postprocess(path, segs)
    contact_fit(OUT)
    manifest(sc)


# the parity judge's classes (tools/parity/geom.py GROUND_MATS: the street's ground; 'bark': trees; nodes lamp_*: lamps) and render2's
# (road_*: the wet road; cut_* with MASK: a decal)
CLASS = [('x_of_road_', 'road_asphalt'), ('x_of_paint_', 'cut_paint_yellow'), ('x_of_pavement', 'pavement'), ('x_of_sidewalk', 'pavement_b'),
         ('x_of_plaza', 'plaza'), ('x_of_grass_cards', None), ('x_of_grass', 'grass'), ('x_of_far', 'pavement_c'), ('x_of_kerb', 'kerb_stone'),
         ('x_of_rail_steel', 'rail_steel'), ('x_of_rail_groove', 'slot_dark')]
SAME_FACE = ('of_wall', 'of_chevron', 'of_sign', 'of_hazard_band', 'of_chainlink', 'of_steel')


def label(col):
    """node extras n64_match (tools/parity: an object standing where the N64 has the same object): the lamps and street trees at
    the original's lamp and tree places (track4_layout.json lamps[k], trees[k]); the original's own faces that are not ground (its
    walls, the board, the sign and its band, the fence); and the lamps' nodes named lamp_NN (their glowing parts lamp_NN_glow)"""
    L = C.load_layout()
    lamps = np.array([[l['head'][0], l['head'][2]] for l in L['lamps']])
    trees = np.array([[t['base'][0], t['base'][2]] for t in L['trees']])
    near = lambda arr, p, lim: (int(np.argmin(np.hypot(arr[:, 0] - p[0], arr[:, 1] - p[2]))) if np.hypot(arr[:, 0] - p[0], arr[:, 1] - p[2]).min() < lim else None)
    nm = {'lamps': 0, 'trees': 0, 'faces': 0}
    for o in list(col.objects):
        g = S_.game(tuple(o.matrix_world.translation)) if o.type == 'LIGHT' or o.name.startswith('of_tree_') else None
        if o.name.startswith(('of_lamp_', 'of_lamp_lens_', 'of_lamp_sleeve_')) and o.type == 'MESH':
            vs = [o.matrix_world @ v.co for v in o.data.vertices]
            lo = min(vs, key=lambda v: v.z)
            k = near(lamps, S_.game(tuple(lo)), 2.0 / C.FT)
            num = o.name.split('_')[-1]
            o.name = f'lamp_{num}' if not ('lens' in o.name or 'sleeve' in o.name) else f'lamp_{num}_{"lens" if "lens" in o.name else "sleeve"}_glow'
            if k is not None:
                o['n64_match'] = f'lamps[{k}]'
                nm['lamps'] += 1
        elif o.name.startswith('of_tree_') and o.get('model', '').startswith('broad_'):
            k = near(trees, g, 2.0 / C.FT)
            if k is not None:
                o['n64_match'] = f'trees[{k}]'
                nm['trees'] += 1
        elif o.type == 'MESH' and o.material_slots and all(s.material and s.material.name in SAME_FACE for s in o.material_slots):
            o['n64_match'] = 'faces of ' + str(o.get('replaces', o.name))
            nm['faces'] += 1
    print('LABELS n64_match', nm)


RANGES = [('of_facade_spill', SPILL_RANGE), ('of_facade_wash', WASH_RANGE), ('of_lamp_flood', 28.0), ('of_lamp_sleeve', 6.0), ('of_chevron_light', 35.0)]


FENCE_FINE = float(opt('--fence-fine', '2.5'))   # the chain link's diamonds, this many times finer than the original's
WALL_LUM = float(opt('--wall-albedo', '0'))   # the facades' least albedo (linear luminance): their tints are the original's night texels
WINDOW_GLOW = float(opt('--window-glow', '0.7'))   # the facades' lit rooms' strength, of oneframe's
SLEEVE_GLOW = float(opt('--sleeve-glow', '0.9'))   # the lamps' amber sleeves' emissive strength


def wall_albedo(name, tint):
    """a facade's wall tint raised to WALL_LUM's albedo, its hue kept: the tint (oneframe_facade.py materials) makes the wall texture's
    mean the original's texel colour, a night colour with the street's dark baked in; render2 lights the walls itself, and at those
    albedos (1-4 %) its lamps and spills left them black"""
    m = bpy.data.materials.get(name)
    t = next((n for n in m.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image and n.image.colorspace_settings.name == 'sRGB'), None) if m and m.node_tree else None
    mean = np.ones(3)
    if t is not None:
        a = np.empty(len(t.image.pixels), np.float32)
        t.image.pixels.foreach_get(a)
        mean = a.reshape(-1, 4)[::97, :3].mean(0)
    eff = np.array(tint) * mean
    if float(eff.max()) < 1e-3:   # (no colour at all: a grey)
        eff = np.full(3, 1e-3)
        tint = list(eff / np.maximum(mean, 1e-3))
    lum = float(eff @ np.array([0.2126, 0.7152, 0.0722]))
    k = max(1.0, WALL_LUM / max(lum, 1e-4))
    k = min(k, 0.85 / max(float(eff.max()), 1e-4))
    return [float(c) * k for c in tint]


def postprocess(path, segs):
    """factors the exporter cannot read off the node trees (tints, roughness scales, constants, cut-outs), and the segments"""
    j = json.load(open(path))
    xs = {m.name: json.loads(m['x_spec']) for m in bpy.data.materials if 'x_spec' in m}
    for m in j.get('materials', []):
        x = xs.get(m.get('name'))
        nm_ = m.get('name', '')
        for pre, cls in CLASS:
            if nm_.startswith(pre):
                if cls:
                    m['name'] = cls
                break
        else:
            if any(t in nm_ for t in ('Trunk', 'bark', 'tree-wood', 'tree-04')):
                m['name'] = 'bark'
        # the facades' lit rooms: warm (the original's lit windows are a pale tungsten yellow; their sampled texels came out blue-white
        # through the night shade), a little dimmer
        if nm_.startswith('x_of_fac_') and '_lit' in nm_ and 'emissiveFactor' in m:
            k_ = {'0': (1.0, 0.8, 0.5), '1': (1.0, 0.86, 0.62), '2': (0.95, 0.72, 0.42)}.get(nm_[-1], (1.0, 0.8, 0.5))
            m['emissiveFactor'] = list(k_)
            st_ = m.get('extensions', {}).get('KHR_materials_emissive_strength')
            if st_:
                st_['emissiveStrength'] *= WINDOW_GLOW
            m.setdefault('pbrMetallicRoughness', {})['baseColorFactor'] = [c * 0.3 for c in k_] + [1.0]
        if nm_ == 'x_of_lamp_sleeve':   # (close by, the sleeve at full filled the screen cream-white: amber, a glow not a flood)
            st_ = m.get('extensions', {}).get('KHR_materials_emissive_strength')
            if st_:
                st_['emissiveStrength'] = min(st_['emissiveStrength'], SLEEVE_GLOW)
        if not x:
            continue
        pbr = m.setdefault('pbrMetallicRoughness', {})
        if x['tint'] is not None:
            pbr['baseColorFactor'] = [float(c) for c in x['tint']] + [1.0]
            if nm_.startswith('x_of_fac_') and nm_.endswith('_wall'):
                pbr['baseColorFactor'] = wall_albedo(nm_, x['tint']) + [1.0]
        pbr['roughnessFactor'] = float(x['rough'] if x['rough'] is not None else x['rough_const'])
        if x['rough'] is not None and 'metallicRoughnessTexture' not in pbr:
            pbr['roughnessFactor'] = float(x['rough_const'])
        pbr['metallicFactor'] = float(x['metal'])
        if x['mask']:
            m['alphaMode'] = 'MASK'
            m['alphaCutoff'] = 0.5
            m['doubleSided'] = True
        elif m.get('alphaMode') == 'BLEND':
            m.pop('alphaMode')
    # each light's reach (KHR_lights_punctual range: render2 culls and windows a light there; without it, its reach from its power alone
    # ran to ~130 m and every screen cluster carried dozens of lights): what each is for
    for l in j.get('extensions', {}).get('KHR_lights_punctual', {}).get('lights', []):
        for pre, rng in RANGES:
            if l.get('name', '').startswith(pre):
                l['range'] = rng
                break
    # the segments: the scene's root nodes regrouped under seg_<n> by their n64_seg
    nodes = j['nodes']
    scene = j['scenes'][j.get('scene', 0)]
    groups = {}
    for ni in scene['nodes']:
        seg = nodes[ni].get('extras', {}).get('n64_seg', -1)
        groups.setdefault(int(seg), []).append(ni)
    roots = []
    for seg, kids in sorted(groups.items()):
        lights = [nodes[k]['name'] for k in kids if 'KHR_lights_punctual' in nodes[k].get('extensions', {})]
        nodes.append({'name': f'seg_{seg}', 'children': kids, 'extras': {'n64_seg': seg, 'lights': lights,
                      'replaces': sorted({nodes[k].get('extras', {}).get('replaces', '') for k in kids} - {''})}})
        roots.append(len(nodes) - 1)
    scene['nodes'] = roots
    j.setdefault('asset', {})['extras'] = {'source': 'tools/rebuild/oneframe_export.py', 'reslice': 'tools/rebuild/oneframe_reslice.md',
                                           'origin_game_feet': C.load_layout()['origin']}
    json.dump(j, open(path, 'w'), indent=1)
    nl = len(j.get('extensions', {}).get('KHR_lights_punctual', {}).get('lights', []))
    print('GLTF', path, 'nodes', len(nodes), 'segments', len(roots), 'meshes', len(j.get('meshes', [])), 'materials',
          len(j.get('materials', [])), 'images', len(j.get('images', [])), 'lights', nl)


def contact_fit(out):
    """the drivable surfaces onto the game's collision surface (tools/rebuild/contact_fit.py, through a Python with numpy and scipy)"""
    import subprocess
    r = subprocess.run([PY, '-I', os.path.join(HERE, 'contact_fit.py'), out], capture_output=True, text=True)
    print(r.stdout.strip() or r.stderr[-800:])
    if r.returncode:
        raise SystemExit('contact_fit failed')


def manifest(sc):
    """render2.json and the sky: the original's night (SKY_TOP overhead to SKY_LOW at the horizon) and the scene's moon (its sun: direction towards it in glTF space, irradiance its strength times its colour)"""
    W, H = 1024, 512
    y = np.cos((np.arange(H) + 0.5) / H * math.pi)      # row 0 the top: y = 1
    srgb2lin = lambda c: np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    top, low = srgb2lin(np.array(SKY_TOP) / 255), srgb2lin(np.array(SKY_LOW) / 255)
    t = np.clip(y, 0, 1)[:, None] ** 0.6
    rows = low * (1 - t) + top * t
    rows[y < 0] = low * 0.5
    px = np.ones((H, W, 4), np.float32)
    px[..., :3] = rows[:, None, :]
    with open(os.path.join(OUT, 'sky.r2hdr'), 'wb') as f:
        f.write(b'R2HF' + struct.pack('<III', W, H, 0))
        f.write(px.astype(np.float16).tobytes())
    moon = bpy.data.objects.get('of_moon')
    d = moon.matrix_world.to_3x3() @ Vector((0, 0, 1))
    man = {
        'note': 'tools/rebuild/oneframe_export.py: the one-frame scene v2b (field 1429) cut back into the game\'s segments',
        'model': 'track4_stretch.gltf',
        'sky': 'sky.r2hdr', 'sky_intensity': 1.0,
        'lut': 'agx_punchy.r2lut',
        'exposure_ev': float(opt('--exposure-ev', '0.3')),
        'light_radius': 0.25,
        # the lights render2 makes from the game's own track draws (its in-place heuristics: bright texels, lamp-like posts): this scene
        # brings its lamps; on the game's buildings left standing beside it those lights wash out the cars passing (fields 1380-1410)
        'settings': {'track_lights': 0, 'bloom': float(opt('--bloom', '0.04')), 'emissive': float(opt('--emissive', '1.0'))},
        'moon': {'direction': [round(d.x, 4), round(d.z, 4), round(-d.y, 4)],
                 'irradiance': [round(moon.data.energy * c, 4) for c in moon.data.color]},
    }
    if LIGHTMAP:
        man['lightmap'] = list(LIGHTMAP)
    if os.path.exists(os.path.join(OUT, 'fog.json')):
        man['fog'] = 'fog.json'
    json.dump(man, open(os.path.join(OUT, 'render2.json'), 'w'), indent=1)
    print('MANIFEST', man)


if __name__ == '__main__':   # (tools/rebuild/phase2_export.py imports these helpers)
    main()
