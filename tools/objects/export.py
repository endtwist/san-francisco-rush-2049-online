"""Export a hand-built object: the GLB, the two night views, and the in-place renders of its reference fields.

usage:
  Blender --background --factory-startup --python tools/objects/export.py -- <id> [--glb] [--views] [--inplace] [--fields 1381,1387]
          [--samples N] [--fast] [--no-pbr-maps]
(no step flags: all three.) Writes into rebuild-assets/objects/<id>/ (exports/ and renders/) and copies the review files to the
viewer's data/glb and data/img:
  <id>_new.glb          base centre at the origin, +Y up, metres, uncompressed; procedural materials baked to JPEG tiles (<=1024)
  <id>_new_front.jpg    1600 x 1200, Cycles (denoised), the stretch scene's night light (rebuild-assets/oneframe/ingame/
  <id>_new_34.jpg       remaster.blend: its world and lamps), the object alone
  <id>_ours.jpg         the object in place in the scene at 1920 x 1080 (the original piece and the old rebuild hidden), cropped
                        to the <id>_orig.jpg box (objects.json 'crop' if it gives one, else the object's projected box)
Facts the record needs (sizes, tris, crop boxes, fields) go to rebuild-assets/objects/<id>/export.json."""
import json
import math
import os
import shutil
import sys
import time

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:]
OID = argv[0]


def opt(n, d):
    return argv[argv.index(n) + 1] if n in argv else d


STEPS = [s for s in ('--glb', '--views', '--inplace') if s in argv] or ['--glb', '--views', '--inplace']
SAMPLES = int(opt('--samples', '128'))
FAST = '--fast' in argv
D = C.obj_dir(OID)
EXP = os.path.join(D, 'exports')
REN = os.path.join(D, 'renders')
os.makedirs(EXP, exist_ok=True)
os.makedirs(REN, exist_ok=True)
REC = C.load_record(OID)
BLEND = os.path.join(D, OID + '.blend')
INFO_P = os.path.join(D, 'export.json')
INFO = json.load(open(INFO_P)) if os.path.exists(INFO_P) else {}
GLB_MAX = 3 * 1024 * 1024


def log(*a):
    print('EXPORT', OID, *a)
    sys.stdout.flush()


def to_viewer(src, kind):
    dst_dir = os.path.join(C.VIEWER_DATA, kind)
    if os.path.isdir(C.VIEWER_DATA):
        os.makedirs(dst_dir, exist_ok=True)
        shutil.copy2(src, os.path.join(dst_dir, os.path.basename(src)))


def cycles(sc, w, h, samples):
    sc.render.engine = 'CYCLES'
    sc.render.resolution_x, sc.render.resolution_y = w, h
    sc.render.resolution_percentage = 100
    cy = sc.cycles
    cy.samples = samples
    cy.use_adaptive_sampling = True
    cy.use_denoising = True
    try:
        cy.denoiser = 'OPENIMAGEDENOISE'
    except Exception:
        pass
    cy.max_bounces = 6
    cy.transparent_max_bounces = 8
    try:
        prefs = bpy.context.preferences.addons['cycles'].preferences
        prefs.compute_device_type = 'METAL'
        prefs.get_devices()
        for d in prefs.devices:
            d.use = True
        cy.device = 'GPU'
    except Exception:
        cy.device = 'CPU'
    sc.render.image_settings.file_format = 'JPEG'
    sc.render.image_settings.quality = 92


def append_object(sc):
    """the object's collection from its .blend into the open scene"""
    with bpy.data.libraries.load(BLEND, link=False) as (src, dst):
        dst.collections = [c for c in src.collections if c == OID]
    coll = dst.collections[0]
    sc.collection.children.link(coll)
    return coll


def scene_hide_names():
    names = set(REC.get('scene_hide', []))
    e = C.objects_entry(OID) or {}
    for k in ('objects', 'pieces'):
        names.update(e.get(k, []))
    return names


def object_bbox(coll):
    pts = [o.matrix_world @ Vector(c) for o in coll.objects if o.type == 'MESH' for c in o.bound_box]
    lo = Vector((min(p.x for p in pts), min(p.y for p in pts), min(p.z for p in pts)))
    hi = Vector((max(p.x for p in pts), max(p.y for p in pts), max(p.z for p in pts)))
    return lo, hi


def set_camera(sc, eye, x, y, z, fov):
    cd = bpy.data.cameras.new('obj_cam')
    cd.sensor_fit = 'VERTICAL'
    cd.angle_y = fov
    cd.clip_start, cd.clip_end = 0.1, 6000
    cam = bpy.data.objects.new('obj_cam', cd)
    sc.collection.objects.link(cam)
    cam.matrix_world = Matrix(((x[0], y[0], z[0], eye[0]), (x[1], y[1], z[1], eye[1]), (x[2], y[2], z[2], eye[2]), (0, 0, 0, 1)))
    sc.camera = cam
    return cam


def look_at(sc, eye, tgt, fov):
    eye, tgt = Vector(eye), Vector(tgt)
    z = (eye - tgt).normalized()
    x = Vector((0, 0, 1)).cross(z).normalized()
    y = z.cross(x)
    return set_camera(sc, eye, x, y, z, fov)


# ------------------------------------------------------------------ in place
def inplace():
    bpy.ops.wm.open_mainfile(filepath=C.SCENE_BLEND)
    sc = bpy.context.scene
    hide = scene_hide_names()
    hidden = []
    ob = REC.get('original_bbox')
    for o in sc.objects:
        hit = o.name in hide
        if not hit and ob and o.type == 'MESH':
            # the original piece and the old rebuild of it, whatever the scene named them: the same box within 0.5 m
            bb = [o.matrix_world @ Vector(c) for c in o.bound_box]
            lo_ = [min(v[i] for v in bb) for i in range(3)]
            hi_ = [max(v[i] for v in bb) for i in range(3)]
            hit = all(abs(lo_[i] - ob[0][i]) < 0.5 and abs(hi_[i] - ob[1][i]) < 0.5 for i in range(3))
        if not hit and ob and o.type == 'LIGHT':
            p_ = o.matrix_world.translation
            hit = all(ob[0][i] + 0.05 < p_[i] < ob[1][i] - 0.05 for i in range(3))   # an old light inside the volume
        if hit:
            o.hide_render = True
            hidden.append(o.name)
    coll = append_object(sc)
    for o in coll.objects:
        o.hide_render = False
    lo, hi = object_bbox(coll)
    fields = [int(f) for f in opt('--fields', '').split(',') if f] or C.FIELDS
    cycles(sc, 1920, 1080, SAMPLES if not FAST else 32)
    out = {}
    for f in fields:
        box = C.crop_box(f, lo, hi)
        if box is None or (box[2] - box[0]) * (box[3] - box[1]) < 400:
            continue
        eye, x, y, z, fov, W, H = C.camera(f)
        cam = set_camera(sc, eye, x, y, z, fov)
        p = os.path.join(REN, '%s_inplace_f%d.jpg' % (OID, f))
        sc.render.filepath = p
        t0 = time.time()
        bpy.ops.render.render(write_still=True)
        out[str(f)] = dict(box=box, render=os.path.relpath(p, C.WT), seconds=round(time.time() - t0, 1),
                           mask=os.path.relpath(mask_pass(sc, coll, f), C.WT))
        log('inplace', f, box, out[str(f)]['seconds'], 's')
        bpy.data.objects.remove(cam)
    INFO['inplace'] = out
    INFO['scene_hidden'] = hidden
    INFO['bbox'] = [list(lo), list(hi)]


def mask_pass(sc, coll, f):
    """where the object is visible in the field (white) -- a flat Workbench pass with the scene's occluders, for lum.py"""
    eng, fmt = sc.render.engine, sc.render.image_settings.file_format
    mine = set(o.name for o in coll.objects)
    saved = {}
    for o in sc.objects:
        if o.type in ('MESH', 'CURVES', 'CURVE', 'FONT'):
            saved[o.name] = tuple(o.color)
            o.color = (1, 1, 1, 1) if o.name in mine else (0, 0, 0, 1)
    sc.render.engine = 'BLENDER_WORKBENCH'
    sh = sc.display.shading
    sh.light, sh.color_type = 'FLAT', 'OBJECT'
    sh.show_shadows = sh.show_cavity = sh.show_object_outline = sh.show_specular_highlight = False
    sc.display.render_aa = 'OFF'
    vt = sc.view_settings.view_transform
    sc.view_settings.view_transform = 'Standard'
    sc.render.image_settings.file_format = 'PNG'
    p = os.path.join(REN, '%s_mask_f%d.png' % (OID, f))
    sc.render.filepath = p
    bpy.ops.render.render(write_still=True)
    for n, c in saved.items():
        bpy.data.objects[n].color = c
    sc.render.engine, sc.render.image_settings.file_format = eng, fmt
    sc.view_settings.view_transform = vt
    return p


# ------------------------------------------------------------------ the two views
def views():
    bpy.ops.wm.open_mainfile(filepath=C.SCENE_BLEND)
    sc = bpy.context.scene
    # the object alone in the camera, lit by the scene as it stands: the rest of the scene stays for shadows and bounce
    # (hidden from camera rays only), so the street lamps' pools fall where the scene's walls let them -- hiding it would
    # flood the facade with lamp light the chevron wall and the neighbours block
    ob = REC.get('original_bbox')
    for o in sc.objects:
        if o.type in ('MESH', 'CURVES', 'CURVE', 'FONT'):
            o.visible_camera = False
            if ob:
                bb = [o.matrix_world @ Vector(c) for c in o.bound_box]
                lo_ = [min(v[i] for v in bb) for i in range(3)]
                hi_ = [max(v[i] for v in bb) for i in range(3)]
                if all(abs(lo_[i] - ob[0][i]) < 0.5 and abs(hi_[i] - ob[1][i]) < 0.5 for i in range(3)):
                    o.hide_render = True          # the original piece and its old rebuild
        if o.name in scene_hide_names():
            o.hide_render = True
    coll = append_object(sc)
    for o in coll.objects:
        o.hide_render = False
    lo, hi = object_bbox(coll)
    c = (lo + hi) / 2
    front = Vector(REC.get('front', (0, 1, 0))).normalized()
    side = Vector(REC.get('side', (-1, 0, 0))).normalized()     # the other street face (three-quarter view)
    size = max(hi.x - lo.x, hi.y - lo.y, hi.z - lo.z)
    fov = math.radians(36)
    dist = size * 0.62 / math.tan(fov / 2) + 2.0
    cycles(sc, 1600, 1200, SAMPLES if not FAST else 32)
    out = {}
    for tag, d in (('front', front), ('34', (front + side).normalized())):
        eye = c + d * dist + Vector((0, 0, -0.18 * size))
        cam = look_at(sc, eye, c, fov)
        p = os.path.join(EXP, '%s_new_%s.jpg' % (OID, tag))
        sc.render.filepath = p
        t0 = time.time()
        bpy.ops.render.render(write_still=True)
        bpy.data.objects.remove(cam)
        to_viewer(p, 'img')
        out[tag] = dict(file=os.path.relpath(p, C.WT), seconds=round(time.time() - t0, 1))
        log('view', tag, out[tag]['seconds'], 's')
    INFO['views'] = out


# ------------------------------------------------------------------ the GLB
def bake_tile(mat, tile, res, kind='DIFFUSE'):
    """bake a procedural material's colour onto a res x res image over a tile x tile m wall patch (y = 0, facing -Y)"""
    sc = bpy.context.scene
    me = bpy.data.meshes.new('bake_plane')
    me.from_pydata([(0, 0, 0), (tile, 0, 0), (tile, 0, tile), (0, 0, tile)], [], [(0, 1, 2, 3)])
    uv = me.uv_layers.new(name='UVMap')
    for li, (a, b) in zip(range(4), ((0, 0), (1, 0), (1, 1), (0, 1))):
        uv.data[li].uv = (a, b)
    me.materials.append(mat)
    o = bpy.data.objects.new('bake_plane', me)
    sc.collection.objects.link(o)
    img = bpy.data.images.new('%s_%s_bake' % (mat.name, kind.lower()), res, res, is_data=(kind not in ('DIFFUSE', 'EMIT')))
    nt = mat.node_tree
    tn = nt.nodes.new('ShaderNodeTexImage')
    tn.image = img
    nt.nodes.active = tn
    for ob in sc.objects:
        ob.select_set(False)
    o.select_set(True)
    bpy.context.view_layer.objects.active = o
    sc.render.engine = 'CYCLES'
    sc.cycles.samples = 16
    sc.render.bake.use_pass_direct = False
    sc.render.bake.use_pass_indirect = False
    sc.render.bake.use_pass_color = True
    sc.render.bake.margin = 0
    if kind == 'NORMAL':
        sc.render.bake.normal_space = 'TANGENT'
    bpy.ops.object.bake(type=kind)
    nt.nodes.remove(tn)
    bpy.data.objects.remove(o)
    img.file_format = 'JPEG'
    img.pack()          # keep the baked pixels with the image (a generated image can be regenerated and lose them)
    return img


def bake_emit(mat, tile, res, tint, strength):
    """the GLB's emission map of a self-lit surface (mats.room_surface): its 'LampTint' and 'GlowStrength' nodes set to the
    GLB's values (the inspector's glow, not the night scene's), baked as Emit"""
    nt = mat.node_tree
    nt.nodes['LampTint'].outputs[0].default_value = tuple(tint) + (1,)
    nt.nodes['GlowStrength'].outputs[0].default_value = strength
    return bake_tile(mat, tile, res, 'EMIT')


def bake_rgba(mat, tile, res):
    """a decal (mats.decal): its colour with its 'DecalAlpha' baked into the alpha channel, as a PNG"""
    col = bake_tile(mat, tile, res)
    nt = mat.node_tree
    bsdf = next(n for n in nt.nodes if n.type == 'BSDF_PRINCIPLED')
    lk = nt.links.new(nt.nodes['DecalAlpha'].outputs[0], bsdf.inputs['Emission Color'])
    es = bsdf.inputs['Emission Strength'].default_value
    bsdf.inputs['Emission Strength'].default_value = 1.0
    a = bake_tile(mat, tile, res, 'EMIT')
    nt.links.remove(lk)
    bsdf.inputs['Emission Strength'].default_value = es
    px = list(col.pixels)
    ap = a.pixels[:]
    px[3::4] = ap[0::4]
    out = bpy.data.images.new('%s_decal' % mat.name, res, res, alpha=True)
    out.pixels = px
    out.file_format = 'PNG'
    out.pack()
    return out


def quantize_normals(path):
    """KHR_mesh_quantization on the GLB's normals: each NORMAL accessor rewritten as normalized signed bytes (x, y, z and a pad
    byte: 4 bytes a vertex instead of 12), the rest of the binary chunk repacked as it was. three.js's GLTFLoader reads it;
    the flat-shaded trim (many small boxes) made the normals a quarter of the file"""
    import struct
    import numpy as np
    b = open(path, 'rb').read()
    jl = struct.unpack('<I', b[12:16])[0]
    j = json.loads(b[20:20 + jl])
    bin0 = 20 + jl + 8
    blob = b[bin0:bin0 + struct.unpack('<I', b[20 + jl:24 + jl])[0]]
    acc, bvs = j['accessors'], j['bufferViews']
    normals = {p_['attributes']['NORMAL'] for m in j['meshes'] for p_ in m['primitives'] if 'NORMAL' in p_['attributes']}
    out, views = bytearray(), []
    def put(data, **kw):
        while len(out) % 4:
            out.append(0)
        views.append(dict(buffer=0, byteOffset=len(out), byteLength=len(data), **kw))
        out.extend(data)
        return len(views) - 1
    remap = {}
    for i, v in enumerate(bvs):
        extra = {k: v[k] for k in ('byteStride', 'target') if k in v}
        remap[i] = put(blob[v.get('byteOffset', 0):v.get('byteOffset', 0) + v['byteLength']], **extra)
    for ai in normals:
        a = acc[ai]
        v = bvs[a['bufferView']]
        off = v.get('byteOffset', 0) + a.get('byteOffset', 0)
        n = np.frombuffer(blob, np.float32, a['count'] * 3, off).reshape(-1, 3)
        q = np.zeros((a['count'], 4), np.int8)
        q[:, :3] = np.clip(np.round(n * 127.0), -127, 127)
        a['bufferView'] = put(q.tobytes(), byteStride=4, target=34962)
        a['byteOffset'] = 0
        a['componentType'] = 5120
        a['normalized'] = True
        a.pop('min', None)
        a.pop('max', None)
    for a in acc:
        if a not in [acc[k] for k in normals] and 'bufferView' in a:
            a['bufferView'] = remap[a['bufferView']]
    for im in j.get('images', []):
        if 'bufferView' in im:
            im['bufferView'] = remap[im['bufferView']]
    # drop the old normal views (now unreferenced) by rebuilding from the referenced ones only
    used = sorted({a['bufferView'] for a in acc if 'bufferView' in a} | {im['bufferView'] for im in j.get('images', [])
                                                                          if 'bufferView' in im})
    final, newv, idx = bytearray(), [], {}
    for k in used:
        v = views[k]
        while len(final) % 4:
            final.append(0)
        idx[k] = len(newv)
        nv = dict(v, byteOffset=len(final))
        newv.append(nv)
        final.extend(out[v['byteOffset']:v['byteOffset'] + v['byteLength']])
    for a in acc:
        if 'bufferView' in a:
            a['bufferView'] = idx[a['bufferView']]
    for im in j.get('images', []):
        if 'bufferView' in im:
            im['bufferView'] = idx[im['bufferView']]
    while len(final) % 4:
        final.append(0)
    j['bufferViews'] = newv
    j['buffers'] = [dict(byteLength=len(final))]
    for k in ('extensionsUsed', 'extensionsRequired'):
        j[k] = sorted(set(j.get(k, [])) | {'KHR_mesh_quantization'})
    js = json.dumps(j, separators=(',', ':')).encode()
    js += b' ' * ((4 - len(js) % 4) % 4)
    total = 12 + 8 + len(js) + 8 + len(final)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, total))
        f.write(struct.pack('<II', len(js), 0x4E4F534A) + js)
        f.write(struct.pack('<II', len(final), 0x004E4942) + bytes(final))


def glb():
    bpy.ops.wm.open_mainfile(filepath=BLEND)
    sc = bpy.context.scene
    try:
        prefs = bpy.context.preferences.addons['cycles'].preferences
        prefs.compute_device_type = 'METAL'
        prefs.get_devices()
        for d in prefs.devices:
            d.use = True
        sc.cycles.device = 'GPU'
    except Exception:
        pass
    coll = bpy.data.collections[OID]
    if (OID + '_context') in bpy.data.collections:
        cx = bpy.data.collections[OID + '_context']
        for o in list(cx.objects):
            bpy.data.objects.remove(o)
    res = int(opt('--tex', '1024'))
    # export materials: a baked image (tiled) or constants
    used = {m for o in coll.objects if o.type == 'MESH' for m in o.data.materials if m}
    exp_mat, tile_of, keep_uv = {}, {}, set()
    base_maps = {}    # material name -> base colour image; gltf['diffuse_from'] shows another material's in the GLB
    pbr_maps = {}     # material name -> (roughness, normal) images; gltf['pbr_from'] reuses another material's (same pattern)
    for m in sorted(used, key=lambda x: x.name):
        tile = float(m.get('bake_tile', 0.0))
        g = dict(m.get('gltf', {}).to_dict()) if m.get('gltf') is not None else {}
        em = bpy.data.materials.new(m.name + '_gltf')
        em.use_nodes = True
        nt = em.node_tree
        b = nt.nodes['Principled BSDF']
        b.inputs['Roughness'].default_value = g.get('roughness', 0.8)
        b.inputs['Metallic'].default_value = g.get('metallic', 0.0)
        base = g.get('base') or [0.5, 0.5, 0.5]
        if tile > 0:
            r = int(g.get('bake_res') or (res if tile >= 2.0 else res // 2))
            tn = nt.nodes.new('ShaderNodeTexImage')
            src_m = bpy.data.materials.get(g.get('diffuse_from') or '')
            if g.get('diffuse_from') and g['diffuse_from'] not in base_maps and src_m is not None:
                # a display material the meshes do not use (the GLB's look of a night-tuned material): bake it here
                base_maps[g['diffuse_from']] = bake_tile(src_m, float(src_m.get('bake_tile', tile)), r)
            tn.image = base_maps.get(g.get('diffuse_from')) or (bake_rgba(m, tile, r) if g.get('alpha_tex') else bake_tile(m, tile, r))
            base_maps[m.name] = tn.image
            if g.get('glb_base_scale'):
                # a self-lit surface (a lit room) in the inspector: its albedo darkened, so the inspector's own blue-white
                # key and sky light on it do not wash out the lamp's glow (the emission map carries the look)
                import numpy as np
                im = tn.image
                px = np.empty(len(im.pixels), np.float32)
                im.pixels.foreach_get(px)
                px.reshape(-1, 4)[:, :3] *= g['glb_base_scale']
                im.pixels.foreach_set(px)
                im.update()
                im.pack()
            nt.links.new(tn.outputs['Color'], b.inputs['Base Color'])
            if g.get('alpha_tex'):
                nt.links.new(tn.outputs['Alpha'], b.inputs['Alpha'])
                try:
                    em.surface_render_method = 'BLENDED'
                except Exception:
                    em.blend_method = 'BLEND'
                em.use_backface_culling = True
            # roughness at a quarter, normal at half size (the GLB stays under 3 MB). The bakes are already Non-Color
            # (bake_tile: is_data): setting a generated image's colour space again regenerates it and wipes the bake --
            # that was the white model (roughness 0 and an all-zero normal map in the GLB)
            if '--no-pbr-maps' not in argv and not g.get('no_pbr'):
                tr = nt.nodes.new('ShaderNodeTexImage')
                src = pbr_maps.get(g.get('pbr_from'))
                tr.image = src[0] if src else bake_tile(m, tile, r // 4, 'ROUGHNESS')
                nt.links.new(tr.outputs['Color'], b.inputs['Roughness'])
                tnm = nt.nodes.new('ShaderNodeTexImage')
                tnm.image = src[1] if src else bake_tile(m, tile, r // 2, 'NORMAL')
                pbr_maps[m.name] = (tr.image, tnm.image)
                nm = nt.nodes.new('ShaderNodeNormalMap')
                nt.links.new(tnm.outputs['Color'], nm.inputs['Color'])
                nt.links.new(nm.outputs['Normal'], b.inputs['Normal'])
            if g.get('uv_local'):            # the room and decal surfaces keep their own UVs
                keep_uv.add(em.name)
            else:
                tile_of[em.name] = tile
        else:
            b.inputs['Base Color'].default_value = tuple(base) + (1,)
        es = g.get('emissive_strength', 0.0)
        if g.get('emit_tex') and tile > 0:
            te = nt.nodes.new('ShaderNodeTexImage')
            # baked at half strength and played back at 2 (KHR_materials_emissive_strength), so the bright spot round the
            # lamp does not clip in the 8-bit map
            te.image = bake_emit(m, tile, int(g.get('bake_res') or 128), g['glb_tint'], g['glb_strength'] / 2.0)
            nt.links.new(te.outputs['Color'], b.inputs['Emission Color'])
            b.inputs['Emission Strength'].default_value = 2.0
        elif g.get('emissive_glb'):
            # the inspector has no scene light to speak of: a lit material carries its own glow colour for the GLB
            # (linear, <= 1), so lit rooms and lamps read lit there as they do in the night scene
            b.inputs['Emission Color'].default_value = tuple(g['emissive_glb']) + (1,)
            b.inputs['Emission Strength'].default_value = g.get('emissive_glb_strength', 1.0)
        elif es:
            b.inputs['Emission Color'].default_value = tuple(g.get('emissive', (1, 1, 1))) + (1,)
            b.inputs['Emission Strength'].default_value = es
        if g.get('alpha', 1.0) < 1.0:
            b.inputs['Alpha'].default_value = g['alpha']
            try:
                em.surface_render_method = 'BLENDED'
            except Exception:
                em.blend_method = 'BLEND'
        exp_mat[m.name] = em
    for o in coll.objects:
        if o.type != 'MESH':
            continue
        me = o.data
        for i, m in enumerate(me.materials):
            if m and m.name in exp_mat:
                me.materials[i] = exp_mat[m.name]
        uv = me.uv_layers[0]
        for poly in me.polygons:
            m = me.materials[poly.material_index]
            t = tile_of.get(m.name if m else '', 0.0)
            if m and m.name in keep_uv:
                continue
            for li in poly.loop_indices:
                if t:
                    uv.data[li].uv = (uv.data[li].uv[0] / t, uv.data[li].uv[1] / t)
                else:
                    uv.data[li].uv = (0.5, 0.5)
    # place: exactly the _old.glb's frame (objects.json origin_blender_m; glTF +X = Blender +X, -Z = Blender +Y, not turned),
    # so the inspector's shared camera shows like faces side by side
    e = C.objects_entry(OID) or {}
    org = Vector(e.get('origin_blender_m') or REC['glb_origin_world'])
    R = Matrix.Identity(4)
    M = R @ Matrix.Translation(-org)
    for o in coll.objects:
        o.matrix_world = M @ o.matrix_world
    for o in sc.objects:
        o.select_set(o.name in coll.objects)
    p = os.path.join(EXP, '%s_new.glb' % OID)
    for q in (85,):      # (export_image_format JPEG keeps images that need alpha, the decals, as PNG)
        for img in bpy.data.images:
            if img.name.endswith('_bake'):
                img.file_format = 'JPEG'
        kw = dict(filepath=p, export_format='GLB', use_selection=True, export_yup=True, export_apply=True, export_tangents=False,
                  export_lights=False, export_image_format='JPEG', export_draco_mesh_compression_enable=False)
        try:
            bpy.ops.export_scene.gltf(export_jpeg_quality=q, **kw)
        except TypeError:
            bpy.ops.export_scene.gltf(**kw)
        quantize_normals(p)
        if os.path.getsize(p) <= GLB_MAX:
            break
        log('glb too big at q', q, os.path.getsize(p))
    tris = sum(sum(len(pl.vertices) - 2 for pl in o.data.polygons) for o in coll.objects if o.type == 'MESH')
    INFO['glb'] = dict(file=os.path.relpath(p, C.WT), bytes=os.path.getsize(p), tris=tris, tex=res, rotation_deg=round(
        math.degrees(R.to_euler().z), 1), origin_world=list(org))
    to_viewer(p, 'glb')
    log('glb', os.path.getsize(p), 'bytes', tris, 'tris')


for s in STEPS:
    {'--glb': glb, '--views': views, '--inplace': inplace}[s]()
    with open(INFO_P, 'w') as f:
        json.dump(INFO, f, indent=1)
log('DONE', STEPS)
