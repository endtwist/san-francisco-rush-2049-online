"""tools/remaster/ui_blender/ui_common.py -- shared by the UI Blender scripts (run inside Blender's Python).

Axes. The UI models are in the game's left-handed model space (x right, y up out of the menu plane once the node's -pi/2 tilt
is applied, z along the screen's vertical). In Blender: (X, Y, Z) = (x, z, y), one swap, so the handedness flips to Blender's
right-handed space and nothing is mirrored; seen from +Z looking down, X is screen right.
UVs: u = s / W, v = 1 - t / H for a W x H texture (the N64's t runs down the image).
"""
import json
import os

import bpy
import bmesh

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', '..'))
TABLE = os.path.join(ROOT, 'tools', 'content', 'screens', 'screens_textures.json')
N64_TEXTURES = os.path.join(ROOT, 'tools', 'content', 'screens', 'textures')

# model -> (texture records drawn on it, the record's N64 size)
PIECES = {
    'AB_BUTTONG1': (('A1', 'B1'), (64, 64)),
    'BUTTON_S1G1': (('BUTTON', 'BUTTON_SELECT', 'BUTTON_TITLE'), (64, 32)),
    'CURSORG1': (('CURSOR', 'CURSOR_B'), (16, 16)),
    'ARROW_FGG1': (('ARROW_LRG_LR_FG',), (16, 16)),
}


def record_key(record):
    """the texture key of a record's whole image"""
    for key, t in json.load(open(TABLE))['textures'].items():
        n = t.get('n64')
        if n and n.get('record') == record and n['x'] == 0 and n['y'] == 0:
            return key
    raise KeyError(record)


def n64_image_path(record):
    return os.path.join(N64_TEXTURES, record_key(record) + '.png')


def to_blender(p):
    x, y, z = p
    return (x, z, y)


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def mesh_from_json(path, name=None, size=None):
    """a mesh object from ui_models.py's json: positions in model units, UVs from s, t over `size` (W, H)"""
    m = json.load(open(path))
    name = name or m['name']
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new('UVMap')
    verts = {}
    for t in m['triangles']:
        vs = []
        for p in t['p']:
            key = tuple(p)
            if key not in verts:
                verts[key] = bm.verts.new(to_blender(p))
            vs.append(verts[key])
        if len(set(vs)) < 3:
            continue
        try:
            f = bm.faces.new(vs)
        except ValueError:      # a duplicate face
            continue
        if size:
            for loop, st in zip(f.loops, t['st']):
                loop[uv].uv = (st[0] / size[0], 1.0 - st[1] / size[1])
    bm.normal_update()
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    return ob, m
