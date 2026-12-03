"""Blender: the N64 UI models with their N64 textures beside the smooth models (ui_meshes.py) with the new pieces, unlit as
the game draws them, straight on (as the menus show them) and tilted (the outline and the rim).

  Blender --background --disable-autoexec --python-exit-code 1 --python preview.py -- N64_DIR SMOOTH_DIR PIECES_DIR OUT_DIR

N64_DIR is ui_models.py's output, SMOOTH_DIR ui_meshes.py's --json output, PIECES_DIR ui_pieces.py's (<record>.png in texel
order). Writes OUT_DIR/<MODEL>_<record>_{n64,new}_{front,tilt}.png.
"""
import json
import os
import sys

import bpy
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ui_common as U  # noqa: E402

n64_dir, smooth_dir, pieces_dir, out_dir = sys.argv[sys.argv.index('--') + 1:][:4]
os.makedirs(out_dir, exist_ok=True)
SHOW = {'AB_BUTTONG1': ('A1', 'B1'), 'BUTTON_S1G1': ('BUTTON', 'BUTTON_SELECT'), 'CURSORG1': ('CURSOR', 'CURSOR_B'),
        'ARROW_FGG1': ('ARROW_LRG_LR_FG',)}


def smooth_object(path, size):
    m = json.load(open(path))
    verts, faces, uvs = [], [], []
    for p in m['parts']:
        base = len(verts)
        verts += [U.to_blender(q) for q in p['positions']]
        uvs += [(st[0] / size[0], 1 - st[1] / size[1]) for st in p['st']]
        ix = p['indices']
        faces += [(base + ix[k], base + ix[k + 1], base + ix[k + 2]) for k in range(0, len(ix), 3)]
    me = bpy.data.meshes.new(m['name'])
    me.from_pydata(verts, [], faces)
    uv = me.uv_layers.new(name='UVMap')
    for loop in me.loops:
        uv.data[loop.index].uv = uvs[loop.vertex_index]
    me.polygons.foreach_set('use_smooth', [True] * len(me.polygons))
    ob = bpy.data.objects.new(m['name'], me)
    bpy.context.scene.collection.objects.link(ob)
    return ob


def textured(ob, image_path, closest):
    mat = bpy.data.materials.new('m')
    nt = mat.node_tree
    nt.nodes.clear()
    tex = nt.nodes.new('ShaderNodeTexImage')
    tex.image = bpy.data.images.load(image_path)
    tex.interpolation = 'Closest' if closest else 'Cubic'
    em = nt.nodes.new('ShaderNodeEmission')
    mix = nt.nodes.new('ShaderNodeMixShader')
    tr = nt.nodes.new('ShaderNodeBsdfTransparent')
    out = nt.nodes.new('ShaderNodeOutputMaterial')
    nt.links.new(tex.outputs['Color'], em.inputs['Color'])
    nt.links.new(tex.outputs['Alpha'], mix.inputs['Fac'])
    nt.links.new(tr.outputs['BSDF'], mix.inputs[1])
    nt.links.new(em.outputs['Emission'], mix.inputs[2])
    nt.links.new(mix.outputs['Shader'], out.inputs['Surface'])
    ob.data.materials.append(mat)


for model, records in SHOW.items():
    for record in records:
        for kind in ('n64', 'new'):
            U.reset_scene()
            sc = bpy.context.scene
            sc.render.engine = 'BLENDER_EEVEE'
            sc.render.resolution_x = sc.render.resolution_y = 640
            sc.render.film_transparent = True
            sc.view_settings.view_transform = 'Standard'
            size = U.PIECES[model][1]
            if kind == 'n64':
                ob, _ = U.mesh_from_json(os.path.join(n64_dir, model + '.json'), size=size)
                textured(ob, U.n64_image_path(record), True)
            else:
                path = os.path.join(smooth_dir, model + '.json')
                if os.path.exists(path):
                    ob = smooth_object(path, size)
                else:   # a flat quad: the N64 mesh
                    ob, _ = U.mesh_from_json(os.path.join(n64_dir, model + '.json'), size=size)
                textured(ob, os.path.join(pieces_dir, record.lower() + '.png'), False)
            if record == 'BUTTON_SELECT':    # the selected pill is seen from its back (the half turn)
                ob.rotation_euler[0] = 3.14159265
            dims = ob.dimensions
            # the pills: their left end, as large as the ball
            if model.startswith('BUTTON'):
                cx, r = -dims.x / 2 + dims.y * 0.75, dims.y * 0.8
            else:
                cx, r = 0, max(dims) * 0.55
            for view, off in (('front', (0, 0, 10)), ('tilt', (0, -6, 8))):
                cam = bpy.data.cameras.new('cam')
                cam.type = 'ORTHO'
                cam.ortho_scale = 2.1 * r
                cam.clip_start, cam.clip_end = 0.01 * r, 100 * r
                co = bpy.data.objects.new('cam', cam)
                sc.collection.objects.link(co)
                loc = Vector((cx + off[0] * r, off[1] * r, off[2] * r))
                co.location = loc
                co.rotation_euler = (Vector((cx, 0, 0)) - loc).to_track_quat('-Z', 'Y').to_euler()
                sc.camera = co
                sc.render.filepath = os.path.join(out_dir, f'{model}_{record}_{kind}_{view}.png')
                bpy.ops.render.render(write_still=True)
