"""tools/rebuild/build_bake.py -- build.py's bake and export stages (run through build.py: STAGE bake / export).

bake    the static meshes (ground, markings, buildings, street furniture) joined into one, a lightmap UV (UV1: smart projection,
        islands packed by area into one atlas: one lightmap texel density), the night's light baked into it with Cycles (diffuse light,
        direct and indirect, no albedo: what the runtime multiplies its tiling albedo by), denoised (OIDN, the compositor); the props'
        and trees' light into their vertex colours. Saved into the .blend.
export  the runtime's files: OUT/track4_rebuild.glb (meshes cut into chunks along the street for culling, the albedo textures at the
        stretch's texel density, the lightmap UV as TEXCOORD_1, the props' light as COLOR_0, material names with the runtime's class)
        and OUT/track4_lightmap.png (RGBM, range LIGHTMAP_RANGE: rgb * a * range is the light).
Options: --lightmap N (atlas size, default 4096), --bake-samples N (default 96).
"""
import json
import math
import os
import time

import bpy
import bmesh
import numpy as np
from mathutils import Vector

LIGHTMAP_RANGE = 16.0
STATIC = ('ground', 'road_marks', 'buildings', 'street', 'furniture', 'overhead')
CHUNK_FT = 220.0


def select_only(obs):
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = obs[0]


def lightmap_uv(ob, size=4096):
    """the lightmap atlas (uv 'lightmap'): coincident vertices merged first (the builder writes every quad with its own corners: unmerged,
    each quad is its own island and the islands' margins eat the atlas: 1.3 % of it covered), then a smart projection and a pack with a
    margin of two texels at `size` (~57 % covered)"""
    import bmesh
    me = ob.data
    bm = bmesh.new()
    bm.from_mesh(me)
    n0 = len(bm.verts)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0005)
    bm.to_mesh(me)
    bm.free()
    if 'lightmap' not in me.uv_layers:
        me.uv_layers.new(name='lightmap')
    me.uv_layers.active = me.uv_layers['lightmap']
    select_only([ob])
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    t = time.time()
    bpy.ops.uv.smart_project(angle_limit=math.radians(60), island_margin=0.0, area_weight=0.0, correct_aspect=True, scale_to_bounds=False)
    bpy.ops.uv.select_all(action='SELECT')
    bpy.ops.uv.pack_islands(rotate=True, margin_method='FRACTION', margin=2.0 / size, shape_method='AABB', scale=True)
    bpy.ops.object.mode_set(mode='OBJECT')
    uv = me.uv_layers['lightmap'].data
    cover = 0.0
    for p in me.polygons:
        q = [uv[i].uv for i in p.loop_indices]
        cover += sum(abs((q[k] - q[0]).cross(q[k + 1] - q[0])) / 2 for k in range(1, len(q) - 1))
    print(f'lightmap uv: {n0} -> {len(me.vertices)} vertices, {len(me.polygons)} faces in {time.time() - t:.0f} s, atlas covered {cover:.1%}')


def bake_target(ob, img):
    for slot in ob.material_slots:
        m = slot.material
        nt = m.node_tree
        n = nt.nodes.get('lightmap_target') or nt.nodes.new('ShaderNodeTexImage')
        n.name = 'lightmap_target'
        n.image = img
        uvn = nt.nodes.get('lightmap_uv') or nt.nodes.new('ShaderNodeUVMap')
        uvn.name = 'lightmap_uv'
        uvn.uv_map = 'lightmap'
        nt.links.new(uvn.outputs['UV'], n.inputs['Vector'])
        for x in nt.nodes:
            x.select = False
        n.select = True
        nt.nodes.active = n


def denoise(img, threads):
    """OIDN on the baked image, through the compositor of a scratch scene"""
    sc0 = bpy.context.scene
    sc = bpy.data.scenes.new('denoise')
    bpy.context.window.scene = sc if bpy.context.window else sc
    sc.render.resolution_x, sc.render.resolution_y = img.size
    sc.render.resolution_percentage = 100
    sc.render.engine = 'BLENDER_WORKBENCH'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = threads
    sc.render.image_settings.file_format = 'OPEN_EXR'
    cam = bpy.data.objects.new('dn_cam', bpy.data.cameras.new('dn_cam'))
    sc.collection.objects.link(cam)
    sc.camera = cam
    try:
        tree = bpy.data.node_groups.new('denoise_comp', 'CompositorNodeTree')
        sc.compositing_node_group = tree
    except AttributeError:
        sc.use_nodes = True
        tree = sc.node_tree
    for n in list(tree.nodes):
        tree.nodes.remove(n)
    a = tree.nodes.new('CompositorNodeImage')
    a.image = img
    d = tree.nodes.new('CompositorNodeDenoise')
    try:
        out = tree.nodes.new('NodeGroupOutput')
        tree.interface.new_socket('Image', in_out='OUTPUT', socket_type='NodeSocketColor')
        tree.links.new(a.outputs['Image'], d.inputs['Image'])
        tree.links.new(d.outputs['Image'], out.inputs[0])
    except Exception:
        out = tree.nodes.new('CompositorNodeComposite')
        tree.links.new(a.outputs['Image'], d.inputs['Image'])
        tree.links.new(d.outputs['Image'], out.inputs['Image'])
    path = bpy.path.abspath('//') or '/tmp'
    sc.render.filepath = os.path.join(path, 'lightmap_dn.exr')
    bpy.ops.render.render(write_still=True, scene=sc.name)
    dn = bpy.data.images.load(sc.render.filepath)
    px = np.array(dn.pixels[:], dtype=np.float32)
    if px.size == len(img.pixels):
        img.pixels.foreach_set(px)
    else:
        print('denoise: size mismatch, kept the raw bake')
    bpy.context.window.scene = sc0 if bpy.context.window else sc0


def run(stage, out, blend, threads, L, S, opt):
    bpy.ops.wm.open_mainfile(filepath=blend, load_ui=False)
    sc = bpy.context.scene
    if stage == 'bake':
        bake(sc, out, blend, threads, int(opt('--lightmap', '4096')), int(opt('--bake-samples', '96')))
    elif stage == 'export':
        export(sc, out, L, S)


def bake(sc, out, blend, threads, size, samples):
    statics = [bpy.data.objects[n] for n in STATIC if n in bpy.data.objects]
    select_only(statics)
    bpy.ops.object.join()
    st = bpy.context.view_layer.objects.active
    st.name = 'static'
    lightmap_uv(st, size)
    img = bpy.data.images.new('lightmap', size, size, float_buffer=True, alpha=False)
    bake_target(st, img)
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = threads
    sc.cycles.samples = samples
    sc.cycles.max_bounces = 3
    sc.cycles.use_denoising = False
    # no volume in the bake: the haze is the runtime's
    for o in bpy.data.objects:
        if o.get('still_only'):
            bpy.data.objects.remove(o)
    if sc.world and sc.world.node_tree:
        wo = sc.world.node_tree.nodes['World Output']
        for l in list(wo.inputs['Volume'].links):
            sc.world.node_tree.links.remove(l)
    b = sc.render.bake
    b.use_pass_direct = True
    b.use_pass_indirect = True
    b.use_pass_color = False
    b.margin = 6
    b.target = 'IMAGE_TEXTURES'
    select_only([st])
    t = time.time()
    bpy.ops.object.bake(type='DIFFUSE', pass_filter={'DIRECT', 'INDIRECT'}, margin=6)
    print(f'lightmap bake {size}x{size} {samples} spp: {time.time() - t:.0f} s')
    img.filepath_raw = os.path.join(out, 'lightmap_raw.exr')
    img.file_format = 'OPEN_EXR'
    img.save()
    try:
        denoise(img, threads)
    except Exception as e:   # the raw bake stays usable
        print('denoise failed:', e)
    img.filepath_raw = os.path.join(out, 'lightmap.exr')
    img.file_format = 'OPEN_EXR'
    img.save()
    # the props and the trees: their light into vertex colours (each its own mesh data)
    vobs = [o for o in bpy.data.objects if o.type == 'MESH' and not o.hide_render and o.name.split('_')[0] in ('ac', 'fire', 'bin', 'hydrant', 'trees')]
    for o in vobs:
        if o.data.users > 1:
            o.data = o.data.copy()
        if 'light' not in o.data.color_attributes:
            o.data.color_attributes.new('light', 'FLOAT_COLOR', 'POINT')
        o.data.color_attributes.active_color = o.data.color_attributes['light']
    if vobs:
        select_only(vobs)
        sc.cycles.samples = max(32, samples // 2)
        t = time.time()
        bpy.ops.object.bake(type='DIFFUSE', pass_filter={'DIRECT', 'INDIRECT'}, target='VERTEX_COLORS')
        print(f'vertex light bake {len(vobs)} objects: {time.time() - t:.0f} s')
    bpy.ops.wm.save_as_mainfile(filepath=blend)


def lightmap_png(img, path):
    """the lightmap for the runtime: light / LIGHTMAP_RANGE, sRGB-encoded 8-bit (sampled through an sRGB texture it is linear again);
    tools/rebuild/pack.py makes the JPEG the runtime loads"""
    w, h = img.size
    px = np.array(img.pixels[:], dtype=np.float32).reshape(h, w, 4)[..., :3]
    v = np.clip(px / LIGHTMAP_RANGE, 0, 1)
    enc = np.where(v <= 0.0031308, v * 12.92, 1.055 * np.power(v, 1 / 2.4) - 0.055)
    rgba = np.concatenate([enc, np.ones((h, w, 1), np.float32)], 2)
    o = bpy.data.images.new('lightmap_enc', w, h, alpha=False)
    o.colorspace_settings.name = 'Non-Color'
    o.pixels.foreach_set(rgba.ravel())
    o.filepath_raw = path
    o.file_format = 'PNG'
    o.save()
    print('lightmap', path, os.path.getsize(path))


def chunk_of(L, S, p):
    """a Blender position's chunk: its nearest station's arc length / CHUNK_FT"""
    best, bs = 1e18, 0
    for st in L['stations'][::2]:
        c = S.b(st['centre'])
        d = (c[0] - p.x) ** 2 + (c[1] - p.y) ** 2
        if d < best:
            best, bs = d, st['s']
    return int(bs // CHUNK_FT)


def split_chunks(ob, L, S):
    """separate an object's faces into chunks along the street"""
    me = ob.data
    keys = [chunk_of(L, S, ob.matrix_world @ p.center) for p in me.polygons]
    out = []
    for k in sorted(set(keys)):
        bm = bmesh.new()
        bm.from_mesh(me)
        bm.faces.ensure_lookup_table()
        kill = [f for f, kk in zip(bm.faces, keys) if kk != k]
        bmesh.ops.delete(bm, geom=kill, context='FACES')
        nm = bpy.data.meshes.new(f'{ob.name}_c{k}')
        bm.to_mesh(nm)
        bm.free()
        for m in me.materials:
            nm.materials.append(m)
        o = bpy.data.objects.new(f'{ob.name}_c{k}', nm)
        o.matrix_world = ob.matrix_world
        bpy.context.scene.collection.objects.link(o)
        out.append(o)
    return out


def export(sc, out, L, S):
    img = bpy.data.images.get('lightmap')
    if img is None or not img.has_data:
        p = os.path.join(out, 'lightmap.exr')
        img = bpy.data.images.load(p)
    lightmap_png(img, os.path.join(out, 'track4_lightmap.png'))
    # materials for the runtime: the albedo straight into Base Color (the tint as its factor), no normal / roughness maps, emissive
    # strength as an extra; the lightmap target nodes removed
    for m in bpy.data.materials:
        if not m.node_tree:
            continue
        nt = m.node_tree
        for n in list(nt.nodes):
            if n.name in ('lightmap_target', 'lightmap_uv') or n.type in ('NORMAL_MAP',) or (n.type == 'TEX_IMAGE' and n.name != 'albedo'):
                nt.nodes.remove(n)
        b = nt.nodes.get('Principled BSDF')
        alb = nt.nodes.get('albedo')
        mix = next((n for n in nt.nodes if n.type == 'MIX'), None)
        if b and alb and mix:
            tint = tuple(mix.inputs['B'].default_value)
            nt.links.new(alb.outputs['Color'], b.inputs['Base Color'])
            nt.nodes.remove(mix)
            m['tint'] = list(tint[:3])
        if m.get('emit'):
            m['rhle_emit'] = float(m['emit'])
        if b:
            for l in list(b.inputs['Emission Color'].links):
                nt.links.remove(l)
            b.inputs['Emission Strength'].default_value = 0.0
    # what goes out: the static chunks (lightmapped), the lit chunks (emissive), the props (vertex light)
    keep = []
    if 'static' in bpy.data.objects:
        keep += split_chunks(bpy.data.objects['static'], L, S)
    if 'lit' in bpy.data.objects:
        keep += split_chunks(bpy.data.objects['lit'], L, S)
    for lit in ('furniture_lit', 'overhead_lit'):
        if lit in bpy.data.objects:
            keep += split_chunks(bpy.data.objects[lit], L, S)
    if 'skyline' in bpy.data.objects:
        keep.append(bpy.data.objects['skyline'])
    props = [o for o in bpy.data.objects if o.type == 'MESH' and not o.hide_render and o.name.split('_')[0] in ('ac', 'fire', 'bin', 'hydrant', 'trees')]
    if props:
        for o in props:
            if o.data.users > 1:
                o.data = o.data.copy()
        select_only(props)
        bpy.ops.object.join()
        pj = bpy.context.view_layer.objects.active
        pj.name = 'props'
        bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
        keep += split_chunks(pj, L, S)
    path = os.path.join(out, 'track4_rebuild.glb')
    info = write_glb(keep, path, out)
    json.dump(info, open(os.path.join(out, 'export.json'), 'w'), indent=1)
    print('glb', path, os.path.getsize(path), 'triangles', info['triangles'])


def base_image(m):
    """the image feeding a material's Base Color (directly or through one node), or None"""
    if not m or not m.node_tree:
        return None
    b = m.node_tree.nodes.get('Principled BSDF')
    if not b:
        return None
    stack = [l.from_node for l in b.inputs['Base Color'].links]
    while stack:
        n = stack.pop()
        if n.type == 'TEX_IMAGE' and n.image:
            return n.image
        for inp in n.inputs:
            stack += [l.from_node for l in inp.links]
    return None


def write_glb(obs, path, out):
    """a minimal glTF 2.0 binary of the given objects: one mesh per object, one primitive per material; POSITION, NORMAL,
    TEXCOORD_0, TEXCOORD_1 (the lightmap UV, when the mesh has one), COLOR_0 (the baked vertex light, when it has one), u32 indices;
    materials with their name, base colour image (PNG, embedded), factor (the tint) and extras (rhle_emit, rhle_cut);
    y up (glTF): (x, z, -y) of Blender's"""
    import struct
    bin_ = bytearray()
    views, accessors, meshes, nodes = [], [], [], []
    mats, mat_index, images, image_index = [], {}, [], {}

    def view(data, target=None):
        while len(bin_) % 4:
            bin_.append(0)
        off = len(bin_)
        bin_.extend(data)
        v = {'buffer': 0, 'byteOffset': off, 'byteLength': len(data)}
        if target:
            v['target'] = target
        views.append(v)
        return len(views) - 1

    def accessor(arr, kind, comp=5126, target=34962, minmax=False):
        a = {'bufferView': view(arr.tobytes(), target), 'componentType': comp, 'count': int(arr.shape[0]), 'type': kind}
        if minmax:
            a['min'] = arr.min(0).tolist(); a['max'] = arr.max(0).tolist()
        accessors.append(a)
        return len(accessors) - 1

    def image_of(img):
        if img is None:
            return None
        if img.name in image_index:
            return image_index[img.name]
        src = bpy.path.abspath(img.filepath)
        if not (src.lower().endswith('.png') and os.path.exists(src)):
            c = img.copy()
            if max(c.size) > 512:
                c.scale(512, 512)
            src = os.path.join(out, 'tex_' + bpy.path.clean_name(img.name) + '.png')
            c.filepath_raw = src
            c.file_format = 'PNG'
            c.save()
        jpg = src[:-4] + '.jpg'   # gen_art.py's JPEG of an opaque image (colour maps): a fifth of the PNG
        mime = 'image/png'
        if os.path.exists(jpg):
            src, mime = jpg, 'image/jpeg'
        data = open(src, 'rb').read()
        images.append({'bufferView': view(data), 'mimeType': mime, 'name': img.name})
        image_index[img.name] = len(images) - 1
        return image_index[img.name]

    def material_of(m):
        name = m.name if m else 'default'
        if name in mat_index:
            return mat_index[name]
        j = {'name': name, 'pbrMetallicRoughness': {'metallicFactor': 0.0}}
        img = base_image(m)
        ii = image_of(img)
        if ii is not None:
            j['pbrMetallicRoughness']['baseColorTexture'] = {'index': ii}
            tint = m.get('tint') if m else None
            if tint:
                j['pbrMetallicRoughness']['baseColorFactor'] = [float(t) for t in tint] + [1.0]
        elif m and m.node_tree and m.node_tree.nodes.get('Principled BSDF'):
            c = m.node_tree.nodes['Principled BSDF'].inputs['Base Color'].default_value
            j['pbrMetallicRoughness']['baseColorFactor'] = [float(c[0]), float(c[1]), float(c[2]), 1.0]
        ex = {}
        if m and m.get('emit'):
            ex['rhle_emit'] = float(m['emit'])
        if name.startswith('cut_'):
            j['alphaMode'] = 'MASK'
            ex['rhle_cut'] = 1
        if ex:
            j['extras'] = ex
        mats.append(j)
        mat_index[name] = len(mats) - 1
        return mat_index[name]

    textures = []
    mesh_nodes = []
    tris_total = 0
    for o in obs:
        me = o.data
        me.calc_loop_triangles()
        n = len(me.loop_triangles)
        if not n:
            continue
        mw = o.matrix_world
        co = np.empty(len(me.vertices) * 3, np.float32); me.vertices.foreach_get('co', co); co = co.reshape(-1, 3)
        co = (np.c_[co, np.ones(len(co), np.float32)] @ np.array(mw, np.float32).T)[:, :3]
        lt_loops = np.empty(n * 3, np.int64); me.loop_triangles.foreach_get('loops', lt_loops)
        lt_mat = np.empty(n, np.int64); me.loop_triangles.foreach_get('material_index', lt_mat)
        lv = np.empty(len(me.loops), np.int64); me.loops.foreach_get('vertex_index', lv)
        nr = np.empty(len(me.loops) * 3, np.float32); me.corner_normals.foreach_get('vector', nr) if hasattr(me, 'corner_normals') else me.loops.foreach_get('normal', nr)
        nr = nr.reshape(-1, 3) @ np.array(mw.to_3x3().inverted().transposed(), np.float32).T
        nr /= np.maximum(np.linalg.norm(nr, axis=1, keepdims=True), 1e-9)
        def uv(name):
            if name not in me.uv_layers:
                return None
            a = np.empty(len(me.loops) * 2, np.float32); me.uv_layers[name].data.foreach_get('uv', a)
            a = a.reshape(-1, 2).copy(); a[:, 1] = 1 - a[:, 1]   # glTF: v down
            return a
        uv0, uv1 = uv('UVMap'), uv('lightmap')
        col = None
        if 'light' in me.color_attributes:
            ca = me.color_attributes['light']
            c = np.empty(len(ca.data) * 4, np.float32); ca.data.foreach_get('color', c); c = c.reshape(-1, 4)
            col = c[lv] if ca.domain == 'POINT' else c
        prims = []
        for mi in sorted(set(lt_mat.tolist())):
            sel = np.where(lt_mat == mi)[0]
            loops = lt_loops.reshape(-1, 3)[sel].ravel()
            parts = [co[lv[loops]], nr[loops]] + ([uv0[loops]] if uv0 is not None else []) + ([uv1[loops]] if uv1 is not None else []) + \
                    ([col[loops][:, :3]] if col is not None else [])
            rows = np.concatenate(parts, 1)
            q = np.round(rows * 4096).astype(np.int64)
            _, first, inv = np.unique(q, axis=0, return_index=True, return_inverse=True)
            V = rows[first]
            p = V[:, 0:3]; pos = np.c_[p[:, 0], p[:, 2], -p[:, 1]].astype(np.float64)
            nn = V[:, 3:6]; nrm = np.c_[nn[:, 0], nn[:, 2], -nn[:, 1]]
            k = 6
            # quantised (KHR_mesh_quantization's layout, dequantised by the mesh node's translation and scale): positions int16,
            # normals int8 normalised, the lightmap uv uint16 normalised, indices uint16 where they fit
            lo, hi = pos.min(0), pos.max(0)
            sc = max(float((hi - lo).max()) / 65000.0, 1e-6)
            centre = (lo + hi) / 2
            q16 = np.round((pos - centre) / sc).astype(np.int16)
            q16 = np.c_[q16, np.zeros(len(q16), np.int16)]   # 4-byte aligned elements
            qa = accessor(q16, 'VEC4', comp=5122)
            accessors[qa]['type'] = 'VEC3'
            accessors[qa]['min'] = q16[:, :3].min(0).tolist(); accessors[qa]['max'] = q16[:, :3].max(0).tolist()
            views[accessors[qa]['bufferView']]['byteStride'] = 8
            n8 = np.round(np.clip(nrm, -1, 1) * 127).astype(np.int8)
            n8 = np.c_[n8, np.zeros(len(n8), np.int8)]
            na = accessor(n8, 'VEC4', comp=5120)
            accessors[na]['type'] = 'VEC3'; accessors[na]['normalized'] = True
            views[accessors[na]['bufferView']]['byteStride'] = 4
            attr = {'POSITION': qa, 'NORMAL': na}
            if uv0 is not None:
                attr['TEXCOORD_0'] = accessor(V[:, k:k + 2].astype(np.float32), 'VEC2'); k += 2
            if uv1 is not None:
                u16 = np.round(np.clip(V[:, k:k + 2], 0, 1) * 65535).astype(np.uint16)
                ua = accessor(u16, 'VEC2', comp=5123)
                accessors[ua]['normalized'] = True
                attr['TEXCOORD_1'] = ua; k += 2
            if col is not None:
                attr['COLOR_0'] = accessor(V[:, k:k + 3].astype(np.float32), 'VEC3'); k += 3
            idx = inv.reshape(-1).astype(np.uint32)
            mesh_nodes.append((len(meshes), [float(c) for c in centre], sc))
            m = me.materials[mi] if mi < len(me.materials) else None
            ii = accessor(idx.astype(np.uint16), 'SCALAR', 5123, 34963) if len(V) < 65536 else accessor(idx, 'SCALAR', 5125, 34963)
            prims.append({'attributes': attr, 'indices': ii, 'material': material_of(m)})
            tris_total += len(sel)
        for pr, (_, centre, sc) in zip(prims, mesh_nodes[-len(prims):]):
            meshes.append({'name': o.name, 'primitives': [pr]})
            nodes.append({'name': o.name, 'mesh': len(meshes) - 1, 'translation': centre, 'scale': [sc, sc, sc]})
    for i in range(len(images)):
        textures.append({'source': i, 'sampler': 0})
    for mj in mats:
        t = mj['pbrMetallicRoughness'].get('baseColorTexture')
        if t:
            t['index'] = t['index']   # one texture per image, same index
    doc = {'asset': {'version': '2.0', 'generator': 'tools/rebuild/build_bake.py', 'extras': {'rhle_high_quality_only': 1}},
           'extensionsUsed': ['KHR_mesh_quantization'], 'extensionsRequired': ['KHR_mesh_quantization'],
           'scene': 0, 'scenes': [{'nodes': list(range(len(nodes)))}], 'nodes': nodes, 'meshes': meshes, 'materials': mats,
           'textures': textures, 'images': images, 'samplers': [{'magFilter': 9729, 'minFilter': 9987, 'wrapS': 10497, 'wrapT': 10497}],
           'accessors': accessors, 'bufferViews': views, 'buffers': [{'byteLength': len(bin_)}]}
    js = json.dumps(doc, separators=(',', ':')).encode()
    js += b' ' * ((4 - len(js) % 4) % 4)
    while len(bin_) % 4:
        bin_.append(0)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_)))
        f.write(struct.pack('<II', len(js), 0x4E4F534A)); f.write(js)
        f.write(struct.pack('<II', len(bin_), 0x004E4942)); f.write(bin_)
    return {'triangles': tris_total, 'meshes': len(meshes), 'materials': len(mats), 'images': len(images),
            'image_bytes': int(sum(views[i['bufferView']]['byteLength'] for i in images)), 'bytes': 28 + len(js) + len(bin_)}
