"""tools/rebuild/export_v2.py -- the rebuilt stretch for a modern real-time renderer (the remastered world's WebGPU renderer).

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/export_v2.py -- BLEND OUT_DIR [--steps ...]
    steps (default all, in this order): gi sky probes fog gltf parity
    parity: the parity judge's part A on what was written (tools/parity/run.sh --geom-only: the geometry against the game's own track
            data, report in OUT_DIR/parity/report.md); it reads the export only, and a failure is printed, not raised (the export stays)
    --threads N (default 4)  --gi-size N (default 4096)  --gi-samples N (default 128)

From the scene build.py saved (BLEND), into OUT_DIR:
  track4_stretch.gltf (+ .bin, textures/)  glTF 2.0: full PBR materials as Blender has them (base colour, metallic-roughness, normal
        maps; emissive with KHR_materials_emissive_strength at the Cycles strengths), every light as KHR_lights_punctual (lamps, shop
        and door spill, billboard floods; area lights become spots of the same power and aim; physical units, the exporter's 'SPEC'
        conversion), the alpha cut-out decals as alphaMode MASK. The static meshes carry the GI lightmap uv as TEXCOORD_1, and their
        materials name it in extras.rhle_lightmap {texCoord: 1, rgbm: [...], exr: ...}
  gi/  the diffuse light the renderer does not compute (step_gi): irradiance, less the punctual lights' direct light: gi.exr (float)
        and gi_rgbm_<k>.png (2 x 2 tiles, RGBM: rgb * a * 16, linear)
  sky/sky.exr  the night sky (its gradient and the low clouds lit from below), equirectangular, 2048 x 1024, HDR
  probes/probe_<n>.exr and probes.json  reflection probes at street level along the stretch, equirectangular HDR (lit scene, no fog)
  fog.json  the height fog of the stills: density at street level and at the top, the height range, colour, anisotropy
Coordinates: as common.py (glTF y up, metres, origin the layout's origin; game feet: x = ox - X / 0.3048, y = oy + Y / 0.3048,
z = oz + Z / 0.3048).
"""
import json
import math
import os
import sys

import bpy
import numpy as np
from mathutils import Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import common as C  # noqa: E402
import build_bake as BB  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:]
BLEND, OUT = argv[0], argv[1]


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


STEPS = opt('--steps', 'gi,sky,probes,fog,gltf,parity').split(',')
THREADS = int(opt('--threads', '4'))
L = C.load_layout()
S = C.Space(L)
os.makedirs(OUT, exist_ok=True)
STATIC = ('ground', 'road_marks', 'buildings', 'street', 'furniture', 'overhead')


def cycles(samples):
    sc = bpy.context.scene
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = THREADS
    sc.cycles.samples = samples
    sc.cycles.use_denoising = True
    return sc


def fog_object():
    return next((o for o in bpy.data.objects if o.get('still_only')), None)


def step_fog():
    f = fog_object()
    out = {'note': 'the height fog of the Blender stills (build.py build_world): a box over the stretch; density falls linearly with height'}
    if f:
        nt = f.data.materials[0].node_tree
        vol = next(n for n in nt.nodes if n.type == 'PRINCIPLED_VOLUME')
        mr = next(n for n in nt.nodes if n.type == 'MAP_RANGE')
        z0, half = f.location.z, f.scale.z
        out.update({
            'density_per_m_at_bottom': mr.inputs['To Min'].default_value, 'density_per_m_at_top': mr.inputs['To Max'].default_value,
            'bottom_height_m': z0 - half * 0.6, 'top_height_m': z0 + half * 0.6, 'box_min_z_m': z0 - half, 'box_max_z_m': z0 + half,
            'colour_linear': list(vol.inputs['Color'].default_value)[:3], 'anisotropy': vol.inputs['Anisotropy'].default_value,
            'heights': 'Blender z (metres above the layout origin; glTF y)'})
    json.dump(out, open(os.path.join(OUT, 'fog.json'), 'w'), indent=1)


def pano(name, loc, size, samples, objects=True):
    sc = cycles(samples)
    cd = bpy.data.cameras.new(name)
    cd.type = 'PANO'
    try:
        cd.panorama_type = 'EQUIRECTANGULAR'
    except AttributeError:
        cd.cycles.panorama_type = 'EQUIRECTANGULAR'
    cam = bpy.data.objects.new(name, cd)
    sc.collection.objects.link(cam)
    cam.location = loc
    cam.rotation_euler = (math.radians(90), 0, 0)
    sc.camera = cam
    hidden = []
    for o in bpy.data.objects:
        if o.type in ('MESH', 'CURVE') and (not objects or o.get('still_only')) and not o.hide_render:
            o.hide_render = True
            hidden.append(o)
    sc.render.resolution_x, sc.render.resolution_y = size
    sc.render.image_settings.file_format = 'OPEN_EXR'
    sc.render.image_settings.color_depth = '16'
    sc.view_settings.view_transform = 'Standard'
    sc.view_settings.exposure = 0
    return sc, cam, hidden


def step_sky():
    os.makedirs(os.path.join(OUT, 'sky'), exist_ok=True)
    c = Vector(S.b(C.station_at(L, 700)['centre'])) + Vector((0, 0, 2))
    sc, cam, hidden = pano('sky', c, (2048, 1024), 16, objects=False)
    sc.render.filepath = os.path.join(OUT, 'sky', 'sky.exr')
    bpy.ops.render.render(write_still=True)
    for o in hidden:
        o.hide_render = False


def step_probes():
    os.makedirs(os.path.join(OUT, 'probes'), exist_ok=True)
    probes = []
    for k, sv in enumerate((60, 420, 760, 1100, 1380)):
        st = C.station_at(L, sv)
        p = Vector(S.b(st['centre'])) + Vector((0, 0, 2.0))
        sc, cam, hidden = pano(f'probe_{k}', p, (1024, 512), 48)
        sc.render.filepath = os.path.join(OUT, 'probes', f'probe_{k}.exr')
        bpy.ops.render.render(write_still=True)
        for o in hidden:
            o.hide_render = False
        probes.append({'file': f'probe_{k}.exr', 'position_gltf_m': [p.x, p.z, -p.y], 'arc_length_ft': sv,
                       'influence_radius_m': 70, 'projection': 'equirectangular, +Z (glTF -Y... see README) at the image centre'})
    json.dump({'probes': probes}, open(os.path.join(OUT, 'probes', 'probes.json'), 'w'), indent=1)


def bake_diffuse(st, size, passes, name):
    img = bpy.data.images.new(name, size, size, float_buffer=True, alpha=False)
    BB.bake_target(st, img)
    BB.select_only([st])
    bpy.ops.object.bake(type='DIFFUSE', pass_filter=passes, margin=6)
    return img


def step_gi():
    """the diffuse light the renderer does not compute itself, baked into the static meshes' lightmap uv: everything but the direct
    light of the punctual lights (the lamps, the shop and door spill, the moon: KHR_lights_punctual, the renderer's own): the night
    sky's and every lit surface's (signs, shop interiors, windows, bulbs) light, and every bounce of all of it. Two bakes summed: the
    indirect light with every light on, and the direct light with the light objects off (the sky and the emissive surfaces only).
    The renderer uses it in place of its sky ambient where a material has it."""
    sc = cycles(int(opt('--gi-samples', '128')))
    sc.cycles.max_bounces = 4
    f = fog_object()
    if f:
        f.hide_render = True
    statics = [bpy.data.objects[n] for n in STATIC if n in bpy.data.objects]
    BB.select_only(statics)
    bpy.ops.object.join()
    st = bpy.context.view_layer.objects.active
    st.name = 'static'
    size = int(opt('--gi-size', '4096'))
    BB.lightmap_uv(st, size)
    ind = bake_diffuse(st, size, {'INDIRECT'}, 'gi_indirect')
    lights = [o for o in bpy.data.objects if o.type == 'LIGHT' and not o.hide_render]
    for o in lights:
        o.hide_render = True
    sc.cycles.samples = max(16, int(opt('--gi-samples', '128')) // 2)
    dr = bake_diffuse(st, size, {'DIRECT'}, 'gi_direct_emissive')
    for o in lights:
        o.hide_render = False
    img = bpy.data.images.new('gi', size, size, float_buffer=True, alpha=False)
    a = np.array(ind.pixels[:], dtype=np.float32).reshape(-1, 4)
    b = np.array(dr.pixels[:], dtype=np.float32).reshape(-1, 4)
    a[:, :3] += b[:, :3]
    a[:, :3] *= math.pi   # Cycles' diffuse light is a white Lambertian surface's radiance (E / pi): stored as the irradiance E, which
    a[:, 3] = 1.0         # the renderer multiplies by base colour / pi
    img.pixels.foreach_set(a.ravel())
    try:
        BB.denoise(img, THREADS)
    except Exception as e:
        print('denoise failed:', e)
    d = os.path.join(OUT, 'gi')
    os.makedirs(d, exist_ok=True)
    img.filepath_raw = os.path.join(d, 'gi.exr')
    img.file_format = 'OPEN_EXR'
    img.save()
    w, h = img.size
    px = np.array(img.pixels[:], dtype=np.float32).reshape(h, w, 4)[::-1, :, :3]   # row 0 the top (as the PNG tiles)
    lum = px.max(2)
    print('gi: texels lit (> 1e-3) %.1f %%, median %.4f, p95 %.4f, p99.9 %.3f, max %.2f (RGBM range 16: %.3f %% clipped)' % (
        100 * (lum > 1e-3).mean(), np.median(lum), np.percentile(lum, 95), np.percentile(lum, 99.9), lum.max(), 100 * (lum > 16).mean()))
    v = np.clip(px / 16.0, 0, 1)
    m = np.clip(np.ceil(v.max(2) * 255) / 255, 1 / 255, 1)
    rgba = np.concatenate([v / m[..., None], m[..., None]], 2)
    T = w // 2
    for k in range(4):
        tile = rgba[(k // 2) * T:(k // 2 + 1) * T, (k % 2) * T:(k % 2 + 1) * T][::-1]
        o = bpy.data.images.new(f'gi_rgbm_{k}', T, T, alpha=True)
        o.colorspace_settings.name = 'Non-Color'
        o.alpha_mode = 'STRAIGHT'
        o.pixels.foreach_set(tile.ravel())
        o.filepath_raw = os.path.join(d, f'gi_rgbm_{k}.png')
        o.file_format = 'PNG'
        o.save()
    for im in (ind, dr):
        bpy.data.images.remove(im)
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'stretch_gi.blend'))


def lightmap_hook():
    """the exporter writes a uv set only when a texture uses it: each lightmapped material gets a placeholder occlusion texture on the
    'lightmap' uv (turned into extras.rhle_lightmap after the export)"""
    ph = bpy.data.images.new('rhle_lightmap_placeholder', 4, 4)
    ph.filepath_raw = os.path.join(OUT, 'rhle_lightmap_placeholder.png')
    ph.file_format = 'PNG'
    ph.save()
    grp = bpy.data.node_groups.get('glTF Material Output') or bpy.data.node_groups.new('glTF Material Output', 'ShaderNodeTree')
    if not any(i.name == 'Occlusion' for i in grp.interface.items_tree):
        grp.interface.new_socket('Occlusion', in_out='INPUT', socket_type='NodeSocketFloat')
    st = bpy.data.objects.get('static')
    if not st:
        return
    for slot in st.material_slots:
        nt = slot.material.node_tree
        for n in list(nt.nodes):
            if n.name in ('lightmap_target', 'lightmap_uv'):
                nt.nodes.remove(n)
        g = nt.nodes.new('ShaderNodeGroup')
        g.node_tree = grp
        t = nt.nodes.new('ShaderNodeTexImage')
        t.image = ph
        uv = nt.nodes.new('ShaderNodeUVMap')
        uv.uv_map = 'lightmap'
        nt.links.new(uv.outputs['UV'], t.inputs['Vector'])
        nt.links.new(t.outputs['Color'], g.inputs['Occlusion'])
        slot.material['rhle_lightmapped'] = 1


def area_to_spot():
    for o in bpy.data.objects:
        if o.type == 'LIGHT' and o.data.type == 'AREA':
            d = o.data
            sp = bpy.data.lights.new(o.name + '_spot', 'SPOT')
            sp.energy, sp.color = d.energy, d.color
            sp.spot_size = math.radians(150)
            sp.spot_blend = 0.8
            o.data = sp


def step_gltf():
    gi_blend = os.path.join(OUT, 'stretch_gi.blend')
    if os.path.exists(gi_blend):
        bpy.ops.wm.open_mainfile(filepath=gi_blend, load_ui=False)
    f = fog_object()
    if f:
        bpy.data.objects.remove(f)
    for o in list(bpy.data.objects):
        if o.name.startswith('tpl_') or o.type == 'CAMERA':
            bpy.data.objects.remove(o)
    area_to_spot()
    lightmap_hook()
    path = os.path.join(OUT, 'track4_stretch.gltf')
    bpy.ops.object.select_all(action='SELECT')
    kw = dict(filepath=path, export_format='GLTF_SEPARATE', export_texture_dir='textures', use_selection=False, export_texcoords=True,
              export_normals=True, export_tangents=True, export_vertex_color='ACTIVE', export_extras=True, export_lights=True,
              export_yup=True, export_apply=True, export_materials='EXPORT', export_image_format='AUTO')
    try:
        bpy.ops.export_scene.gltf(export_import_convert_lighting_mode='SPEC', **kw)
    except TypeError:
        bpy.ops.export_scene.gltf(**kw)
    # the placeholder occlusion -> extras.rhle_lightmap; cut-outs -> MASK
    j = json.load(open(path))
    gi = {'texCoord': 1, 'rgbm': [f'gi/gi_rgbm_{k}.png' for k in range(4)], 'rgbm_range': 16.0,
          'tiles': '2 x 2, row major, tile 0 at uv (0, 0)..(0.5, 0.5) in glTF uv (v down)', 'exr': 'gi/gi.exr',
          'meaning': 'irradiance E (W/m2, linear) less the punctual lights\' direct light: the sky, every emissive surface, every bounce; '
                     'diffuse radiance = base colour / pi * E (the punctual lights\' direct light is the renderer\'s own)'}
    ph_img = next((i for i, im in enumerate(j.get('images', [])) if 'rhle_lightmap_placeholder' in im.get('uri', '') or im.get('name') == 'rhle_lightmap_placeholder'), None)
    for m in j.get('materials', []):
        occ = m.get('occlusionTexture')
        if occ is not None and ph_img is not None and j['textures'][occ['index']]['source'] == ph_img:
            del m['occlusionTexture']
            m.setdefault('extras', {})['rhle_lightmap'] = gi
        if m['name'].startswith('cut_') or m['name'] == 'road_puddle':
            m['alphaMode'] = 'MASK'
            m['alphaCutoff'] = 0.5
    json.dump(j, open(path, 'w'), indent=1)
    n_lights = len(j.get('extensions', {}).get('KHR_lights_punctual', {}).get('lights', []))
    print('gltf', path, 'meshes', len(j.get('meshes', [])), 'materials', len(j.get('materials', [])), 'lights', n_lights)


def step_parity():
    import subprocess
    run = os.path.join(C.ROOT, 'tools', 'parity', 'run.sh')
    r = subprocess.run([run, '--geom-only', '--export', OUT, '--out', os.path.join(OUT, 'parity')])
    print('parity (part A):', 'pass' if r.returncode == 0 else 'FAIL', '->', os.path.join(OUT, 'parity', 'report.md'))


def main():
    bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
    if 'fog' in STEPS:
        step_fog()
    if 'sky' in STEPS:
        step_sky()
    if 'probes' in STEPS:
        bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
        step_probes()
    if 'gi' in STEPS:
        bpy.ops.wm.open_mainfile(filepath=BLEND, load_ui=False)
        step_gi()
    if 'gltf' in STEPS:
        step_gltf()
    if 'parity' in STEPS:
        step_parity()


main()
