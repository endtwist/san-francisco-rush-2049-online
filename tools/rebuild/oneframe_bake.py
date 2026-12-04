"""tools/rebuild/oneframe_bake.py -- the rebuilt stretch's light baked for render2 (for oneframe_export.py, inside Blender).

v2b's lighting (the street lamps, their sleeves, the board, the facades' light-linked lights, the lit rooms' glow, the moon and the
night sky, every bounce) baked in Cycles into one lightmap of the stretch's static surfaces:
  1. a second uv set 'LM' over every baked object (Smart UV Project per object, the islands scaled to one texel density across the
     stretch and packed into one atlas together); a road's paint decal takes its road's (the same triangles);
  2. Cycles bakes their diffuse light (direct and indirect, without the surface's colour) into the atlas, on the GPU;
  3. the atlas, times pi (render2 multiplies by albedo / pi), as RGBM (rgb * a * 16) in 2 x 2 tiles: lightmap_<k>.png, the tiles
     render2.json's "lightmap" lists (render2/src/r2_assets.c), on TEXCOORD_1 (the 'LM' set, after 'UVX');
  4. the baked objects' materials flagged extras.rhle_lightmap (render2: their diffuse from the lightmap; the punctual lights and the
     moon add only their specular: scene.wgsl). A material also used by an unbaked object stays unflagged (it would sample the atlas's
     corner): those objects are lit by render2's lights as before.
Not baked (render2 lights them as it lights the cars): the grass cards, the trees, the lamps.
"""
import math
import os

import bpy
import numpy as np

SKIP = ('of_grasscards_', 'of_tree_', 'lamp_', 'of_lamp', 'of_tracks_', 'of_fenceposts_')
# the facades' small parts (frames, mullions, sills, ledges, trim): thousands of slivers a texel or less across at the stretch's
# density; render2 lights them (no lightmap texels: their 'LM' at the atlas's corner, their materials unflagged)
DETAIL = ('_frame', '_ledge', '_trim', '_garage', '_door')


def detail(m):
    return m is not None and any(m.name.endswith(d) for d in DETAIL)


def baked(o):
    return o.type == 'MESH' and not o.hide_render and not o.name.startswith(SKIP) and len(o.data.polygons) > 0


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


def lightmap_uvs(obs):
    """'LM' on every object (after its 'UVX'): its coincident corners welded first (the pieces are triangle soups and the facades'
    wall cells quads of their own: unwelded, every one an island, thousands of slivers), Smart UV Project, the islands' scale averaged
    and packed into one atlas together"""
    vl = bpy.context.view_layer
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
    vl.objects.active = obs[0]
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.mesh.remove_doubles(threshold=0.0005)
    bpy.ops.object.mode_set(mode='OBJECT')
    for o in obs:
        me = o.data
        lm = me.uv_layers.get('LM') or me.uv_layers.new(name='LM')
        lm.data.foreach_set('uv', np.zeros(len(lm.data) * 2, np.float32))
        me.uv_layers.active = lm
        for p in me.polygons:
            m = o.material_slots[p.material_index].material if p.material_index < len(o.material_slots) else None
            p.select = not detail(m)
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
    vl.objects.active = obs[0]
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.uv.smart_project(angle_limit=math.radians(60), island_margin=0.0, area_weight=0.0, correct_aspect=True, scale_to_bounds=False)
    bpy.ops.uv.select_all(action='SELECT')
    bpy.ops.uv.average_islands_scale()
    bpy.ops.uv.pack_islands(rotate=True, margin=0.0006)
    bpy.ops.object.mode_set(mode='OBJECT')


def copy_lm(dst, src):
    """a decal's 'LM' from its road (the same triangles in the same order)"""
    s = src.data.uv_layers.get('LM')
    if s is None or len(src.data.loops) != len(dst.data.loops):
        return False
    d = dst.data.uv_layers.get('LM') or dst.data.uv_layers.new(name='LM')
    a = np.empty(len(s.data) * 2, np.float32)
    s.data.foreach_get('uv', a)
    d.data.foreach_set('uv', a)
    return True


def denoise(rgb, mask, passes=2):
    """the bake's sample noise smoothed within the baked texels only (a normalised 3 x 3 binomial blur, twice: the empty texels
    around the islands neither give nor take)"""
    k = np.array([1.0, 2.0, 1.0])
    w = mask.astype(np.float32)
    acc = rgb * w[..., None]
    for _ in range(passes):
        for ax in (0, 1):
            acc = sum(np.roll(acc, d, ax) * c for d, c in zip((-1, 0, 1), k))
            w = sum(np.roll(w, d, ax) * c for d, c in zip((-1, 0, 1), k))
    out = acc / np.maximum(w, 1e-6)[..., None]
    return np.where(mask[..., None], out, rgb)


def bake(col, out_dir, size=4096, samples=512, margin=8, keep=None):
    """-> the lightmap's tile files (relative to out_dir) and the flagged materials' names"""
    sc = bpy.context.scene
    obs = [o for o in col.objects if baked(o)]
    dg = bpy.context.evaluated_depsgraph_get()
    for o in obs:   # (a modifier's faces (the kerb's bevel) need their own lightmap texels: applied first)
        if o.modifiers:
            me = bpy.data.meshes.new_from_object(o.evaluated_get(dg))
            o.modifiers.clear()
            o.data = me
    decals = [o for o in obs if o.name.startswith('of_paint_')]
    main = [o for o in obs if o not in decals]
    # (one mesh shared by two objects: baked once, both read it)
    seen, uniq = set(), []
    for o in main:
        if o.data.name not in seen:
            seen.add(o.data.name)
            uniq.append(o)
    lightmap_uvs(uniq)
    obs = [o for o in obs if len(o.data.polygons) > 0]   # (a piece welded to nothing)
    for d in decals:
        road = bpy.data.objects.get('of_' + d.name[len('of_paint_'):])
        if road is None or not copy_lm(d, road):
            obs.remove(d)
    for o in obs:   # (the exporter writes the sets in order: 'UVX' TEXCOORD_0, 'LM' TEXCOORD_1)
        uvx = o.data.uv_layers.get('UVX')
        if uvx is not None:
            o.data.uv_layers.active = o.data.uv_layers['LM']
    img = bpy.data.images.new('of_lightmap', size, size, alpha=True, float_buffer=True)
    img.colorspace_settings.name = 'Non-Color'
    img.generated_color = (0, 0, 0, 0)   # (alpha 0 off the islands: the denoise's mask)
    added = []
    for m in {s.material for o in obs for s in o.material_slots if s.material}:
        nt = m.node_tree
        t = nt.nodes.new('ShaderNodeTexImage')
        t.image = img
        nt.nodes.active = t
        added.append((nt, t))
    sc.render.engine = 'CYCLES'
    dev = gpu()
    sc.cycles.device = 'GPU' if dev != 'CPU' else 'CPU'
    sc.cycles.samples = samples
    sc.render.bake.margin = margin
    sc.render.bake.use_clear = True
    sc.render.bake.target = 'IMAGE_TEXTURES'
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = obs[0]
    print('BAKE', len(obs), 'objects', len(added), 'materials', size, 'px', samples, 'samples on', dev, flush=True)
    bpy.ops.object.bake(type='DIFFUSE', pass_filter={'DIRECT', 'INDIRECT'}, margin=margin, use_clear=True)
    for nt, t in added:
        nt.nodes.remove(t)
    for o in obs:
        o.data.uv_layers.active = o.data.uv_layers.get('UVX') or o.data.uv_layers.active
    px = np.empty(size * size * 4, np.float32)
    img.pixels.foreach_get(px)
    px = px.reshape(size, size, 4)[::-1]
    px = denoise(px[..., :3], px[..., 3] > 0.5) * math.pi     # row 0 the top; render2: albedo / pi x this
    if keep:
        np.save(keep, px.astype(np.float16))
    # RGBM, range 16
    m = np.clip(px.max(-1) / 16.0, 1 / 255.0, 1.0)
    m = np.ceil(m * 255.0) / 255.0
    rgb = np.clip(px / (m[..., None] * 16.0), 0, 1)
    rgbm = np.concatenate([rgb, m[..., None]], -1)
    T = size // 2
    files = []
    for k in range(4):
        y0, x0 = (k // 2) * T, (k % 2) * T
        tile = rgbm[y0:y0 + T, x0:x0 + T]
        name = f'lightmap_{k}'
        ti = bpy.data.images.new(name, T, T, alpha=True)
        ti.colorspace_settings.name = 'Non-Color'
        ti.alpha_mode = 'STRAIGHT'
        ti.pixels.foreach_set(np.ascontiguousarray(tile[::-1]).astype(np.float32).ravel())
        ti.filepath_raw = os.path.join(out_dir, name + '.png')
        ti.file_format = 'PNG'
        ti.save()
        files.append(name + '.png')
    # the materials render2 reads the lightmap for: those of baked objects only
    used_by_baked = {s.material.name for o in obs for s in o.material_slots if s.material and not detail(s.material)}
    used_elsewhere = {s.material.name for o in col.objects if o.type == 'MESH' and not o.hide_render and o not in obs
                      for s in o.material_slots if s.material}
    flagged = sorted(used_by_baked - used_elsewhere)
    for n in flagged:
        bpy.data.materials[n]['rhle_lightmap'] = 1
    lum = px @ np.array([0.2126, 0.7152, 0.0722])
    print('BAKED lightmap', size, 'mean', float(lum.mean()), 'p99', float(np.percentile(lum, 99)), 'flagged', len(flagged),
          'of', len(used_by_baked), 'materials', flush=True)
    return files, flagged
