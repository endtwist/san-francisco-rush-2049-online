"""tools/rebuild/phase2_export.py -- the approved phase 1f scene (rebuild-assets/oneframe/phase1f/remaster.blend) carried into the game as
it is: every rebuilt structure of the stretch, its materials baked to textures and its light (v2's lights, world and facade wash) baked
into a lightmap, written as a render2 scene.

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/phase2_export.py -- PHASE1F.blend OUT_DIR WORK_DIR
          [--stages prep,bake,export] [--density 20] [--page 4096] [--lightmap 4096] [--lm-samples 1024] [--glass-samples 128]

  prep    the stretch as the drive sees it (phase 1f's stretch-only pieces shown, its stand-in ground and the game's objects left
          out), made exportable (oneframe_export.py's steps: the pavements on the game's ground, the grass as cards, the road's
          paint as a decal, grown meshes cut by segment, trees out of the cars' way); the rooms behind the windows split off (they
          stay in the bake scene and are seen through the glass, not exported); two uv sets on every lightmapped object:
          'LMA' (its page of the atlas: islands at one texel density, DENSITY texels per metre, packed page by page) and 'LM' (the
          same islands in the whole lightmap: page k's quarter); WORK/p2_prep.blend
  bake    Cycles (GPU) bakes, page by page at PAGE px: the base colour, alpha, roughness and metallic (each material's shader tree
          rewritten to emit that channel, mixes and transparency kept), the tangent-space normal, the emission, and the glass's
          full look (COMBINED: the lit room behind it, its reflections) where the material is glass; and over the whole stretch
          at LIGHTMAP px on 'LM': the diffuse light (direct and indirect, every lamp, the facade wash, the world, the moon, the lit
          rooms) and the tiled surfaces' roughness; WORK/*.npy
  export  the textures as KTX2 (tools/render2/bcn.py: BC1 / BC3 colour, BC5 normals, BC1 roughness-metal; zlib), one material per
          page (and its alpha-tested twin), the lightmap as RGBM in BC3; the glTF (oneframe_export.postprocess: segments, lights'
          reach), render2.json, the hide list (Rush2049-Mac/Resources/rebuild/track4_replaced.bin: every original triangle an
          exported object replaces, never a game object's) and WORK/report.json (areas, densities, atlas use, memory)
"""
import json
import math
import os
import sys
import time

import bmesh
import bpy
import numpy as np
from mathutils import Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'render2'))
argv = sys.argv[sys.argv.index('--') + 1:]
BLEND, OUT, WORK = (os.path.abspath(a) for a in argv[:3])
argv[0], argv[1], argv[2] = BLEND, OUT, WORK
_i = sys.argv.index('--') + 1
sys.argv[_i:_i + 3] = [BLEND, OUT, WORK]   # (oneframe_export reads them too)
# (phase 1f's images are named relative to the repository's root, as tools/rebuild/phase1f_run.sh runs: from there)
os.chdir(os.path.normpath(os.path.join(HERE, '..', '..')))
os.makedirs(OUT, exist_ok=True)
os.makedirs(WORK, exist_ok=True)
import common as C  # noqa: E402
import oneframe_export as OE  # noqa: E402  (its helpers; argv[0], argv[1] read the same)
import bcn  # noqa: E402
OE.GEN = os.path.join(WORK, 'generated')   # (the images oneframe_export makes: kept with the work, not in the export)
os.makedirs(OE.GEN, exist_ok=True)


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


STAGES = opt('--stages', 'prep,bake,export').split(',')
DENSITY = float(opt('--density', '20'))        # texels per metre on the atlas pages
PAGE = int(opt('--page', '4096'))
LMSIZE = int(opt('--lightmap', '4096'))
LM_SAMPLES = int(opt('--lm-samples', '1024'))
GLASS_SAMPLES = int(opt('--glass-samples', '128'))
CHAN_SAMPLES = int(opt('--chan-samples', '8'))
TREE_LM = float(opt('--tree-lm', '0.3'))        # trees' lightmap density, of the rest's
PREP = os.path.join(WORK, 'p2_prep.blend')
LOG = []


def say(*a):
    s = ' '.join(str(x) for x in a)
    print(s, flush=True)
    LOG.append(s)


ROOM = ('_room', '_roomwall', '_roomdark')           # the lit rooms behind the windows (seen through the glass)
GLASS = ('_pane', 'collarglass', '_glass')           # glass: its look baked whole (COMBINED) into its emission
TILED = ('of_road_', 'of_pavement', 'of_plaza', 'of_kerb', 'of_grass', 'of_sidewalk', 'of_rail_', 'of_wall', 'of_chevron',
         'of_sign', 'of_hazard_band')  # (surfaces whose own image textures tile: kept, sharp; their light baked)
UNBAKED = ('of_lamp', 'lamp_')   # (oneframe_export.label names the lamps lamp_NN)
FAR = ('of_far',)


def mat_is(m, pats, mode='in'):
    if m is None:
        return False
    n = m.name
    return any((p in n) if mode == 'in' else n.startswith(p) for p in pats)


def obj_class(o):
    """'baked' (its materials baked to the atlas), 'tiled' (its own textures kept, light baked), 'tree' (kept, light baked at a lower
    density), 'unbaked' (kept, lit by render2), 'far' (the far ground: kept, unlit by the bake)"""
    if o.get('p2_class') == 'fence':
        return 'fence'
    if o.name.startswith('of_tree_'):
        return 'tree'
    if o.name.startswith(UNBAKED):
        return 'unbaked'
    if o.name.startswith(('of_grasscards_',)):
        return 'cards'
    if o.name.startswith('of_paint_'):
        return 'decal'
    ms = [s.material for s in o.material_slots if s.material]
    if ms and all(mat_is(m, FAR, 'start') for m in ms):
        return 'far'
    if ms and all(mat_is(m, TILED, 'start') for m in ms):
        return 'tiled'
    return 'baked'


# ---------------------------------------------------------------- prep
def orient(col):
    """faces built facing into their building turned outward (Cycles shades either side toward the camera, so phase 1f's frames never
    showed them; a bake gathers light on the side the normal faces, and render2 culls back faces): per face of the built objects, two
    rays from just off its middle, along its normal and against it, through the whole scene; a face whose normal side is enclosed
    (a hit within 0.6 x the other side's free distance and under 25 m) is flipped"""
    from mathutils.bvhtree import BVHTree
    obs = [o for o in col.objects if o.type == 'MESH' and not o.name.startswith(('of_tree_', 'of_grasscards_', 'of_paint_', 'lamp_'))
           and not o.get('p2_room') and len(o.data.polygons)]
    verts, polys = [], []
    for o in obs:
        mw = o.matrix_world
        b = len(verts)
        verts += [mw @ v.co for v in o.data.vertices]
        polys += [tuple(b + i for i in p.vertices) for p in o.data.polygons]
    bv = BVHTree.FromPolygons(verts, polys)
    flipped = 0
    t0 = time.time()
    for o in obs:
        mw = o.matrix_world
        nm = mw.to_3x3().inverted().transposed()
        flip = []
        for p in o.data.polygons:
            if p.area < 1e-4:
                continue
            c = mw @ p.center
            n = (nm @ p.normal).normalized()
            d = []
            for sgn in (1.0, -1.0):
                hit = bv.ray_cast(c + n * (0.02 * sgn), n * sgn, 200.0)
                d.append(hit[3] if hit[0] is not None else 200.0)
            if d[0] < 25.0 and d[0] < 0.6 * d[1]:
                flip.append(p.index)
        if flip:
            bm = bmesh.new()
            bm.from_mesh(o.data)
            bm.faces.ensure_lookup_table()
            bmesh.ops.reverse_faces(bm, faces=[bm.faces[i] for i in flip])
            bm.to_mesh(o.data)
            bm.free()
            flipped += len(flip)
    say('ORIENT', flipped, 'faces turned outward of', len(polys), 'on', len(obs), 'objects', round(time.time() - t0), 's')


def relink_images():
    """every file image found: by its path (from the repository's root), else by its file name under the tree pack's textures and phase
    1f's tex folder; the ones still missing listed (Cycles renders them magenta)"""
    roots = [os.path.join(os.path.dirname(BLEND), 'tex'), os.path.join(C.ROOT, 'rebuild-assets', 'oneframe', 'phase1f', 'tex'),
             os.path.join(os.environ.get('REBUILD_ROOT', os.path.join(C.ROOT, '..')), 'trees_src')]
    index = {}
    for r in roots:
        for dp, _, fs in os.walk(r):
            for f in fs:
                index.setdefault(f, os.path.join(dp, f))
    fixed, missing = 0, []
    for im in bpy.data.images:
        if im.source != 'FILE' or im.packed_file or not im.filepath:
            continue
        p = bpy.path.abspath(im.filepath)
        if os.path.exists(p):
            im.filepath = os.path.abspath(p)
            continue
        f = index.get(os.path.basename(p.replace('\\', '/')))
        if f:
            im.filepath = f
            im.reload()
            fixed += 1
        elif im.users:
            missing.append(im.name)
    say('IMAGES relinked', fixed, '; still missing', len(missing), missing[:6])


def separate_rooms(o, col):
    """the faces of o with room materials into their own object (bake scene only)"""
    me = o.data
    idx = [i for i, s in enumerate(o.material_slots) if mat_is(s.material, ROOM)]
    if not idx:
        return None
    sel = [p.material_index in idx for p in me.polygons]
    if not any(sel):
        return None
    rm = me.copy()
    rm.name = o.name + '__rooms'
    bm = bmesh.new()
    bm.from_mesh(rm)
    bm.faces.ensure_lookup_table()
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.material_index not in idx], context='FACES')
    bm.to_mesh(rm)
    bm.free()
    ro = bpy.data.objects.new(rm.name, rm)
    ro.matrix_world = o.matrix_world
    ro['p2_room'] = 1
    col.objects.link(ro)
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.faces.ensure_lookup_table()
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.material_index in idx], context='FACES')
    bm.to_mesh(me)
    bm.free()
    me.update()
    return ro


def editable(obs):
    """every object visible and selectable in the view layer (a multi-object edit takes only those), its faces revealed"""
    for o in obs:
        o.hide_viewport = False
        o.hide_select = False
        o.hide_set(False)
        for p in o.data.polygons:
            p.hide = False


def smart_uv(obs, layer, angle=66):
    vl = bpy.context.view_layer
    editable(obs)
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        me = o.data
        lm = me.uv_layers.get(layer) or me.uv_layers.new(name=layer)
        me.uv_layers.active = lm
        o.select_set(True)
    vl.objects.active = obs[0]
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.uv.smart_project(angle_limit=math.radians(angle), island_margin=0.0, area_weight=0.0, correct_aspect=True, scale_to_bounds=False)
    bpy.ops.object.mode_set(mode='OBJECT')


def uv_area(o, layer):
    me = o.data
    uv = np.empty(len(me.loops) * 2, np.float32)
    me.uv_layers[layer].data.foreach_get('uv', uv)
    uv = uv.reshape(-1, 2)
    a = 0.0
    for p in me.polygons:
        li = list(p.loop_indices)
        q = uv[li]
        a += 0.5 * abs(float(np.dot(q[:, 0], np.roll(q[:, 1], -1)) - np.dot(q[:, 1], np.roll(q[:, 0], -1))))
    return a


def world_area(o):
    s = o.matrix_world.to_scale()
    return sum(p.area for p in o.data.polygons) * abs(s.x * s.y)


def scale_uvs(o, layer, k, offset=(0.0, 0.0)):
    me = o.data
    uv = np.empty(len(me.loops) * 2, np.float32)
    me.uv_layers[layer].data.foreach_get('uv', uv)
    uv = uv.reshape(-1, 2) * k + np.array(offset, np.float32)
    me.uv_layers[layer].data.foreach_set('uv', uv.ravel())


def stage_prep():
    bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
    sc = bpy.context.scene
    relink_images()
    col = bpy.data.collections['remaster']
    eye = sc.camera.matrix_world.translation.copy()
    segs = OE.segments()
    # 1. the stretch as the drive sees it: the stretch-only pieces shown; the stand-in ground and the game's objects out
    shown = gone = 0
    for o in list(col.objects):
        if o.get('standin') or o.get('game_object'):
            bpy.data.objects.remove(o, do_unlink=True)
            gone += 1
        elif o.get('stretch_only') and o.hide_render:
            o.hide_render = False
            shown += 1
    for o in list(col.objects):   # (still hidden: 558c_003 and 8b83_010 (B000), left hidden in remaster.blend by a review stage; built)
        if o.type == 'MESH' and o.hide_render:
            o.hide_render = False
            shown += 1
    say('STRETCH shown', shown, 'stretch-only pieces; left out', gone, '(stand-ins, game objects, hidden)')
    # 2. as oneframe_export: the ground on the game's collision, grass cards, the road's paint decal, cut grown meshes, trees
    # (no OE.raise_ground: the approved geometry as it is -- moved onto the game's collision vertex by vertex, the cable car's
    # concrete bands rose over their rails in a sawtooth)
    for o in col.objects:
        for md in o.modifiers:
            if md.type == 'NODES' and md.node_group and md.node_group.name.startswith('of_grass'):
                md.name = 'grass'
    OE.grass_cards(col, eye)
    for o in list(col.objects):
        for md in list(o.modifiers):
            if md.type == 'NODES':
                o.modifiers.remove(md)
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
        d = OE.road_decals(o, paint_mats[rm.name], col)
        d.visible_shadow = d.visible_diffuse = d.visible_glossy = d.visible_transmission = False
    for o in list(col.objects):
        if o.type == 'MESH' and o.name.startswith(('of_tracks_', 'of_kerb_', 'of_fenceposts', 'of_grasscards_')):
            OE.cut_by_segment(o, segs, col)
    trees = [o for o in col.objects if o.name.startswith('of_tree_') and not o.get('model', '').startswith('broad_')]
    samples, owner = [], []
    for o in trees:
        vs = o.data.vertices
        step = max(1, len(vs) // 80)
        for v in list(vs)[::step]:
            samples.append(o.matrix_world @ v.co)
            owner.append(o.name)
    flags = OE.keepout(samples)
    bad = {n for n, f in zip(owner, flags) if f[0] or f[1]}
    for n in bad:
        bpy.data.objects.remove(bpy.data.objects[n], do_unlink=True)
    say('TREES', len(trees) - len(bad), 'kept,', len(bad), "left out (in the game's open space)")
    OE.label(col)
    # 3. the chain-link wire (hair curves) -> a fence plane on the original piece's faces, a tiled wire texture (blended)
    fence_plane(col)
    # 4. meshes: modifiers applied, single users, the rooms split off
    dg = bpy.context.evaluated_depsgraph_get()
    for o in list(col.objects):
        if o.type != 'MESH':
            continue
        if o.modifiers:
            me = bpy.data.meshes.new_from_object(o.evaluated_get(dg))
            o.modifiers.clear()
            o.data = me
        elif o.data.users > 1:
            o.data = o.data.copy()
    nrooms = 0
    for o in list(col.objects):
        if o.type == 'MESH' and not o.get('p2_room') and obj_class(o) == 'baked':
            if separate_rooms(o, col):
                nrooms += 1
    for o in list(col.objects):
        if o.type == 'MESH' and len(o.data.polygons) == 0:
            bpy.data.objects.remove(o, do_unlink=True)
    say('ROOMS split off', nrooms, 'objects (bake scene only)')
    orient(col)
    # 5. classes and uv sets
    obs = [o for o in col.objects if o.type == 'MESH' and not o.get('p2_room')]
    cls = {o.name: obj_class(o) for o in obs}
    for o in obs:
        o['p2_class'] = cls[o.name]
    from collections import Counter
    say('CLASSES', dict(Counter(cls.values())), 'areas m2', {k: round(sum(world_area(o) for o in obs if cls[o.name] == k)) for k in set(cls.values())})
    # 5a. UVX (the kept materials' own placement) on the tiled, tree, unbaked, cards, decal and far objects (oneframe_export)
    keep = [o for o in obs if cls[o.name] != 'baked']
    specs = {}
    for o in keep:
        for s in o.material_slots:
            if s.material and s.material.name not in specs:
                specs[s.material.name] = OE.read_material(s.material)
    xmats = {n: OE.export_material(sp) for n, sp in specs.items()}
    for n in specs:   # (the originals kept in the prep file: the bake reads their procedural roughness)
        bpy.data.materials[n].use_fake_user = True
    for o in keep:
        OE.make_uvx(o, specs)
        for i, s in enumerate(o.data.materials):
            if s and s.name in xmats:
                o.data.materials[i] = xmats[s.name]
    # 5b. the lightmap's islands: baked, tiled, tree objects (welded first)
    lmobs = [o for o in obs if cls[o.name] in ('baked', 'tiled', 'tree', 'fence')]
    t0 = time.time()
    bpy.ops.object.select_all(action='DESELECT')
    weld = [o for o in lmobs if cls[o.name] != 'tiled']   # (the tiled ones keep their loops)
    editable(weld)
    for o in weld:
        o.select_set(True)
    bpy.context.view_layer.objects.active = weld[0]
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.mesh.remove_doubles(threshold=0.0005)
    bpy.ops.object.mode_set(mode='OBJECT')
    nb = chop(lmobs + [o for o in obs if cls[o.name] == 'decal'], CHOP)
    moved = [o.name for o in lmobs if any(abs(o.matrix_world[i][j] - (1.0 if i == j else 0.0)) > 1e-6 for i in range(4) for j in range(4))]
    say('TRANSFORMS not identity (their object-space textures move in a joined bake proxy):', len(moved), moved[:5])
    say('CHOP', nb, 'objects cut on a', CHOP, 'm grid (no island longer than the grid)')
    t0 = time.time()
    smart_uv(lmobs, 'LM')
    zero = [o.name for o in lmobs if uv_area(o, 'LM') <= 1e-9]
    say('UV smart project', len(lmobs), 'objects', round(time.time() - t0), 's;', len(zero), 'without islands', zero[:5])
    # the islands (each object's 'LM' after the projection), each scaled to its faces' area in metres (trees at TREE_LM)
    t0 = time.time()
    isl = {o.name: islands(o, 'LM', TREE_LM if cls[o.name] == 'tree' else 1.0) for o in lmobs}
    say('ISLANDS', sum(len(v) for v in isl.values()), 'on', len(lmobs), 'objects', round(time.time() - t0), 's')
    # tiny islands (a window frame's mullion, a sill, a bracket: under TINY_PX texels at the density) are not packed one by one (their
    # margins alone would fill the pages): on the atlas each object's tiny islands of one material share a small swatch of that
    # material; in the lightmap each takes the lightmap of the nearest large face of its own object (the wall behind it)
    def tiny(i, d):
        return i['w'] * i['h'] * d * d < TINY_PX
    for o in lmobs:
        n_t = sum(1 for i in isl[o.name] if tiny(i, DENSITY))
        o['p2_tiny'] = n_t
    say('TINY islands', sum(o['p2_tiny'] for o in lmobs), 'of', sum(len(v) for v in isl.values()), '(under', TINY_PX, 'texels at', DENSITY, '/m)')
    baked = [o for o in lmobs if cls[o.name] == 'baked']
    sw = SWATCH / DENSITY

    def atlas_items(o):
        big = [i for i in isl[o.name] if not tiny(i, DENSITY)]
        groups = {}
        for i in isl[o.name]:
            if tiny(i, DENSITY):
                groups.setdefault(i['mat'], []).append(i)
        for mi, lst in groups.items():
            loops = np.concatenate([i['loops'] for i in lst])
            uvs = np.concatenate([i['uv'] / max(i['w'], i['h']) * sw * 0.75 + sw * 0.125 for i in lst])
            big.append({'loops': loops, 'uv': uvs, 'w': sw, 'h': sw})
        return big
    items_of = {o.name: atlas_items(o) for o in baked}
    areas = {o.name: sum(i['w'] * i['h'] for i in items_of[o.name]) for o in baked}
    total = sum(areas.values())
    cap = (PAGE / DENSITY) ** 2 * 0.75
    npages = max(1, math.ceil(total / cap))
    pages = [[] for _ in range(npages)]
    load = [0.0] * npages
    for o in sorted(baked, key=lambda o: -areas[o.name]):
        k = int(np.argmin(load))
        pages[k].append(o)
        load[k] += areas[o.name]
    say('ATLAS', npages, 'pages of', PAGE, 'px; baked islands (bbox) area', round(total), 'm2 at', DENSITY, 'texels/m')
    dens = []
    for k, po in enumerate(pages):
        d, use = shelf_pack([(o, i) for o in po for i in items_of[o.name]], PAGE, None, 'LMA', margin_px=4)
        for o in po:
            o['p2_page'] = k
        dens.append(d)
        say('PAGE', k, len(po), 'objects', round(load[k]), 'm2: density', round(d, 2), 'texels/m, atlas use', round(use, 3))
    # the lightmap ('LM'): every lightmapped object's large islands in one atlas, the density that fits; the tiny ones after
    lm_d0 = LMSIZE / math.sqrt(sum(i['w'] * i['h'] for v in isl.values() for i in v) / 0.75)
    lm_items, tiny_of = [], {}
    for o in lmobs:
        big = [i for i in isl[o.name] if not tiny(i, LM_TINY_D)]
        small = [i for i in isl[o.name] if tiny(i, LM_TINY_D)]
        if not big:
            big, small = small, []
        lm_items += [(o, i) for i in big]
        tiny_of[o.name] = (big, small)
    lmd, use = shelf_pack(lm_items, LMSIZE, None, 'LM', margin_px=3)
    say('LIGHTMAP atlas', len(lm_items), 'islands of', len(lmobs), 'objects: density', round(lmd, 2), 'texels/m, atlas use', round(use, 3))
    t0 = time.time()
    nt_ = 0
    for o in lmobs:
        big, small = tiny_of[o.name]
        if small:
            nt_ += tiny_lm(o, big, small)
    say('LIGHTMAP tiny islands from their nearest large face:', nt_, 'loops', round(time.time() - t0), 's')
    # the decals take their road's 'LM' at each corner; the grass cards the ground's under their feet
    lm_from_surface([o for o in obs if cls[o.name] == 'decal'], [o for o in lmobs if cls[o.name] == 'tiled' and o.data.materials
                    and o.data.materials[0] and 'road' in o.data.materials[0].name], down=False)
    lm_from_surface([o for o in obs if cls[o.name] == 'cards'], [o for o in lmobs if cls[o.name] == 'tiled' and o.data.materials
                    and o.data.materials[0] and 'grass' in o.data.materials[0].name], down=True)
    for im in bpy.data.images:   # (the prep file opens from anywhere)
        if im.source == 'FILE' and im.filepath and not im.packed_file:
            im.filepath = os.path.abspath(bpy.path.abspath(im.filepath))
    sc['p2'] = json.dumps({'npages': npages, 'pages': [[o.name for o in po] for po in pages], 'density': dens, 'lm_density': lmd,
                           'lmobs': [o.name for o in lmobs]})
    bpy.ops.wm.save_as_mainfile(filepath=PREP)
    say('PREP saved', PREP)


def lm_from_surface(obs, grounds, down):
    """each object's 'LM' from the surface it lies on: a decal's from its road (the nearest point, 3 mm under it), a grass card's from the
    lawn straight under its foot (every corner of the card the foot's uv): interpolated in the hit face"""
    from mathutils.bvhtree import BVHTree
    from mathutils.interpolate import poly_3d_calc
    dg = bpy.context.evaluated_depsgraph_get()
    trees = [(g, BVHTree.FromObject(g, dg), g.matrix_world.inverted()) for g in grounds]
    n = miss = 0
    for o in obs:
        me = o.data
        out = np.zeros((len(me.loops), 2), np.float32)
        mw = o.matrix_world

        def lookup(pw):
            best = None
            for g, bv, inv in trees:
                pl = inv @ pw
                if down:
                    hit = bv.ray_cast(pl + Vector((0, 0, 1.0)), Vector((0, 0, -1)), 4.0)
                else:
                    hit = bv.find_nearest(pl, 0.5)
                if hit[0] is not None and (best is None or hit[3] < best[4]):
                    best = (g, hit[0], hit[2], pl, hit[3])
            if best is None:
                return None
            g, loc, fi, _, _ = best
            gp = g.data.polygons[fi]
            w = poly_3d_calc([g.data.vertices[v].co for v in gp.vertices], loc)
            luv = g.data.uv_layers['LM'].data
            u = sum(wi * luv[li].uv[0] for wi, li in zip(w, gp.loop_indices))
            v = sum(wi * luv[li].uv[1] for wi, li in zip(w, gp.loop_indices))
            return (u, v)
        def lookup_face(pw):
            best = None
            for g, bv, inv in trees:
                hit = bv.find_nearest(inv @ pw, 0.5)
                if hit[0] is not None and (best is None or hit[3] < best[3]):
                    best = (g, g.data.polygons[hit[2]], inv, hit[3])
            return best[:3] if best else None
        for p in me.polygons:
            if down:
                foot = mw @ (sum((me.vertices[v].co for v in p.vertices), Vector()) / len(p.vertices))
                foot.z = min((mw @ me.vertices[v].co).z for v in p.vertices)
                uv = lookup(foot)
                if uv is None:
                    miss += 1
                    continue
                out[list(p.loop_indices)] = uv
            else:   # (every corner on the road face under the decal face's middle: one island, never across the atlas)
                hit = lookup_face(mw @ p.center)
                if hit is None:
                    miss += 1
                    continue
                g, gp, inv = hit
                luv = g.data.uv_layers['LM'].data
                for li in p.loop_indices:
                    pl = inv @ (mw @ me.vertices[me.loops[li].vertex_index].co)
                    w = poly_3d_calc([g.data.vertices[v].co for v in gp.vertices], pl)
                    out[li] = (sum(wi * luv[lj].uv[0] for wi, lj in zip(w, gp.loop_indices)),
                               sum(wi * luv[lj].uv[1] for wi, lj in zip(w, gp.loop_indices)))
            n += 1
        (me.uv_layers.get('LM') or me.uv_layers.new(name='LM')).data.foreach_set('uv', out.ravel())
        o['p2_lm'] = 1
    say('LM from the surface under', len(obs), 'objects:', n, 'faces,', miss, 'misses')


CHOP = float(opt('--chop', '24'))


def chop(obs, step):
    """objects longer than `step` cut on a world grid of `step` metres and split along the cuts (no uv island longer than the grid: one
    long island would shrink a whole page to fit)"""
    nb = 0
    for o in obs:
        mw = o.matrix_world
        vs = [mw @ v.co for v in o.data.vertices]
        if not vs:
            continue
        lo = Vector((min(v.x for v in vs), min(v.y for v in vs), min(v.z for v in vs)))
        hi = Vector((max(v.x for v in vs), max(v.y for v in vs), max(v.z for v in vs)))
        if max(hi - lo) <= step:
            continue
        inv = mw.inverted()
        bm = bmesh.new()
        bm.from_mesh(o.data)
        cut = []
        for ax in range(3):
            if hi[ax] - lo[ax] <= step:
                continue
            k0 = math.floor(lo[ax] / step) + 1
            k1 = math.ceil(hi[ax] / step)
            for k in range(k0, k1):
                co = Vector((0, 0, 0))
                co[ax] = k * step
                no = Vector((0, 0, 0))
                no[ax] = 1.0
                # (the plane in the object's space)
                pc = inv @ co
                pn = (inv.to_3x3().inverted().transposed() @ no).normalized()
                r = bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], dist=1e-5, plane_co=pc, plane_no=pn)
                cut += [e for e in r['geom_cut'] if isinstance(e, bmesh.types.BMEdge)]
        cut = [e for e in set(cut) if e.is_valid]
        if cut:
            bmesh.ops.split_edges(bm, edges=cut)
        bm.to_mesh(o.data)
        bm.free()
        o.data.update()
        nb += 1
    return nb


def islands(o, layer, k_extra=1.0):
    """o's uv islands on `layer` (faces joined where they share an edge with the same uvs at both ends), each scaled about its corner
    to its faces' area in metres (x k_extra) -> [{'loops': loop indices, 'uv': (n, 2) metres from the island's corner, 'w', 'h'}]"""
    me = o.data
    nl = len(me.loops)
    uv = np.empty(nl * 2, np.float32)
    me.uv_layers[layer].data.foreach_get('uv', uv)
    uv = uv.reshape(-1, 2).astype(np.float64)
    lv = np.empty(nl, np.int32)
    me.loops.foreach_get('vertex_index', lv)
    np_ = len(me.polygons)
    ls = np.empty(np_, np.int32)
    lt = np.empty(np_, np.int32)
    me.polygons.foreach_get('loop_start', ls)
    me.polygons.foreach_get('loop_total', lt)
    co = np.empty(len(me.vertices) * 3, np.float64)
    me.vertices.foreach_get('co', co)
    co = co.reshape(-1, 3) @ np.array(o.matrix_world.to_3x3()).T
    mat_idx = np.empty(np_, np.int32)
    me.polygons.foreach_get('material_index', mat_idx)
    parent = list(range(np_))

    def find(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x
    q = np.round(uv * 1e6).astype(np.int64)
    seen = {}
    for p in range(np_):
        s0, n = int(ls[p]), int(lt[p])
        for j in range(n):
            a_, b_ = s0 + j, s0 + (j + 1) % n
            va, vb = int(lv[a_]), int(lv[b_])
            if va < vb:
                key = (va, vb, q[a_, 0], q[a_, 1], q[b_, 0], q[b_, 1])
            else:
                key = (vb, va, q[b_, 0], q[b_, 1], q[a_, 0], q[a_, 1])
            other = seen.get(key)
            if other is None:
                seen[key] = p
            else:
                ra, rb = find(p), find(other)
                if ra != rb:
                    parent[ra] = rb
    groups = {}
    for p in range(np_):
        groups.setdefault(find(p), []).append(p)
    out = []
    for faces in groups.values():
        loops = np.concatenate([np.arange(ls[p], ls[p] + lt[p]) for p in faces])
        a3 = auv = 0.0
        for p in faces:
            s0, n = int(ls[p]), int(lt[p])
            idx = np.arange(s0, s0 + n)
            P = co[lv[idx]]
            a3 += 0.5 * np.linalg.norm(np.cross(P[1:-1] - P[0], P[2:] - P[0]), axis=1).sum()
            U = uv[idx]
            auv += 0.5 * abs(float(np.dot(U[:, 0], np.roll(U[:, 1], -1)) - np.dot(U[:, 1], np.roll(U[:, 0], -1))))
        u = uv[loops]
        lo = u.min(0)
        ext = float((u.max(0) - lo).max())
        P = co[lv[loops]]
        ext3 = float((P.max(0) - P.min(0)).max())
        kcap = 1.5 * ext3 / max(ext, 1e-12)   # (never longer in the atlas than the island is in the world)
        if auv > 1e-14 and a3 > 1e-10:
            k = min(math.sqrt(a3 / auv), kcap)
        else:   # (a sliver: its longest uv extent to its longest extent)
            k = ext3 / max(ext, 1e-12)
        um = (u - lo) * k * k_extra
        w, h = float(um[:, 0].max()) if len(um) else 0.0, float(um[:, 1].max()) if len(um) else 0.0
        if h > w:   # (lying down: wider than tall)
            um = np.stack([um[:, 1], w - um[:, 0]], 1)
            w, h = h, w
        mi = np.bincount(mat_idx[faces]).argmax() if len(faces) else 0
        out.append({'loops': loops, 'uv': um, 'w': max(w, 1e-4), 'h': max(h, 1e-4), 'faces': faces, 'mat': int(mi)})
    return out


TINY_PX = float(opt('--tiny-px', '100'))
MIN_TEXELS = float(opt('--min-texels', '2.5'))
SWATCH = float(opt('--swatch', '8'))
LM_TINY_D = float(opt('--lm-tiny-density', '8'))


def tiny_lm(o, big, small):
    """the tiny islands' 'LM': each loop the lightmap uv of the nearest point on o's large islands' faces"""
    from mathutils.bvhtree import BVHTree
    from mathutils.interpolate import poly_3d_calc
    me = o.data
    bigf = sorted({p for i in big for p in i['faces']})
    verts = [v.co.copy() for v in me.vertices]
    polys = [tuple(me.polygons[p].vertices) for p in bigf]
    bv = BVHTree.FromPolygons(verts, polys)
    lay = me.uv_layers['LM']
    a_ = np.empty(len(me.loops) * 2, np.float32)
    lay.data.foreach_get('uv', a_)
    a_ = a_.reshape(-1, 2)
    n = 0
    for i in small:   # (one uv for the whole island: the point nearest its middle; a tiny island spread over several large faces'
        # uvs would be a triangle across the atlas, and the bake would paint it over the islands between)
        lv_ = [me.loops[int(li)].vertex_index for li in i['loops']]
        p = sum((verts[v] for v in lv_), Vector()) / len(lv_)
        hit = bv.find_nearest(p)
        if hit[0] is None:
            continue
        gp = me.polygons[bigf[hit[2]]]
        w = poly_3d_calc([verts[v] for v in gp.vertices], hit[0])
        uv_ = sum(wi * a_[lj] for wi, lj in zip(w, gp.loop_indices))
        a_[i['loops']] = uv_
        n += len(i['loops'])
    lay.data.foreach_set('uv', a_.ravel())
    return n


def shelf_pack(items, size, density, layer, margin_px=4):
    """(object, island) items packed in shelves (tallest first) into a size x size page at `density` texels per metre (None: the highest
    density that fits; a fixed density lowered until it fits), `margin_px` texels between islands -> (density, share of the page
    covered); writes each object's `layer`"""
    def place(d):
        m = margin_px / d
        W = size / d
        x = y = shelf_h = 0.0
        pos = []
        for o, i in items:
            w, h = i['w'] + m, i['h'] + m
            if x + w > W:
                x, y = 0.0, y + shelf_h
                shelf_h = 0.0
            if w > W or y + h > W:
                return None
            pos.append((x + m / 2, y + m / 2))
            x += w
            shelf_h = max(shelf_h, h)
        return pos
    if density is None:
        area = sum(i['w'] * i['h'] for _, i in items)
        d = size / math.sqrt(area / 0.80)
    else:
        d = density
    # no island thinner than MIN_TEXELS at about this density (a rail 7 cm wide is under a texel of the lightmap: sampled, it reads its
    # neighbours' margins): stretched across to that thickness
    tmin = MIN_TEXELS / d
    for _, i in items:
        if i['h'] < tmin:
            i['uv'] = i['uv'] * np.array([1.0, tmin / i['h']])
            i['h'] = tmin
        if i['w'] < tmin:
            i['uv'] = i['uv'] * np.array([tmin / i['w'], 1.0])
            i['w'] = tmin
    items = sorted(items, key=lambda t: -t[1]['h'])
    pos = place(d)
    while pos is None:
        d *= 0.97
        pos = place(d)
    if density is None:   # (raise it while it fits)
        while True:
            p2 = place(d * 1.02)
            if p2 is None:
                break
            d, pos = d * 1.02, p2
    W = size / d
    per = {}
    for (o, i), (x, y) in zip(items, pos):
        per.setdefault(o.name, []).append((i, x, y))
    covered = 0.0
    for name, lst in per.items():
        me = bpy.data.objects[name].data
        lay = me.uv_layers.get(layer) or me.uv_layers.new(name=layer)
        a_ = np.empty(len(me.loops) * 2, np.float32)
        lay.data.foreach_get('uv', a_)
        a_ = a_.reshape(-1, 2)
        for i, x, y in lst:
            a_[i['loops']] = (i['uv'] + np.array([x, y])) / W
            covered += i['w'] * i['h']
        lay.data.foreach_set('uv', a_.ravel())
    return d, covered / (W * W)


def pack(obs, layer, margin):
    """the objects' islands on `layer` packed together into the unit square (rotated, scaled to fill it) -> the area they cover. (First
    all of them brought into the unit square, one scale for all: the packer packs each island into the UDIM tile nearest it)"""
    lo, hi = np.full(2, np.inf), np.full(2, -np.inf)
    for o in obs:
        a_ = np.empty(len(o.data.loops) * 2, np.float32)
        o.data.uv_layers[layer].data.foreach_get('uv', a_)
        a_ = a_.reshape(-1, 2)
        if len(a_):
            lo, hi = np.minimum(lo, a_.min(0)), np.maximum(hi, a_.max(0))
    span = float((hi - lo).max()) * 1.001 + 1e-9
    for o in obs:
        scale_uvs(o, layer, 1.0 / span, tuple((-lo / span).tolist()))
    editable(obs)
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
        o.data.uv_layers.active = o.data.uv_layers[layer]
    bpy.context.view_layer.objects.active = obs[0]
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.uv.select_all(action='SELECT')
    bpy.ops.uv.pack_islands(rotate=True, scale=True, margin_method='FRACTION', margin=margin, shape_method=opt('--pack-shape', 'CONCAVE'))
    bpy.ops.object.mode_set(mode='OBJECT')
    return sum(uv_area(o, layer) for o in obs)


def fence_plane(col):
    """the chain-link fence (hair curves, 3 mm wire, ~5 cm diamonds) as the original fence piece's faces with a tiled wire texture:
    one diamond period per tile, alpha = the wire's coverage (its mips average it into the haze it is at a distance), blended"""
    cl = [o for o in col.objects if o.type == 'CURVES' and o.name.startswith('of_chainlink')]
    for o in cl:
        src = bpy.data.objects.get(o.get('replaces', ''))
        d = o.data
        P = np.empty(len(d.points) * 3, np.float32)
        d.attributes['position'].data.foreach_get('vector', P)
        P = P.reshape(-1, 3)
        r = float(d.attributes['radius'].data[0].value) if 'radius' in d.attributes else 0.0015
        # strand spacing: the curves' start points along the fence's long axis
        offs = np.empty(len(d.curves) + 1, np.int32)
        d.curve_offset_data.foreach_get('value', offs)
        st = P[offs[:-1]]
        ax = np.linalg.svd(st[:, :2] - st[:, :2].mean(0))[2][0]
        proj = np.sort(np.unique(np.round((st[:, :2] @ ax) / 0.004).astype(int))) * 0.004
        gaps = np.diff(proj)
        spacing = float(np.median(gaps[gaps > 0.01])) if (gaps > 0.01).any() else 0.05
        wm = o.data.materials[0] if d.materials else None
        base = (0.78, 0.80, 0.82)
        metal, rough = 0.3, 0.45
        if wm:
            b = next((n for n in wm.node_tree.nodes if n.type == 'BSDF_PRINCIPLED'), None)
            if b:
                base = tuple(b.inputs['Base Color'].default_value[:3])
                metal = float(b.inputs['Metallic'].default_value)
        # the tile: 64 px per diamond period, two wire directions (diagonals) of 2 r thickness
        N = 64
        yy, xx = np.mgrid[0:N, 0:N] + 0.5
        u, v = xx / N, yy / N
        w = 2 * r / spacing   # wire width in tile units (period = one spacing across and up)
        dist1 = np.abs(((u + v) % 1.0) - 0.5)
        dist2 = np.abs(((u - v) % 1.0) - 0.5)
        # (dist1, dist2 are along u + v and u - v: the perpendicular distance times sqrt 2; a wire's half width w / 2 there is w / sqrt 2)
        cov = np.clip((w / math.sqrt(2) - np.minimum(dist1, dist2) + 0.5 / N) * N, 0, 1)
        img = np.zeros((N, N, 4), np.float32)
        img[..., :3] = OE.lin2srgb(np.array(base))
        img[..., 3] = cov
        im = OE.new_image('p2_chainlink', img)
        if src is None:
            continue
        me = src.data.copy()
        me.name = 'of_fencewire_' + src.name
        fo = bpy.data.objects.new(me.name, me)
        fo.matrix_world = src.matrix_world
        for k in ('n64_tex', 'n64_piece', 'n64_seg'):
            if k in o:
                fo[k] = o[k]
        fo['replaces'] = o.get('replaces', src.name)
        mat = bpy.data.materials.new('p2_chainlink')
        mat.use_nodes = True
        bb = mat.node_tree.nodes['Principled BSDF']
        uvn = mat.node_tree.nodes.new('ShaderNodeUVMap')
        uvn.uv_map = 'UVX'
        tt = mat.node_tree.nodes.new('ShaderNodeTexImage')
        tt.image = im
        mat.node_tree.links.new(uvn.outputs['UV'], tt.inputs['Vector'])
        mat.node_tree.links.new(tt.outputs['Color'], bb.inputs['Base Color'])
        mat.node_tree.links.new(tt.outputs['Alpha'], bb.inputs['Alpha'])
        bb.inputs['Metallic'].default_value = metal
        bb.inputs['Roughness'].default_value = rough
        mat['p2_blend'] = 1
        me.materials.clear()
        me.materials.append(mat)
        # tiled uv: along the fence's axis and up, in diamond periods
        ux = me.uv_layers.new(name='UVX')
        mw = fo.matrix_world
        ax3 = Vector((ax[0], ax[1], 0)).normalized()
        for li, l in enumerate(me.loops):
            p = mw @ me.vertices[l.vertex_index].co
            ux.data[li].uv = (p.dot(ax3) / spacing, p.z / spacing)
        for l in [l for l in me.uv_layers if l.name != 'UVX']:
            me.uv_layers.remove(l)
        fo['p2_class'] = 'fence'
        fo.visible_shadow = fo.visible_diffuse = fo.visible_glossy = fo.visible_transmission = False
        col.objects.link(fo)
        say('FENCE', o.name, 'wire r', r, 'strand spacing', round(spacing, 4), 'm; coverage', round(float(cov.mean()), 3), '->', fo.name)


# ---------------------------------------------------------------- bake
def gpu():
    prefs = bpy.context.preferences.addons['cycles'].preferences
    for kind in ('METAL', 'OPTIX', 'CUDA', 'HIP'):
        try:
            prefs.compute_device_type = kind
        except TypeError:
            continue
        prefs.get_devices()
        devs = [d for d in prefs.devices if d.type == kind]
        if devs:
            for d in prefs.devices:
                d.use = d.type == kind
            return kind
    return 'CPU'


def default_link(nt, inp, dst):
    """inp's value (its link or its default) into dst (an input socket)"""
    if inp.is_linked:
        nt.links.new(inp.links[0].from_socket, dst)
    else:
        v = inp.default_value
        try:
            vals = list(v)
        except TypeError:
            vals = [v]
        if dst.type == 'RGBA':
            dst.default_value = (vals + vals[-1:] * 3)[:3] + [1.0] if len(vals) < 4 else vals[:3] + [1.0]
        else:
            dst.default_value = float(vals[0]) if len(vals) == 1 else float(sum(vals[:3]) / 3)


CHAN_IN = {'base': 'Base Color', 'rough': 'Roughness', 'metal': 'Metallic'}


def chan_tree(nt, sock, ch, glass):
    """the shader feeding `sock`, rebuilt to emit channel ch ('base' x alpha, 'alpha', 'rough' x alpha, 'metal' x alpha, 'glass')"""
    n = sock.links[0].from_node if sock.is_linked else None
    em = lambda: nt.nodes.new('ShaderNodeEmission')
    if n is None:
        e = em()
        e.inputs['Strength'].default_value = 0.0
        return e.outputs[0]
    if n.type in ('MIX_SHADER', 'ADD_SHADER'):
        m = nt.nodes.new('ShaderNodeMixShader' if n.type == 'MIX_SHADER' else 'ShaderNodeAddShader')
        if n.type == 'MIX_SHADER':
            default_link(nt, n.inputs[0], m.inputs[0])
            a, b = chan_tree(nt, n.inputs[1], ch, glass), chan_tree(nt, n.inputs[2], ch, glass)
            nt.links.new(a, m.inputs[1])
            nt.links.new(b, m.inputs[2])
        else:
            nt.links.new(chan_tree(nt, n.inputs[0], ch, glass), m.inputs[0])
            nt.links.new(chan_tree(nt, n.inputs[1], ch, glass), m.inputs[1])
        return m.outputs[0]
    e = em()
    t = n.type
    if t == 'BSDF_TRANSPARENT':
        e.inputs['Strength'].default_value = 0.0
        return e.outputs[0]
    if ch == 'glass':
        e.inputs['Color'].default_value = (1, 1, 1, 1)
        e.inputs['Strength'].default_value = 1.0 if (glass or t in ('BSDF_GLASS', 'BSDF_REFRACTION')) else 0.0
        return e.outputs[0]
    # this closure's alpha (Principled's own Alpha input; 1 otherwise)
    alpha_in = n.inputs.get('Alpha') if t == 'BSDF_PRINCIPLED' else None
    if ch == 'alpha':
        e.inputs['Color'].default_value = (1, 1, 1, 1)
        if alpha_in is not None:
            default_link(nt, alpha_in, e.inputs['Strength'])
        else:
            e.inputs['Strength'].default_value = 1.0
        return e.outputs[0]
    if alpha_in is not None:
        default_link(nt, alpha_in, e.inputs['Strength'])
    else:
        e.inputs['Strength'].default_value = 1.0
    if t == 'BSDF_PRINCIPLED':
        default_link(nt, n.inputs[CHAN_IN[ch]], e.inputs['Color'])
    elif t in ('BSDF_DIFFUSE', 'BSDF_GLOSSY', 'BSDF_ANISOTROPIC', 'BSDF_GLASS', 'BSDF_REFRACTION', 'BSDF_SHEEN', 'SUBSURFACE_SCATTERING'):
        if ch == 'base' and n.inputs.get('Color') is not None:
            default_link(nt, n.inputs['Color'], e.inputs['Color'])
        elif ch == 'rough' and n.inputs.get('Roughness') is not None:
            default_link(nt, n.inputs['Roughness'], e.inputs['Color'])
        elif ch == 'metal':
            v = 1.0 if t in ('BSDF_GLOSSY', 'BSDF_ANISOTROPIC') else 0.0
            e.inputs['Color'].default_value = (v, v, v, 1)
        else:
            e.inputs['Color'].default_value = (0.5, 0.5, 0.5, 1)
    else:   # an emission-only closure, a holdout: no surface colour, rough, not metal
        v = {'base': 0.0, 'rough': 1.0, 'metal': 0.0}[ch]
        e.inputs['Color'].default_value = (v, v, v, 1)
    return e.outputs[0]


def material_output(m):
    return next((n for n in m.node_tree.nodes if n.type == 'OUTPUT_MATERIAL' and n.is_active_output), None) or \
        next((n for n in m.node_tree.nodes if n.type == 'OUTPUT_MATERIAL'), None)


def set_channel(mats, ch):
    """each material's active output: its own ('orig') or a channel's (made once)"""
    for m in mats:
        nt = m.node_tree
        outs = {n.get('p2_ch', 'orig'): n for n in nt.nodes if n.type == 'OUTPUT_MATERIAL'}
        if 'orig' not in outs:
            continue
        if ch not in outs:
            o = nt.nodes.new('ShaderNodeOutputMaterial')
            o['p2_ch'] = ch
            sock = chan_tree(nt, outs['orig'].inputs['Surface'], ch, mat_is(m, GLASS))
            nt.links.new(sock, o.inputs['Surface'])
            outs[ch] = o
        for k, o in outs.items():
            o.is_active_output = (k == ch)


def bake_pass(obs, kind, samples, imgs_by_mat, uvname, pass_filter=None, margin=16, normal=False):
    sc = bpy.context.scene
    sc.cycles.samples = samples
    sc.render.bake.margin = margin
    sc.render.bake.margin_type = 'EXTEND'
    sc.render.bake.use_clear = True
    sc.render.bake.target = 'IMAGE_TEXTURES'
    added = []
    for m, img in imgs_by_mat.items():
        t = m.node_tree.nodes.new('ShaderNodeTexImage')
        t.image = img
        m.node_tree.nodes.active = t
        added.append((m.node_tree, t))
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
        o.data.uv_layers.active = o.data.uv_layers[uvname]
    bpy.context.view_layer.objects.active = obs[0]
    t0 = time.time()
    kw = {}
    if pass_filter:
        kw['pass_filter'] = pass_filter
    if normal:
        kw['normal_space'] = 'TANGENT'
    bpy.ops.object.bake(type=kind, margin=margin, use_clear=True, **kw)
    for nt, t in added:
        nt.nodes.remove(t)
    say('BAKED', kind, len(obs), 'objects', samples, 'spp', round(time.time() - t0), 's')


def float_image(name, size, colour=False):
    img = bpy.data.images.get(name) or bpy.data.images.new(name, size, size, alpha=True, float_buffer=True)
    img.colorspace_settings.name = 'Non-Color'
    img.generated_color = (0, 0, 0, 0)
    return img


def pixels(img):
    w, h = img.size
    a = np.empty(w * h * 4, np.float32)
    img.pixels.foreach_get(a)
    return a.reshape(h, w, 4)[::-1]   # row 0 the top


def page_materials(pages_obs):
    """each page's objects on their own copies of their materials (a bake writes to the material's active image node: a material
    shared across pages would write one page's texels into another's)"""
    copies = {}
    blank = bpy.data.materials.get('p2_blank') or bpy.data.materials.new('p2_blank')
    blank.use_nodes = True
    for k, po in enumerate(pages_obs):
        for o in po:
            if not o.material_slots:
                o.data.materials.append(blank)
            for s in o.material_slots:
                if s.material is None:
                    s.link = 'DATA'
                    s.material = blank
                m = s.material
                key = (m.name, k)
                if key not in copies:
                    c = m.copy()
                    c.name = f'{m.name}@p{k}'
                    c['p2_page'] = k
                    c['p2_src'] = m.name
                    copies[key] = c
                s.link = 'DATA'
                s.material = copies[key]
    return copies


def stage_bake():
    bpy.ops.wm.open_mainfile(filepath=PREP, load_ui=False)
    sc = bpy.context.scene
    info = json.loads(sc['p2'])
    sc.render.engine = 'CYCLES'
    dev = gpu()
    sc.cycles.device = 'GPU' if dev != 'CPU' else 'CPU'
    sc.cycles.use_denoising = False
    sc.cycles.max_bounces = 6   # (as the phase 1f render: oneframe.py render)
    say('BAKE device', dev)
    col = bpy.data.collections['remaster']
    obs = {o.name: o for o in col.objects if o.type == 'MESH'}
    pages_obs = [[obs[n] for n in names if n in obs] for names in info['pages']]
    baked = [[o for o in po if o.get('p2_class') == 'baked'] for po in pages_obs]
    copies = page_materials(baked)
    # bake proxies: each page's objects joined into one (a bake's cost is mostly per object), the originals out of the render; the
    # grass cards and the road's decals not in the bake's rays (the cards stand for blades the lawn's light is seen on)
    def join_proxy(group, name):
        cps = []
        for o in group:
            c_ = o.copy()
            c_.data = o.data.copy()
            col.objects.link(c_)
            cps.append(c_)
            o.hide_render = True
        editable(cps)
        bpy.ops.object.select_all(action='DESELECT')
        for c_ in cps:
            c_.select_set(True)
        bpy.context.view_layer.objects.active = cps[0]
        if len(cps) > 1:
            bpy.ops.object.join()
        cps[0].name = name
        return cps[0]
    for o in col.objects:
        if o.get('p2_class') in ('cards', 'decal', 'fence'):
            o.visible_shadow = o.visible_diffuse = o.visible_glossy = o.visible_transmission = o.visible_camera = False
            o.hide_render = o.get('p2_class') != 'fence'   # (the fence's plane a bake target only: the wire's curves are its light)
    # (light linking: the facade wash lights only its receivers' collection -- a proxy is joined from objects of the same receiver
    # collections and linked into them)
    recv = {l.light_linking.receiver_collection for l in bpy.data.objects if l.type == 'LIGHT' and l.light_linking.receiver_collection}
    recv |= {l.light_linking.blocker_collection for l in bpy.data.objects if l.type == 'LIGHT' and l.light_linking.blocker_collection}
    say('LIGHT LINKING collections', [c.name for c in recv])
    proxies = []
    for p, po in enumerate(baked):
        groups = {}
        for o in po:
            groups.setdefault(frozenset(c for c in recv if o.name in c.objects), []).append(o)
        for gi, (cs, grp) in enumerate(groups.items()):
            px_ = join_proxy(grp, f'p2_bake_page{p}_{gi}')
            for c in cs:
                c.objects.link(px_)
            proxies.append(px_)
    allbaked = proxies
    mats_by_page = [[c for (n, k), c in copies.items() if k == p] for p in range(len(pages_obs))]
    # 1. the page channels
    for ch, kind, spp in (('base', 'EMIT', CHAN_SAMPLES), ('alpha', 'EMIT', CHAN_SAMPLES), ('rough', 'EMIT', CHAN_SAMPLES),
                          ('metal', 'EMIT', CHAN_SAMPLES), ('glass', 'EMIT', 2), ('orig', 'EMIT', CHAN_SAMPLES), ('normal', 'NORMAL', CHAN_SAMPLES),
                          ('combined', 'COMBINED', GLASS_SAMPLES)):
        if all(os.path.exists(os.path.join(WORK, f'page{p}_{ch}.npy')) for p in range(len(pages_obs)) if baked[p]):
            say('BAKE', ch, 'cached')
            continue
        set_channel(copies.values(), ch if ch not in ('normal', 'combined') else 'orig')
        imgs = {}
        pimg = {}
        for p in range(len(pages_obs)):
            if not baked[p]:
                continue
            pimg[p] = float_image(f'p2_page{p}_{ch}', PAGE)
            for m in mats_by_page[p]:
                imgs[m] = pimg[p]
        bake_pass(allbaked, kind, spp, imgs, 'LMA', pass_filter={'DIRECT', 'INDIRECT', 'EMIT', 'DIFFUSE', 'GLOSSY', 'TRANSMISSION'} if kind == 'COMBINED' else None,
                  normal=(kind == 'NORMAL'))
        for p, img in pimg.items():
            np.save(os.path.join(WORK, f'page{p}_{ch}.npy'), pixels(img).astype(np.float16))
            bpy.data.images.remove(img)
    set_channel(copies.values(), 'orig')
    # 2. the lightmap: every lightmapped object's diffuse light on 'LM'
    lmall = [obs[n] for n in info['lmobs'] if n in obs]
    tl_ = [o for o in lmall if o.get('p2_class') == 'tiled']
    assert not any(o.name in c.objects for c in recv for o in tl_), 'a tiled object in a light-linking collection'
    tiled_p = join_proxy(tl_, 'p2_bake_tiled')
    tiled_p['p2_class'] = 'tiled'
    trees_p = [join_proxy([o for o in lmall if o.get('p2_class') == 'tree'], 'p2_bake_trees')]
    lmobs = proxies + [tiled_p] + trees_p + [o for o in lmall if o.get('p2_class') == 'fence']
    if not os.path.exists(os.path.join(WORK, 'lightmap.npy')):
        img = float_image('p2_lightmap', LMSIZE)
        mats = {s.material for o in lmobs for s in o.material_slots if s.material}
        bake_pass(lmobs, 'DIFFUSE', LM_SAMPLES, {m: img for m in mats}, 'LM', pass_filter={'DIRECT', 'INDIRECT'}, margin=8)
        np.save(os.path.join(WORK, 'lightmap.npy'), pixels(img).astype(np.float32))
        bpy.data.images.remove(img)
    # 2b. two-sided surfaces (the trees' cards, the chain link's plane): their back side's light too (Cycles shades a card on the side
    # the camera sees; the lightmap has one value per texel: export takes the mean of the two sides)
    two = trees_p + [o for o in lmall if o.get('p2_class') == 'fence']
    if two and not os.path.exists(os.path.join(WORK, 'lightmap_back.npy')):
        for o in two:
            bm = bmesh.new()
            bm.from_mesh(o.data)
            bmesh.ops.reverse_faces(bm, faces=bm.faces[:])
            bm.to_mesh(o.data)
            bm.free()
        img = float_image('p2_lightmap_back', LMSIZE)
        mats = {s.material for o in two for s in o.material_slots if s.material}
        bake_pass(two, 'DIFFUSE', LM_SAMPLES // 2, {m: img for m in mats}, 'LM', pass_filter={'DIRECT', 'INDIRECT'}, margin=8)
        np.save(os.path.join(WORK, 'lightmap_back.npy'), pixels(img).astype(np.float32))
        bpy.data.images.remove(img)
    # 3. the tiled surfaces' roughness and metallic in the lightmap's layout (render2 samples them on TEXCOORD_1)
    tiled = [tiled_p]
    if tiled and not os.path.exists(os.path.join(WORK, 'tiled_rough.npy')):
        src = {}
        for o in tiled:   # their original materials (the kept copies 'x_...' lost the procedural roughness)
            for s in o.material_slots:
                if s.material and s.material.name.startswith('x_'):
                    orig = bpy.data.materials.get(s.material.name[2:])
                    if orig:
                        src[s.material.name] = orig
        # bake on the originals: swap them in for the bake, back afterwards
        swaps = []
        for o in tiled:
            for s in o.material_slots:
                if s.material and s.material.name in src:
                    swaps.append((s, s.material))
                    s.material = src[s.material.name]
        mats = {s.material for o in tiled for s in o.material_slots if s.material}
        for ch in ('rough', 'metal', 'alpha'):
            set_channel(mats, ch)
            img = float_image(f'p2_tiled_{ch}', LMSIZE)
            bake_pass(tiled, 'EMIT', CHAN_SAMPLES, {m: img for m in mats}, 'LM', margin=8)
            np.save(os.path.join(WORK, f'tiled_{ch}.npy'), pixels(img).astype(np.float16))
            bpy.data.images.remove(img)
        set_channel(mats, 'orig')
        for s, m in swaps:
            s.material = m
    say('BAKE done')


# ---------------------------------------------------------------- export
def dilate(rgb, mask, n=8):
    """the empty texels around the islands filled from their neighbours (for the mips)"""
    out = rgb.copy()
    m = mask.copy()
    for _ in range(n):
        acc = np.zeros_like(out)
        w = np.zeros(m.shape, np.float32)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            acc += np.roll(np.roll(out * m[..., None], dy, 0), dx, 1)
            w += np.roll(np.roll(m.astype(np.float32), dy, 0), dx, 1)
        fill = (~m) & (w > 0)
        out[fill] = acc[fill] / w[fill][:, None]
        m = m | fill
    return out


def denoise(rgb, mask, passes=2):
    k = np.array([1.0, 2.0, 1.0])
    w = mask.astype(np.float32)
    acc = rgb * w[..., None]
    for _ in range(passes):
        for ax in (0, 1):
            acc = sum(np.roll(acc, d, ax) * c for d, c in zip((-1, 0, 1), k))
            w = sum(np.roll(w, d, ax) * c for d, c in zip((-1, 0, 1), k))
    out = acc / np.maximum(w, 1e-6)[..., None]
    return np.where(mask[..., None], out, rgb)


def half(a):
    return 0.25 * (a[0::2, 0::2] + a[1::2, 0::2] + a[0::2, 1::2] + a[1::2, 1::2])


def stage_export():
    bpy.ops.wm.open_mainfile(filepath=PREP, load_ui=False)
    sc = bpy.context.scene
    info = json.loads(sc['p2'])
    col = bpy.data.collections['remaster']
    TEX = os.path.join(OUT, 'textures')
    os.makedirs(TEX, exist_ok=True)
    rep = {'pages': [], 'npages': info['npages'], 'page_px': PAGE, 'lightmap_px': LMSIZE, 'density': info['density'], 'lm_density': info['lm_density']}
    disk = gpu_b = 0
    page_mats = {}
    for p in range(info['npages']):
        f = os.path.join(WORK, f'page{p}_base.npy')
        if not os.path.exists(f):
            continue
        ld = lambda ch: np.load(os.path.join(WORK, f'page{p}_{ch}.npy')).astype(np.float32)
        base, alpha, rough, metal, glass, emit, nrm, comb = (ld(c) for c in ('base', 'alpha', 'rough', 'metal', 'glass', 'orig', 'normal', 'combined'))
        cover = (base[..., 3] > 0.5) | (alpha[..., 3] > 0.5) | (nrm[..., 3] > 0.5)   # texels a bake wrote (its margin too)
        a = np.clip(alpha[..., 0], 0, 1)
        g = np.clip(glass[..., 0], 0, 1) > 0.5
        aw = np.maximum(a, 1e-3)[..., None]
        alb = np.clip(base[..., :3] / aw, 0, 1)
        r_ = np.clip(rough[..., 0] / aw[..., 0], 0, 1)
        m_ = np.clip(metal[..., 0] / aw[..., 0], 0, 1)
        e = np.maximum(emit[..., :3], 0)
        # glass: its whole look (the room behind it, its reflections) its emission; no surface colour, smooth, opaque
        e[g] = np.maximum(comb[..., :3][g], 0)
        alb[g] = 0.0
        r_[g] = 0.08
        m_[g] = 0.0
        a[g] = 1.0
        has_alpha = bool(((a < 0.5) & cover).mean() > 1e-5)
        alb = dilate(alb, cover)
        tag = f'p2_page{p}'
        albedo = np.concatenate([OE.lin2srgb(alb), dilate(a[..., None], cover)], -1).astype(np.float32)
        d1, g1 = bcn.write_ktx2(os.path.join(TEX, tag + '_albedo.ktx2'), albedo, 'bc3' if has_alpha else 'bc1', srgb=True)
        mr = np.stack([np.ones_like(r_), r_, m_], -1)
        mr = dilate(mr, cover)
        d2, g2 = bcn.write_ktx2(os.path.join(TEX, tag + '_mr.ktx2'), half(mr), 'bc1')
        n_ = dilate(np.clip(nrm[..., :3], 0, 1), cover)
        n_[~cover] = (0.5, 0.5, 1.0)
        d3, g3 = bcn.write_ktx2(os.path.join(TEX, tag + '_normal.ktx2'), half(n_)[..., :2], 'bc5', normal=True)
        emax = float(np.percentile(e.max(-1)[cover], 99.95)) if cover.any() else 1.0
        emax = max(emax, 1e-3)
        has_emit = bool((e.max(-1) > 1e-4).any())
        files = {'albedo': tag + '_albedo.ktx2', 'mr': tag + '_mr.ktx2', 'normal': tag + '_normal.ktx2'}
        d4 = g4 = 0
        if has_emit:
            en = OE.lin2srgb(dilate(e / emax, cover))
            d4, g4 = bcn.write_ktx2(os.path.join(TEX, tag + '_emit.ktx2'), en, 'bc1', srgb=True)
            files['emit'] = tag + '_emit.ktx2'
        disk += d1 + d2 + d3 + d4
        gpu_b += g1 + g2 + g3 + g4
        page_mats[p] = {'files': files, 'emax': emax, 'alpha': has_alpha}
        rep['pages'].append({'page': p, 'coverage': round(float(cover.mean()), 4), 'glass_texels': int(g.sum()), 'emax': emax,
                             'alpha': has_alpha, 'disk': d1 + d2 + d3 + d4, 'gpu': g1 + g2 + g3 + g4})
        say('PAGE', p, 'coverage', round(float(cover.mean()), 3), 'glass', int(g.sum()), 'emax', round(emax, 2), 'alpha', has_alpha,
            'disk MB', round((d1 + d2 + d3 + d4) / 2 ** 20, 1), 'gpu MB', round((g1 + g2 + g3 + g4) / 2 ** 20, 1))
    # the lightmap: x pi (render2: albedo / pi x it), denoised in the islands, RGBM range 16 in BC3
    lm = np.load(os.path.join(WORK, 'lightmap.npy'))
    if os.path.exists(os.path.join(WORK, 'lightmap_back.npy')):   # (two-sided surfaces: the mean of their sides)
        lb = np.load(os.path.join(WORK, 'lightmap_back.npy'))
        two = lb[..., 3] > 0.5
        lm[two, :3] = 0.5 * (lm[two, :3] + lb[two, :3])
    lmask = lm[..., 3] > 0.5
    px = denoise(lm[..., :3], lmask) * math.pi
    px = dilate(px, lmask, 4)
    mm = np.clip(px.max(-1) / 16.0, 1 / 255.0, 1.0)
    mm = np.ceil(mm * 255.0) / 255.0
    rgbm = np.concatenate([np.clip(px / (mm[..., None] * 16.0), 0, 1), mm[..., None]], -1)
    d5, g5 = bcn.write_ktx2(os.path.join(OUT, 'lightmap.ktx2'), rgbm.astype(np.float32), 'bc3', max_levels=1)   # (sampled at level 0)
    disk += d5
    gpu_b += g5
    lum = px @ np.array([0.2126, 0.7152, 0.0722])
    rep['lightmap'] = {'coverage': round(float(lmask.mean()), 4), 'mean': float(lum[lmask].mean()), 'p99': float(np.percentile(lum[lmask], 99)),
                       'disk': d5, 'gpu': g5}
    say('LIGHTMAP coverage', round(float(lmask.mean()), 3), 'mean', round(float(lum[lmask].mean()), 3), 'disk MB', round(d5 / 2 ** 20, 1))
    tiled_mr = None
    if os.path.exists(os.path.join(WORK, 'tiled_rough.npy')):
        tr = np.load(os.path.join(WORK, 'tiled_rough.npy')).astype(np.float32)
        tm = np.load(os.path.join(WORK, 'tiled_metal.npy')).astype(np.float32)
        ta = np.load(os.path.join(WORK, 'tiled_alpha.npy')).astype(np.float32)
        cov = tr[..., 3] > 0.5
        aw = np.maximum(ta[..., 0], 1e-3)
        mr = np.stack([np.ones(cov.shape, np.float32), np.clip(tr[..., 0] / aw, 0, 1), np.clip(tm[..., 0] / aw, 0, 1)], -1)
        mr = dilate(mr, cov, 4)
        d6, g6 = bcn.write_ktx2(os.path.join(TEX, 'p2_tiled_mr.ktx2'), half(mr), 'bc1', max_levels=1)
        disk += d6
        gpu_b += g6
        tiled_mr = 'p2_tiled_mr.ktx2'
    rep['disk_bytes_baked'] = disk
    rep['gpu_bytes_baked'] = gpu_b
    # materials: each baked object's slots -> its page's material (alpha-tested where its source material had alpha)
    mats = {}

    def page_mat(p, masked):
        key = (p, masked)
        if key in mats:
            return mats[key]
        m = bpy.data.materials.new(f'p2_page{p}' + ('_mask' if masked else ''))
        m.use_nodes = True
        nt = m.node_tree
        b = nt.nodes['Principled BSDF']
        uv = nt.nodes.new('ShaderNodeUVMap')
        uv.uv_map = 'LMA'
        for ch, sock in (('albedo', 'Base Color'), ('mr', None), ('normal', None), ('emit', 'Emission Color')):
            if ch not in page_mats[p]['files']:
                continue
            im = bpy.data.images.new(f'P2TEX__{page_mats[p]["files"][ch]}', 4, 4, alpha=True)
            im.filepath_raw = os.path.join(OUT, 'textures', f'_ph_{ch}_{p}.png')
            im.file_format = 'PNG'
            im.save()
            t = nt.nodes.new('ShaderNodeTexImage')
            t.image = im
            nt.links.new(uv.outputs['UV'], t.inputs['Vector'])
            if ch == 'albedo':
                nt.links.new(t.outputs['Color'], b.inputs['Base Color'])
                if masked:
                    nt.links.new(t.outputs['Alpha'], b.inputs['Alpha'])
            elif ch == 'mr':
                im.colorspace_settings.name = 'Non-Color'
                s_ = nt.nodes.new('ShaderNodeSeparateColor')
                nt.links.new(t.outputs['Color'], s_.inputs['Color'])
                nt.links.new(s_.outputs['Green'], b.inputs['Roughness'])
                nt.links.new(s_.outputs['Blue'], b.inputs['Metallic'])
            elif ch == 'normal':
                im.colorspace_settings.name = 'Non-Color'
                nm = nt.nodes.new('ShaderNodeNormalMap')
                nm.uv_map = 'LMA'
                nt.links.new(t.outputs['Color'], nm.inputs['Color'])
                nt.links.new(nm.outputs['Normal'], b.inputs['Normal'])
            elif ch == 'emit':
                nt.links.new(t.outputs['Color'], b.inputs['Emission Color'])
                b.inputs['Emission Strength'].default_value = page_mats[p]['emax']
        m['rhle_lightmap'] = 1
        m['p2_masked'] = int(masked)
        mats[key] = m
        return m

    def had_alpha(m):
        b = OE.bsdf_of(m)
        if m is None or m.node_tree is None:
            return False
        if any(n.type == 'BSDF_TRANSPARENT' for n in m.node_tree.nodes) and not mat_is(m, GLASS):
            return True
        return b is not None and (b.inputs['Alpha'].is_linked or b.inputs['Alpha'].default_value < 0.99)

    objs = [o for o in col.objects if o.type == 'MESH' and not o.get('p2_room')]
    for o in objs:
        c = o.get('p2_class')
        me = o.data
        if c == 'baked':
            p = int(o['p2_page'])
            new = [page_mat(p, had_alpha(s.material) and page_mats[p]['alpha']) for s in o.material_slots]
            me.materials.clear()
            for m in new:
                me.materials.append(m)
            # the two sets in render2's order: 'LMA' TEXCOORD_0 (the page's textures), 'LM' TEXCOORD_1 (the lightmap)
            keep_ = {}
            for nm_ in ('LMA', 'LM'):
                a_ = np.empty(len(me.loops) * 2, np.float32)
                me.uv_layers[nm_].data.foreach_get('uv', a_)
                keep_[nm_] = a_
            for l in list(me.uv_layers):
                me.uv_layers.remove(l)
            for nm_ in ('LMA', 'LM'):
                me.uv_layers.new(name=nm_).data.foreach_set('uv', keep_[nm_])
            me.uv_layers['LMA'].active = True
        elif c in ('tiled', 'tree', 'decal', 'cards', 'fence') and 'LM' in me.uv_layers:
            for l in [l for l in me.uv_layers if l.name not in ('UVX', 'LM')]:
                me.uv_layers.remove(l)
            for s in o.material_slots:
                if s.material:
                    s.material['rhle_lightmap'] = 2 if (c == 'tiled' and tiled_mr) else 1
        else:
            for l in [l for l in me.uv_layers if l.name != 'UVX']:
                me.uv_layers.remove(l)
    # lights: the facade wash (light-linked) is in the lightmap; areas to spots; the rest kept for render2 (specular on the baked
    # surfaces, all of the light on the cars, trees and lamps)
    for o in list(col.objects):
        if o.type == 'LIGHT':
            if o.name.startswith(('of_facade_wash', 'of_facade_spill', 'of_context_fill')) or o.hide_render:
                bpy.data.objects.remove(o, do_unlink=True)
            elif o.data.type == 'AREA':
                OE.area_to_spot(o)
    OE.board_lights(col)
    # export
    bpy.ops.object.select_all(action='DESELECT')
    for o in col.objects:
        if (o.type == 'MESH' and not o.get('p2_room') and len(o.data.polygons)) or (o.type == 'LIGHT' and not o.name.startswith('of_moon')):
            o.select_set(True)
    path = os.path.join(OUT, 'track4_stretch.gltf')
    bpy.ops.export_scene.gltf(filepath=path, export_format='GLTF_SEPARATE', export_texture_dir='textures', use_selection=True,
                              export_apply=True, export_yup=True, export_texcoords=True, export_normals=True, export_tangents=True,
                              export_materials='EXPORT', export_image_format='AUTO', export_cameras=False, export_extras=True,
                              export_lights=True, export_import_convert_lighting_mode='SPEC', export_vertex_color='NONE')
    segs = OE.segments()
    OE.postprocess(path, segs)
    # the placeholders -> the KTX2 files; the pages' factors; the blended fence; the tiled surfaces' baked roughness
    j = json.load(open(path))
    for im in j.get('images', []):
        ph = im.get('uri', '')
        b_ = os.path.splitext(os.path.basename(ph))[0]
        if b_.startswith('_ph_'):   # (_ph_<channel>_<page>: the page's KTX2)
            ch_, p_ = b_[4:].rsplit('_', 1)
            im['uri'] = 'textures/' + page_mats[int(p_)]['files'][ch_]
            im['name'] = page_mats[int(p_)]['files'][ch_]
            im['mimeType'] = 'image/ktx2'
            if os.path.exists(os.path.join(OUT, ph)):
                os.remove(os.path.join(OUT, ph))
    for f in os.listdir(TEX):
        if f.startswith('_ph_'):
            os.remove(os.path.join(TEX, f))
    tiled_tex = [None]
    for m in j.get('materials', []):
        n = m.get('name', '')
        pbr = m.setdefault('pbrMetallicRoughness', {})
        ex = m.get('extras', {})
        if n.startswith('p2_page'):
            p = int(n[7:].split('_')[0])
            pbr['baseColorFactor'] = [1, 1, 1, 1]
            pbr['metallicFactor'] = 1.0
            pbr['roughnessFactor'] = 1.0
            if 'emit' in page_mats[p]['files']:
                m['emissiveFactor'] = [1, 1, 1]
                m.setdefault('extensions', {})['KHR_materials_emissive_strength'] = {'emissiveStrength': page_mats[p]['emax']}
            m['doubleSided'] = True   # (Cycles shades both sides: a banner, a thin plate seen from behind)
            if n.endswith('_mask'):
                m['alphaMode'] = 'MASK'
                m['alphaCutoff'] = 0.5
            else:
                m.pop('alphaMode', None)
        if ex.get('p2_blend') or n.endswith('p2_chainlink'):
            m['alphaMode'] = 'BLEND'
            m['doubleSided'] = True
        if ex.get('rhle_lightmap') == 2 and tiled_mr:
            if tiled_tex[0] is None:
                ii = len(j.setdefault('images', []))
                j['images'].append({'name': 'p2_tiled_mr', 'uri': 'textures/' + tiled_mr, 'mimeType': 'image/ktx2'})
                tiled_tex[0] = len(j.setdefault('textures', []))
                j['textures'].append({'source': ii})
            pbr['metallicRoughnessTexture'] = {'index': tiled_tex[0], 'texCoord': 1}
            pbr['roughnessFactor'] = 1.0
            pbr['metallicFactor'] = 1.0
    # one image entry per distinct uri (the tiled mr above)
    seen, remap = {}, {}
    for i, im in enumerate(j.get('images', [])):
        u = im.get('uri')
        if u in seen:
            remap[i] = seen[u]
        else:
            seen[u] = i
    for t in j.get('textures', []):
        if t.get('source') in remap:
            t['source'] = remap[t['source']]
    json.dump(j, open(path, 'w'), indent=1)
    # the kept textures (tiled surfaces, trees, lamps, cards, fence) as KTX2 too
    kept_disk, kept_gpu = convert_kept(path)
    rep['disk_bytes_kept'] = kept_disk
    rep['gpu_bytes_kept'] = kept_gpu
    OE.LIGHTMAP[:] = []
    OE.manifest(sc)
    world_sky(sc)
    man = json.load(open(os.path.join(OUT, 'render2.json')))
    man['lightmap'] = 'lightmap.ktx2'
    # Blender's glare as the phase 1f render has it (oneframe.py glare: Bloom, threshold 0.3, strength 1.2), render2's bloom_* settings
    man.setdefault('settings', {}).update({'bloom_threshold': float(opt('--glare-threshold', '0.3')), 'bloom_add': float(opt('--glare', '1.2'))})
    # render2's light for the stretch in game (online/r2light): the area lights' (the board's) emitter size for their sheen on the wet
    # road, the street's fill under the bake where it holds no lamp (the road between the pools as readable as the original's), and
    # reflection probes along the drive (render2 space, radius: every off-screen reflection was the open sky without them)
    man['settings'].update({'area_light_radius': float(opt('--area-light-radius', '22')), 'street_fill': float(opt('--street-fill', '2.6'))})
    man['probes'] = [[-77.71, -35.03, 126.22, 69.2], [-36.61, -35.03, 137.81, 69.2], [3.86, -34.92, 125.93, 69.2], [12.09, -26.67, 87.77, 69.2],
                     [2.09, -12.68, 48.47, 69.2], [0.16, 1.98, 7.84, 69.2], [0.17, 11.49, -34.3, 69.2], [2.19, 26.25, -74.87, 69.2]]
    man['note'] = 'tools/rebuild/phase2_export.py: the approved phase 1f scene, its materials and light baked, cut back into the game\'s segments'
    json.dump(man, open(os.path.join(OUT, 'render2.json'), 'w'), indent=1)
    for f in ('lightmap_0.png', 'lightmap_1.png', 'lightmap_2.png', 'lightmap_3.png'):
        if os.path.exists(os.path.join(OUT, f)):
            os.remove(os.path.join(OUT, f))
    hide_list(col)
    rep['log'] = LOG
    json.dump(rep, open(os.path.join(WORK, 'report.json'), 'w'), indent=1)
    say('EXPORT done', path)


def world_sky(sc):
    """sky.r2hdr from the scene's own world (phase 1f: a colour ramp on the view direction's height, times the background's strength),
    evaluated per row of the equirect (row 0 the top), the same in every direction round"""
    import struct
    nt = sc.world.node_tree
    bg = next(n for n in nt.nodes if n.type == 'BACKGROUND')
    strength = float(bg.inputs['Strength'].default_value)
    ramp = next((n for n in nt.nodes if n.type == 'VALTORGB'), None)
    W, H = 1024, 512
    y = np.cos((np.arange(H) + 0.5) / H * math.pi)
    if ramp is not None:
        el = sorted(ramp.color_ramp.elements, key=lambda e: e.position)
        pos = np.array([e.position for e in el])
        cols = np.array([e.color[:3] for e in el])
        fac = y   # (Generated on the world: the direction; its z)
        rows = np.stack([np.interp(fac, pos, cols[:, c]) for c in range(3)], -1)
    else:
        rows = np.tile(np.array(bg.inputs['Color'].default_value[:3]), (H, 1))
    px = np.ones((H, W, 4), np.float32)
    px[..., :3] = (rows * strength)[:, None, :]
    with open(os.path.join(OUT, 'sky.r2hdr'), 'wb') as f:
        f.write(b'R2HF' + struct.pack('<III', W, H, 0))
        f.write(px.astype(np.float16).tobytes())
    say('SKY from the world: zenith', rows[0].round(4).tolist(), 'horizon', rows[H // 2].round(4).tolist())


def convert_kept(path):
    """every PNG / JPEG image the glTF still names -> KTX2 (BC1 or BC3 by its alpha; sRGB where a colour texture uses it; normal maps BC5),
    at most 2048 px; the PNGs left in place are no longer referenced"""
    j = json.load(open(path))
    roles = {}
    for m in j.get('materials', []):
        pbr = m.get('pbrMetallicRoughness', {})
        for key, role in ((pbr.get('baseColorTexture'), 'colour'), (m.get('emissiveTexture'), 'colour'), (m.get('normalTexture'), 'normal'),
                          (pbr.get('metallicRoughnessTexture'), 'data'), (m.get('occlusionTexture'), 'data')):
            if key and 'index' in key:
                src = j['textures'][key['index']].get('source')
                roles.setdefault(src, set()).add(role)
    disk = gpu_b = 0
    base = os.path.dirname(path)
    done = {}
    for i, im in enumerate(j.get('images', [])):
        u = im.get('uri', '')
        if u.endswith('.ktx2') or not u:
            continue
        src = os.path.join(base, u)
        if not os.path.exists(src):
            continue
        role = roles.get(i, {'colour'})
        rl = 'normal' if 'normal' in role else ('colour' if 'colour' in role else 'data')
        dst_rel = os.path.splitext(u)[0] + ('.n' if rl == 'normal' else '') + '.ktx2'
        if dst_rel not in done:
            bim = bpy.data.images.load(src, check_existing=False)
            bim.colorspace_settings.name = 'Non-Color'   # (the stored values, unconverted)
            w0, h0 = bim.size
            k = min(1.0, 2048 / max(w0, h0))
            w1, h1 = max(4, int(round(w0 * k / 4)) * 4), max(4, int(round(h0 * k / 4)) * 4)
            if (w1, h1) != (w0, h0):
                bim.scale(w1, h1)
            a = np.empty(w1 * h1 * 4, np.float32)
            bim.pixels.foreach_get(a)
            a = a.reshape(h1, w1, 4)[::-1].copy()
            bpy.data.images.remove(bim)
            if rl == 'normal':
                dd, gg = bcn.write_ktx2(os.path.join(base, dst_rel), a[..., :2], 'bc5', normal=True)
            else:
                alpha = (a[..., 3] < 0.99).mean() > 1e-4
                dd, gg = bcn.write_ktx2(os.path.join(base, dst_rel), a, 'bc3' if alpha else 'bc1', srgb=(rl == 'colour'))
            done[dst_rel] = (dd, gg)
            disk += dd
            gpu_b += gg
        im['uri'] = dst_rel
        im['mimeType'] = 'image/ktx2'
    json.dump(j, open(path, 'w'), indent=1)
    say('KEPT textures as KTX2', len(done), 'disk MB', round(disk / 2 ** 20, 1), 'gpu MB', round(gpu_b / 2 ** 20, 1))
    return disk, gpu_b


def hide_list(col):
    """Rush2049-Mac/Resources/rebuild/track4_replaced.bin ('RPL1', count, then u64 key, f32 x, y, z per triangle): every triangle of every
    original piece an exported object replaces (its 'replaces' / 'replaces_all'), never a game object's; WORK/hide_audit.json"""
    import struct
    S = C.Space(C.load_layout())
    exported = [o for o in col.objects if o.type == 'MESH' and not o.get('p2_room')]
    covered = set()
    # a building's pieces are all covered when its rebuild is exported (phase 1f builds a doubled face once, on one piece: the others'
    # triangles are the same face; structures.json)
    bld = json.load(open(os.path.join(os.path.dirname(BLEND), 'structures.json')))['buildings']   # (the scene's own phase's)
    for o in exported:
        for k in ('replaces', 'replaces_all'):
            v = o.get(k)
            if not v:
                continue
            vals = v if isinstance(v, (list, tuple)) else (json.loads(v) if str(v).startswith('[') else str(v).split(','))
            covered |= {str(x).strip() for x in vals if str(x).strip()}
    by_building = 0
    keyof = lambda n: n.split('_')[1] if n.count('_') >= 2 else ''
    for b in bld:   # (the same texture only: a building's other keys' pieces are their own, built or not)
        ks = {keyof(p_) for p_ in b['pieces'] if p_ in covered}
        add = {p_ for p_ in b['pieces'] if keyof(p_) in ks} - covered
        by_building += len(add)
        covered |= add
    say('HIDE: pieces covered through their building (doubled faces built once):', by_building)
    recs, pieces, kept_go, uncovered = [], 0, [], []
    for o in bpy.data.collections['n64_base'].objects:
        if o.name not in covered:
            uncovered.append(o.name)
            continue
        mw = o.matrix_world
        cs = []
        for p in o.data.polygons:
            vs = [S.game(tuple(mw @ o.data.vertices[i].co)) for i in p.vertices]
            cs.append([sum(v[k] for v in vs) / len(vs) for k in range(3)])
        if C.is_game_object(o['n64_tex'], cs):
            kept_go.append(o.name)
            continue
        key = int(o['n64_tex'], 16)
        for c in cs:
            recs.append(struct.pack('<Qfff', key, *c))
        pieces += 1
    dst = os.path.join(C.ROOT, 'Rush2049-Mac', 'Resources', 'rebuild', 'track4_replaced.bin')
    with open(dst, 'wb') as f:
        f.write(b'RPL1' + struct.pack('<I', len(recs)) + b''.join(recs))
    json.dump({'hidden_pieces': pieces, 'hidden_triangles': len(recs), 'game_objects_kept': kept_go, 'not_covered_kept': uncovered},
              open(os.path.join(WORK, 'hide_audit.json'), 'w'), indent=1)
    say('HIDE', len(recs), 'triangles of', pieces, 'pieces; game objects kept', len(kept_go), '; pieces the rebuild does not cover, kept', len(uncovered))


if 'prep' in STAGES:
    stage_prep()
if 'bake' in STAGES:
    stage_bake()
if 'export' in STAGES:
    stage_export()
