"""tools/rebuild/blockout.py -- the rebuilt stretch's grey blockout in Blender, and its review stills.

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/blockout.py -- OUT_DIR [--n64] [--calibrate GAME_PNG]

The layout (tools/rebuild/layout.py) as grey clay: the ground the cars drive on at its exact N64 position (road darker), the building
lots as boxes at their facade lines and N64 heights, the game's trees (trunk and crown) and lamps (pole, head) at their positions,
the camera path as a curve. --n64 adds the N64 scenery the stretch replaces, in a second colour. Stills from the review frames'
cameras (common.REVIEW_FRAMES) and an aerial, rendered with Workbench (clay, cavity, soft shadow): OUT_DIR/blockout_<name>.png.
"""
import math
import os
import sys

import bpy
import bmesh
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
OUT = argv[0] if argv else os.path.join(C.LANE, 'review')
SHOW_N64 = '--n64' in argv
os.makedirs(OUT, exist_ok=True)

L = C.load_layout()
S = C.Space(L)


def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def mesh_from_tris(name, tris, colour):
    me = bpy.data.meshes.new(name)
    verts, faces = [], []
    for t in tris:
        k = len(verts)
        verts += [S.b(p) for p in t]
        faces.append((k, k + 1, k + 2))
    me.from_pydata(verts, [], faces)
    me.validate()
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    ob.color = colour
    return ob


def box(name, corners_bottom, height, colour):
    """a prism on four ground corners (game feet, counter-clockwise), height feet"""
    bm = bmesh.new()
    vs = [bm.verts.new(S.b(p)) for p in corners_bottom]
    face = bm.faces.new(vs)
    bm.normal_update()
    if face.normal.z < 0:
        face.normal_flip()
    r = bmesh.ops.extrude_face_region(bm, geom=[face])
    top = [e for e in r['geom'] if isinstance(e, bmesh.types.BMVert)]
    bmesh.ops.translate(bm, verts=top, vec=Vector((0, 0, height * C.FT)))
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    ob.color = colour
    return ob


def lot_corners(lot, depth=60.0):
    sign = 1 if lot['side'] == 'left' else -1
    a, b = C.station_at(L, lot['s0']), C.station_at(L, lot['s1'])
    pts = []
    for st, off in ((a, lot['offset']), (b, lot['offset']), (b, lot['offset'] + depth), (a, lot['offset'] + depth)):
        c, n = st['centre'], st['normal']
        pts.append([c[0] + n[0] * off * sign, min(a['centre'][1], b['centre'][1]), c[2] + n[1] * off * sign])
    return pts


def cylinder(name, base, height, radius, colour, segs=10):
    bpy.ops.mesh.primitive_cylinder_add(vertices=segs, radius=radius * C.FT, depth=height * C.FT,
                                        location=Vector(S.b(base)) + Vector((0, 0, height * C.FT / 2)))
    ob = bpy.context.active_object
    ob.name = name
    ob.color = colour
    return ob


def sphere(name, centre, radius, colour):
    bpy.ops.mesh.primitive_ico_sphere_add(subdivisions=2, radius=radius * C.FT, location=S.b(centre))
    ob = bpy.context.active_object
    ob.name = name
    ob.color = colour
    return ob


def build():
    reset()
    sc = bpy.context.scene
    ground = {}
    for g in L['ground']:
        ground.setdefault(g['class'], []).append(g['v'])
    shade = {'road': (0.18, 0.18, 0.19, 1), 'pavement': (0.55, 0.55, 0.53, 1), 'plaza': (0.5, 0.5, 0.5, 1), 'grass': (0.4, 0.45, 0.38, 1),
             'start_line': (0.9, 0.9, 0.9, 1)}
    for cls, tris in ground.items():
        mesh_from_tris('ground_' + cls, tris, shade.get(cls, (0.5, 0.5, 0.5, 1)))
    for i, lot in enumerate(L['lots']):
        h = max(lot['n64_height'], 24)
        box(f"lot_{i:02d}_{lot['type']}", lot_corners(lot), h + abs(C.station_at(L, lot['s0'])['centre'][1] - C.station_at(L, lot['s1'])['centre'][1]),
            (0.72, 0.72, 0.7, 1))
    if SHOW_N64:
        mesh_from_tris('n64_scenery', L['n64'], (0.85, 0.55, 0.45, 1))
    for i, t in enumerate(L['trees']):
        cylinder(f'tree_{i:02d}_trunk', t['base'], max(t['height'], 14) * 0.45, 0.7, (0.45, 0.4, 0.35, 1))
        top = [t['base'][0], t['base'][1] + max(t['height'], 14) * 0.7, t['base'][2]]
        sphere(f'tree_{i:02d}_crown', top, max(t['height'], 14) * 0.32, (0.5, 0.58, 0.45, 1))
    for i, lp in enumerate(L['lamps']):
        base = [lp['head'][0], lp['ground'], lp['head'][2]]
        cylinder(f'lamp_{i:02d}', base, lp['head'][1] - lp['ground'], 0.35, (0.3, 0.3, 0.32, 1), 8)
        sphere(f'lamp_{i:02d}_head', lp['head'], 1.2, (1.0, 0.85, 0.5, 1))
    # the camera path
    cd = bpy.data.curves.new('camera_path', 'CURVE')
    cd.dimensions = '3D'
    sp = cd.splines.new('POLY')
    cams = L['camera']
    sp.points.add(len(cams) - 1)
    for k, c in enumerate(cams):
        sp.points[k].co = (*S.b(c[1:4]), 1)
    cd.bevel_depth = 0.15
    ob = bpy.data.objects.new('camera_path', cd)
    sc.collection.objects.link(ob)
    ob.color = (1, 0.2, 0.2, 1)
    # render settings: Workbench clay
    sc.render.engine = 'BLENDER_WORKBENCH'
    sh = sc.display.shading
    sh.light = 'STUDIO'
    sh.color_type = 'OBJECT'
    sh.show_cavity = True
    sh.cavity_type = 'BOTH'
    sh.show_shadows = True
    sh.shadow_intensity = 0.45
    sh.show_object_outline = False
    sc.display.light_direction = (0.4, -0.3, 0.85)
    sc.render.resolution_x, sc.render.resolution_y = 1600, 900
    sc.render.image_settings.file_format = 'PNG'
    sc.view_settings.view_transform = 'Standard'
    w = bpy.data.worlds.new('w')
    sc.world = w
    w.color = (0.08, 0.09, 0.12)


def camera(name, eye, fwd, fov_y=C.CAMERA_FOV_Y):
    cd = bpy.data.cameras.new(name)
    cd.sensor_fit = 'VERTICAL'
    cd.angle_y = math.radians(fov_y)
    cd.clip_start = 0.3
    cd.clip_end = 3000
    ob = bpy.data.objects.new(name, cd)
    bpy.context.scene.collection.objects.link(ob)
    ob.location = eye
    d = Vector(fwd).normalized()
    ob.rotation_euler = d.to_track_quat('-Z', 'Y').to_euler()
    return ob


def shoot(cam, name):
    sc = bpy.context.scene
    sc.camera = cam
    sc.render.filepath = os.path.join(OUT, f'blockout_{name}.png')
    bpy.ops.render.render(write_still=True)
    print('wrote', sc.render.filepath)


def main():
    build()
    path = bpy.data.objects['camera_path']
    path.hide_render = True
    for name, frame in C.REVIEW_FRAMES.items():
        eye, fwd = C.camera_at(L, frame)
        shoot(camera(name, S.b(eye), C.look_dir_blender(fwd)), name)
    path.hide_render = False
    # an aerial over the corner, looking down the hill straight
    st = C.station_at(L, 300)
    eye = [st['centre'][0], st['centre'][1] + 260, st['centre'][2] + 120]
    tgt = C.station_at(L, 900)['centre']
    d = Vector(S.b(tgt)) - Vector(S.b(eye))
    shoot(camera('aerial', S.b(eye), d, 50), 'aerial')
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'blockout.blend'))


main()
