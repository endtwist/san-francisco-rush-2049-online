"""tools/rebuild/lum_classes.py -- (phase 1h lane 5) the luminance check's region map for a drive frame: what each cell of a 160x90 grid
over the frame shows, from the scene's own geometry seen through the frame's camera (render2's capture): road (the road, pavement
and stand-in ground), wall (a building's wall, trim, frames), window (glass, panes, rooms, lit glass), sky (nothing hit within 1500 m
or the far skyline), chevron (the chevron boards), other. tools/rebuild/lum_check.py applies the map to the original GL frame and to ours.
  Blender --background --python tools/rebuild/lum_classes.py -- OUT_DIR CAMERA_JSON OUT_NPY"""
import bpy, sys, os, math
import numpy as np
argv = sys.argv[sys.argv.index('--') + 1:]
OUT, CAMF, DST = argv[0], argv[1], argv[2]
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.argv = ['blender', '--', 'none', OUT, '--camera', CAMF]
import importlib.util
sp = importlib.util.spec_from_file_location('oneframe_mod', os.path.join(HERE, 'oneframe.py'))
ofm = importlib.util.module_from_spec(sp)
sp.loader.exec_module(ofm)
bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
sc = bpy.context.scene
for o in sc.objects:   # (as the drive render shows them: --stretch)
    if o.get('stretch_only'):
        o.hide_render = ofm.original_replaced(o)
    if o.get('game_object'):
        o.hide_render = bool(o.get('game_copy'))
    if o.type == 'MESH':
        o.hide_viewport = o.hide_render
dg = bpy.context.evaluated_depsgraph_get()
from mathutils.bvhtree import BVHTree
# (one tree over every rendered mesh, evaluated (its modifiers applied); scene.ray_cast per ray is minutes a frame)
vl, tr, own = [], [], []
for o in sc.objects:
    if o.type != 'MESH' or o.hide_render:
        continue
    oe = o.evaluated_get(dg)
    me = oe.to_mesh()
    mw = oe.matrix_world
    b = len(vl)
    vl += [mw @ v.co for v in me.vertices]
    for p in me.polygons:
        tr.append(tuple(b + i for i in p.vertices))
        own.append((o, p.material_index))
    oe.to_mesh_clear()
bvh = BVHTree.FromPolygons(vl, tr)
eye, fwd, up, fov = ofm.camera()
right = fwd.cross(up).normalized()
up2 = right.cross(fwd).normalized()
t, asp = math.tan(fov / 2), 16 / 9
W, H = 160, 90
CL = {'other': 0, 'road': 1, 'wall': 2, 'window': 3, 'sky': 4, 'chevron': 5}
out = np.zeros((H, W), np.uint8)


def cls(ob, mi):
    if ob is None or ob.get('far_skyline'):
        return CL['sky']
    m = ob.data.materials[min(mi, len(ob.data.materials) - 1)] if ob.data.materials else None
    n = m.name if m else ''
    if n.startswith('of_chevron'):   # (lane 6: the chevron boards, their own region)
        return CL['chevron']
    if any(k in n for k in ('of_road', 'of_standin', 'pavement', 'sidewalk', 'kerb', 'curb', 'asphalt', '3c5a', 'grass')):
        return CL['road']
    if any(k in n for k in ('_glass', '_lit', '_room', '_pane', '_blind')):
        return CL['window']
    if ob.get('facade_kind') or any(k in n for k in ('_wall', '_trim', '_frame', '_garage', '_door', 'of_fac')):
        return CL['wall']
    return CL['other']


for j in range(H):
    for i in range(W):
        x, y = (i + 0.5) / W, (j + 0.5) / H
        d = (fwd + right * ((x - 0.5) * 2 * t * asp) + up2 * ((0.5 - y) * 2 * t)).normalized()
        h = bvh.ray_cast(eye, d, 1500)
        out[j, i] = cls(*own[h[2]]) if h[0] is not None else CL['sky']
np.save(DST, out)
print('LUM_CLASSES', DST, {k: int((out == v).sum()) for k, v in CL.items()})
