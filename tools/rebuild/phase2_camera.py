"""tools/rebuild/phase2_camera.py -- the Blender scene camera as render2's viewer query (?eye&fwd&up&fovy, glTF / render2 space: Blender
(x, y, z) -> (x, z, -y)), for the match test at the frame's resolution.

  Blender --background SCENE.blend --python tools/rebuild/phase2_camera.py -- OUT.json
"""
import json
import math
import sys

import bpy
from mathutils import Vector

out = sys.argv[sys.argv.index('--') + 1]
sc = bpy.context.scene
cam = sc.camera
mw = cam.matrix_world
g = lambda v: [round(v.x, 5), round(v.z, 5), round(-v.y, 5)]
eye = mw.translation
fwd = (mw.to_3x3() @ Vector((0, 0, -1))).normalized()
up = (mw.to_3x3() @ Vector((0, 1, 0))).normalized()
W, H = 1920, 1080
d = cam.data
if d.sensor_fit == 'VERTICAL' or (d.sensor_fit == 'AUTO' and H > W):
    fovy = d.angle_y if d.sensor_fit == 'VERTICAL' else d.angle
else:
    fovy = 2 * math.atan(math.tan(d.angle / 2 if d.sensor_fit == 'AUTO' else d.angle_x / 2) * H / W)
q = {'eye': g(eye), 'fwd': g(fwd), 'up': g(up), 'fovy': round(math.degrees(fovy), 4)}
q['query'] = 'eye=%s&fwd=%s&up=%s&fovy=%s' % (','.join(map(str, q['eye'])), ','.join(map(str, q['fwd'])), ','.join(map(str, q['up'])), q['fovy'])
json.dump(q, open(out, 'w'), indent=1)
print('CAMERA', q)
