# Blender side of tools/remaster/tree_models.py (run headless by it, never by hand):
#   Blender --background --disable-autoexec [SOURCE.blend] --python tree_models_blender.py -- JOB.json
# JOB.json: {"source": path (.fbx / .obj imported; a .blend is the file Blender opened), "textures": folders to relink missing
# images from, "aliases": {image stem: file name} (an image the source names differently), "assign": {material: [colour
# file, cut-out from its alpha]} (a source with no material file), "out": folder, "trees": [{"id", "object" (its object
# names, joined into one tree), "lod1_object" (optional: the pack's own coarser mesh), "lod0_tris",
# "lod1_tris", "foliage_fill" (optional: leaf cards scaled about their centres, a fuller crown), "bark" (optional: material
# names that are bark although their texture has a cut-out)}]}.
# Per tree, in OUT/<id>/: lod0.glb and lod1.glb (Y up, the trunk's foot at the origin, 1 unit tall, no images), the base colour
# textures with their cut-out alpha (<= 1024 px, PNG), impostor_color.png / impostor_normal.png (8 views round the trunk, a
# 4 x 2 grid of 256 px tiles; the normals in the GLB's frame, n * 0.5 + 0.5) and tree.json (materials, sizes, the views).
import bpy, sys, os, json, math, re
import numpy as np
from mathutils import Vector, Matrix

job = json.load(open(sys.argv[sys.argv.index('--') + 1]))
out_root = job['out']
os.makedirs(out_root, exist_ok=True)
if job['source'].lower().endswith('.fbx'):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.fbx(filepath=job['source'])
elif job['source'].lower().endswith('.obj'):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.wm.obj_import(filepath=job['source'])

# images the source points at by another path: relink by base name (".001" copies and extensions ignored)
def stem(name):
    b = os.path.basename(name.replace('\\', '/')).lower()
    b = re.sub(r'\.\d{3}$', '', b)
    return os.path.splitext(b)[0]
files = {}
for texdir in job.get('textures') or []:
    if os.path.isdir(texdir): files.update({stem(f): os.path.join(texdir, f) for f in os.listdir(texdir)})
for alias, name in (job.get('aliases') or {}).items():
    if stem(name) in files: files[alias.lower()] = files[stem(name)]
for mat_name, (colour, cut) in (job.get('assign') or {}).items():
    mat = bpy.data.materials.get(mat_name)
    if mat is None: continue
    mat.use_nodes = True
    nt = mat.node_tree
    bsdf = next((n for n in nt.nodes if n.type == 'BSDF_PRINCIPLED'), None) or nt.nodes.new('ShaderNodeBsdfPrincipled')
    tex = nt.nodes.new('ShaderNodeTexImage')
    tex.image = bpy.data.images.load(files[stem(colour)])
    nt.links.new(tex.outputs['Color'], bsdf.inputs['Base Color'])
    if cut: nt.links.new(tex.outputs['Alpha'], bsdf.inputs['Alpha'])
for img in bpy.data.images:
    if img.source != 'FILE' or img.packed_file: continue
    if img.size[0] == 0 or not os.path.exists(bpy.path.abspath(img.filepath)):
        cand = files.get(stem(img.filepath)) or files.get(stem(img.name))
        if cand:
            img.filepath = cand
            img.reload()

def upstream_images(sock, depth=0):
    found = []
    for link in sock.links:
        n = link.from_node
        if n.type == 'TEX_IMAGE' and n.image: found.append((n.image, link.from_socket.name))
        elif depth < 6:
            for i in n.inputs: found += upstream_images(i, depth + 1)
    return found

NOT_ALBEDO = re.compile(r'normal|_nor|mrao|rough|_ss|opacit|metal|_ao', re.I)

def pixels(img, w, h):
    """The image at w x h as float RGBA rows top first (the stored values: sRGB for colour images)."""
    c = img.copy()
    c.scale(w, h)
    a = np.array(c.pixels[:], dtype=np.float32).reshape(h, w, 4)[::-1]
    bpy.data.images.remove(c)
    return a

def material_texture(mat, tree_dir, tree_id):
    """The material's base colour image with its cut-out as alpha, saved <= 1024 px; its mean colour and coverage."""
    bsdf = next((n for n in mat.node_tree.nodes if n.type == 'BSDF_PRINCIPLED'), None) if mat.node_tree else None
    if bsdf is None: return None
    base = [i for i, _ in upstream_images(bsdf.inputs['Base Color']) if not NOT_ALBEDO.search(i.name)]
    if not base: return None
    img = base[0]
    w, h = img.size
    scale = min(1.0, 1024.0 / max(w, h))
    w2, h2 = max(4, int(round(w * scale))), max(4, int(round(h * scale)))
    rgba = pixels(img, w2, h2)
    alpha = upstream_images(bsdf.inputs['Alpha'])
    if alpha:
        a_img, sock = alpha[0]
        a = pixels(a_img, w2, h2)
        # the colour output of the base image itself (wired as non-colour data): its own alpha channel is the cut-out
        same = stem(a_img.filepath or a_img.name) == stem(img.filepath or img.name) and a[..., 3].min() < 0.5
        rgba[..., 3] = a[..., 3] if sock == 'Alpha' or same else a[..., 0]
        alpha = [(a_img, 'Alpha' if sock == 'Alpha' or same else 'Color')]
    else:
        rgba[..., 3] = 1.0
    cut = rgba[..., 3] >= 0.5
    coverage = float(cut.mean())
    if coverage >= 0.97 and max(w2, h2) > 512 and w2 % 2 == 0 and h2 % 2 == 0:   # bark: 512 px is plenty
        rgba = rgba.reshape(h2 // 2, 2, w2 // 2, 2, 4).mean(axis=(1, 3))
        h2, w2 = h2 // 2, w2 // 2
        cut = rgba[..., 3] >= 0.5
    mean = rgba[cut][:, :3].mean(axis=0).tolist() if cut.any() else [0.5, 0.5, 0.5]
    name = f'{tree_id}_{re.sub(r"[^A-Za-z0-9_-]+", "_", mat.name)}.png'
    out = bpy.data.images.new(name, w2, h2, alpha=True)
    out.pixels[:] = rgba[::-1].reshape(-1).tolist()
    out.filepath_raw = os.path.join(tree_dir, name)
    out.file_format = 'PNG'
    out.save()
    bpy.data.images.remove(out)
    return dict(texture=name, size=[w2, h2], mean=[round(x, 4) for x in mean], coverage=round(coverage, 4), image=img, alpha=alpha)

def joined_copy(names):
    """One new mesh object: the named objects (and their mesh children) with their world transforms applied."""
    meshes = []
    for n in names:
        o = bpy.data.objects[n]
        meshes += [m for m in [o] + list(o.children_recursive) if m.type == 'MESH']
    deps = bpy.context.evaluated_depsgraph_get()
    import bmesh
    bm = bmesh.new()
    mats = []
    for m in meshes:
        me = bpy.data.meshes.new_from_object(m.evaluated_get(deps))
        me.transform(m.matrix_world)
        remap = []
        for s in m.material_slots:
            if s.material not in mats: mats.append(s.material)
            remap.append(mats.index(s.material))
        for p in me.polygons:
            p.material_index = remap[p.material_index] if p.material_index < len(remap) else 0
        bm.from_mesh(me)
        bpy.data.meshes.remove(me)
    me = bpy.data.meshes.new('tree')
    bm.to_mesh(me)
    bm.free()
    for m in mats: me.materials.append(m)
    obj = bpy.data.objects.new('tree', me)
    bpy.context.scene.collection.objects.link(obj)
    return obj

def normalise(obj, frame=None):
    """Move the trunk's foot to the origin and scale to 1 unit tall (the frame of `frame`'s (offset, scale) when given)."""
    v = np.array([x.co[:] for x in obj.data.vertices])
    if frame is None:
        zmin, zmax = v[:, 2].min(), v[:, 2].max()
        foot = v[v[:, 2] < zmin + 0.03 * (zmax - zmin)]
        frame = (Vector((foot[:, 0].mean(), foot[:, 1].mean(), zmin)), 1.0 / (zmax - zmin))
    off, s = frame
    obj.data.transform(Matrix.Scale(s, 4) @ Matrix.Translation(-off))
    return frame

def filled(obj, foliage_names, factor):
    """Fuller foliage: each leaf card (a connected island of foliage faces) scaled by `factor` about its own centre, so the
    cut-out leaves overlap where the crown showed gaps; an island larger than a fifth of the tree is scaled face by face."""
    if factor == 1.0: return
    import bmesh
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    fol_idx = {k for k, m in enumerate(obj.data.materials) if m and m.name in foliage_names}
    faces = [f for f in bm.faces if f.material_index in fol_idx]
    seen = set()
    islands = []
    for f in faces:
        if f.index in seen: continue
        stack, island = [f], []
        seen.add(f.index)
        while stack:
            g = stack.pop()
            island.append(g)
            for e in g.edges:
                for h in e.link_faces:
                    if h.index not in seen and h.material_index in fol_idx:
                        seen.add(h.index)
                        stack.append(h)
        islands.append(island)
    large = []
    for island in islands:
        verts = {v for g in island for v in g.verts}
        co = np.array([v.co[:] for v in verts])
        if (co.max(0) - co.min(0)).max() > 0.2:
            large += island
            continue
        centre = Vector(co.mean(0))
        for v in verts: v.co = centre + (v.co - centre) * factor
    if large:
        bmesh.ops.split_edges(bm, edges=list({e for g in large for e in g.edges}))
        for g in large:
            centre = g.calc_center_median()
            for v in g.verts: v.co = centre + (v.co - centre) * factor
    bm.to_mesh(obj.data)
    bm.free()
    obj.data.update()

def decimated(obj, tris):
    obj.data.calc_loop_triangles()
    n = len(obj.data.loop_triangles)
    if n > tris:
        mod = obj.modifiers.new('decimate', 'DECIMATE')
        mod.ratio = tris / n
        mod.use_collapse_triangulate = True
        bpy.context.view_layer.objects.active = obj
        bpy.ops.object.select_all(action='DESELECT')
        obj.select_set(True)
        bpy.ops.object.modifier_apply(modifier=mod.name)
    obj.data.calc_loop_triangles()
    return len(obj.data.loop_triangles)

def export(obj, path):
    bpy.ops.object.select_all(action='DESELECT')
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    bpy.ops.export_scene.gltf(filepath=path, use_selection=True, export_format='GLB', export_image_format='NONE',
                              export_yup=True, export_apply=True, export_normals=True, export_texcoords=True,
                              export_materials='EXPORT')

def flat_material(mat, info, mode, foliage):
    """An unlit copy of the material, cut out by its alpha: its base colour (mode 'color'), its world normal as colour
    ('normal') or white for foliage, black for bark ('mask')."""
    normal_pass = mode == 'normal'
    m = bpy.data.materials.new(mat.name + '_' + mode)
    m.use_nodes = True
    nt = m.node_tree
    nt.nodes.clear()
    outn = nt.nodes.new('ShaderNodeOutputMaterial')
    emit = nt.nodes.new('ShaderNodeEmission')
    clear = nt.nodes.new('ShaderNodeBsdfTransparent')
    mix = nt.nodes.new('ShaderNodeMixShader')
    uv = nt.nodes.new('ShaderNodeUVMap')
    alpha_val = None
    if info:
        tex = nt.nodes.new('ShaderNodeTexImage')
        tex.image = info['image']
        nt.links.new(uv.outputs['UV'], tex.inputs['Vector'])
        if mode == 'color': nt.links.new(tex.outputs['Color'], emit.inputs['Color'])
        if info['alpha']:
            a_img, sock = info['alpha'][0]
            at = nt.nodes.new('ShaderNodeTexImage')
            at.image = a_img
            nt.links.new(uv.outputs['UV'], at.inputs['Vector'])
            alpha_val = at.outputs['Alpha' if sock == 'Alpha' else 'Color']
    if mode == 'mask':
        emit.inputs['Color'].default_value = (1, 1, 1, 1) if foliage else (0, 0, 0, 1)
    if normal_pass:
        geo = nt.nodes.new('ShaderNodeNewGeometry')
        flip = nt.nodes.new('ShaderNodeVectorMath'); flip.operation = 'SCALE'
        sign = nt.nodes.new('ShaderNodeMath'); sign.operation = 'MULTIPLY_ADD'
        sign.inputs[1].default_value = -2.0; sign.inputs[2].default_value = 1.0
        nt.links.new(geo.outputs['Backfacing'], sign.inputs[0])
        nt.links.new(geo.outputs['Normal'], flip.inputs[0])
        nt.links.new(sign.outputs[0], flip.inputs['Scale'])
        enc = nt.nodes.new('ShaderNodeVectorMath'); enc.operation = 'MULTIPLY_ADD'
        enc.inputs[1].default_value = (0.5, 0.5, 0.5); enc.inputs[2].default_value = (0.5, 0.5, 0.5)
        nt.links.new(flip.outputs[0], enc.inputs[0])
        nt.links.new(enc.outputs[0], emit.inputs['Color'])
    if alpha_val is not None:
        gt = nt.nodes.new('ShaderNodeMath'); gt.operation = 'GREATER_THAN'; gt.inputs[1].default_value = 0.5
        nt.links.new(alpha_val, gt.inputs[0])
        nt.links.new(gt.outputs[0], mix.inputs['Fac'])
    else:
        mix.inputs['Fac'].default_value = 1.0
    nt.links.new(clear.outputs[0], mix.inputs[1])
    nt.links.new(emit.outputs[0], mix.inputs[2])
    nt.links.new(mix.outputs[0], outn.inputs['Surface'])
    return m

VIEWS, TILE, GRID = 8, 256, (4, 2)

def impostor(obj, infos, foliage_names, tree_dir, size, bottom):
    """8 orthographic views round the trunk (view k from the direction (sin a, 0, cos a) in the GLB's frame, a = k * 45
    degrees), colour and normal, as 4 x 2 atlases; the normal atlas's alpha is the foliage mask (255 foliage, 0 bark)."""
    scene = bpy.context.scene
    scene.render.engine = 'CYCLES'
    scene.cycles.device = 'CPU'
    scene.cycles.samples = 24
    scene.cycles.use_denoising = False
    scene.cycles.transparent_max_bounces = 64
    scene.cycles.max_bounces = 0
    scene.render.film_transparent = True
    scene.render.resolution_x = scene.render.resolution_y = TILE
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'PNG'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '8'
    if scene.world is None: scene.world = bpy.data.worlds.new('w')
    scene.world.use_nodes = True
    bg = scene.world.node_tree.nodes.get('Background')
    if bg: bg.inputs['Strength'].default_value = 0.0
    for o in scene.objects: o.hide_render = o is not obj
    cam = bpy.data.objects.new('impostor_cam', bpy.data.cameras.new('impostor_cam'))
    scene.collection.objects.link(cam)
    scene.camera = cam
    cam.data.type = 'ORTHO'
    cam.data.ortho_scale = size
    original = [s.material for s in obj.material_slots]
    atlases = {}
    for mode in ('color', 'normal', 'mask'):
        normal_pass = mode == 'normal'
        scene.view_settings.view_transform = 'Standard' if mode == 'color' else 'Raw'
        scene.view_settings.look = 'None'
        for k, m in enumerate(original):
            obj.material_slots[k].material = flat_material(m, infos.get(m.name), mode, m.name in foliage_names)
        atlas = np.zeros((TILE * GRID[1], TILE * GRID[0], 4), np.uint8)
        for k in range(VIEWS):
            a = math.radians(45 * k)
            centre = Vector((0, 0, bottom + size / 2))
            cam.location = centre + Vector((math.sin(a), -math.cos(a), 0)) * 10
            cam.rotation_euler = (centre - cam.location).to_track_quat('-Z', 'Y').to_euler()
            path = os.path.join(tree_dir, f'_view{k}.png')
            scene.render.filepath = path
            bpy.ops.render.render(write_still=True)
            im = bpy.data.images.load(path)
            px = np.array(im.pixels[:], dtype=np.float32).reshape(TILE, TILE, 4)[::-1]
            bpy.data.images.remove(im)
            os.remove(path)
            if normal_pass:   # Blender (x, y, z) -> the GLB's (x, z, -y)
                n = px[..., :3] * 2 - 1
                n = np.stack([n[..., 0], n[..., 2], -n[..., 1]], axis=-1)
                px[..., :3] = n * 0.5 + 0.5
            gx, gy = k % GRID[0], k // GRID[0]
            atlas[gy * TILE:(gy + 1) * TILE, gx * TILE:(gx + 1) * TILE] = np.clip(px * 255 + 0.5, 0, 255).astype(np.uint8)
        atlases[mode] = atlas
        for k, m in enumerate(original):
            tmp = obj.material_slots[k].material
            obj.material_slots[k].material = m
            bpy.data.materials.remove(tmp)
    bpy.data.objects.remove(cam)
    return atlases

def save_png(arr, path):
    h, w = arr.shape[:2]
    img = bpy.data.images.new(os.path.basename(path), w, h, alpha=True)
    img.pixels[:] = (arr[::-1].astype(np.float32) / 255).reshape(-1).tolist()
    img.filepath_raw = path
    img.file_format = 'PNG'
    img.save()
    bpy.data.images.remove(img)

for t in job['trees']:
    tree_dir = os.path.join(out_root, t['id'])
    os.makedirs(tree_dir, exist_ok=True)
    lod0 = joined_copy(t['object'])
    frame = normalise(lod0)
    infos = {}
    for m in lod0.data.materials:
        if m and m.name not in infos:
            r = material_texture(m, tree_dir, t['id'])
            if r: infos[m.name] = r
    # foliage: cut-out textures, but never a bark (some bark textures carry alpha)
    foliage_names = {n for n, i in infos.items() if i['coverage'] < 0.97 and not re.search(r'bark|wood|trunk', n, re.I)
                     and n not in t.get('bark', [])}
    fill = float(t.get('foliage_fill', 1.0))
    filled(lod0, foliage_names, fill)
    tris0 = decimated(lod0, t['lod0_tris'])
    if t.get('lod1_object'):
        lod1 = joined_copy([t['lod1_object']])
        normalise(lod1, frame)
    else:
        lod1 = joined_copy(t['object'])
        normalise(lod1, frame)
    filled(lod1, foliage_names, fill)
    tris1 = decimated(lod1, t['lod1_tris'])
    v = np.array([x.co[:] for x in lod0.data.vertices])
    radius = float(np.sqrt(v[:, 0] ** 2 + v[:, 1] ** 2).max())
    # the crown: the vertices of the foliage materials (cut-out textures), else all
    fol_idx = {k for k, m in enumerate(lod0.data.materials) if m and m.name in foliage_names}
    fol = [lod0.data.vertices[i].co.z for p in lod0.data.polygons if p.material_index in fol_idx for i in p.vertices]
    crown_bottom = float(np.percentile(fol, 3)) if fol else 0.3
    size = max(1.0, 2 * radius) * 1.04
    bottom = -0.02
    export(lod0, os.path.join(tree_dir, 'lod0.glb'))
    export(lod1, os.path.join(tree_dir, 'lod1.glb'))
    atl = impostor(lod0, infos, foliage_names, tree_dir, size, bottom)
    atl['normal'][..., 3] = np.where(atl['color'][..., 3] > 0, atl['mask'][..., 0], 0)
    save_png(atl['color'], os.path.join(tree_dir, 'impostor_color.png'))
    save_png(atl['normal'], os.path.join(tree_dir, 'impostor_normal.png'))
    materials = {n: dict(texture=i['texture'], size=i['size'], mean=i['mean'], coverage=i['coverage'],
                         foliage=n in foliage_names) for n, i in infos.items()}
    json.dump(dict(id=t['id'], object=t['object'], lod_tris=[tris0, tris1], radius=round(radius, 4),
                   crown_bottom=round(crown_bottom, 4), materials=materials,
                   impostor=dict(color='impostor_color.png', normal='impostor_normal.png', views=VIEWS, grid=list(GRID),
                                 tile=TILE, size=round(size, 4), bottom=bottom)),
              open(os.path.join(tree_dir, 'tree.json'), 'w'), indent=1)
    bpy.data.objects.remove(lod0)
    bpy.data.objects.remove(lod1)
    print('TREE', t['id'], tris0, tris1, flush=True)
