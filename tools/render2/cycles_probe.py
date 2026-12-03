"""tools/render2/cycles_probe.py -- a small Cycles still of the rebuilt stretch at a review camera, optionally without the fog
volume or with only some lights: the ground truth for one term of render2's image at a time.

  Blender -b BLEND --python tools/render2/cycles_probe.py -- CAMERAS.json CAM OUT.png [--nofog] [--size 960x540] [--samples 16]
"""
import json
import math
import sys

import bpy
from mathutils import Vector

argv = sys.argv[sys.argv.index('--') + 1:]
cams, name, out = json.load(open(argv[0]))['cameras'], argv[1], argv[2]
opt = lambda k, d: argv[argv.index(k) + 1] if k in argv else d
sc = bpy.context.scene
if '--nofog' in argv:
    for o in list(bpy.data.objects):
        if o.get('still_only'):
            bpy.data.objects.remove(o)
c = cams[name]
g2b = lambda v: Vector((v[0], -v[2], v[1]))
cd = bpy.data.cameras.new('probe_cam')
cd.sensor_fit = 'VERTICAL'
cd.angle_y = math.radians(c['fov_y_deg'])
cd.clip_start = 0.3
cd.clip_end = 4000
ob = bpy.data.objects.new('probe_cam', cd)
sc.collection.objects.link(ob)
ob.location = g2b(c['eye'])
ob.rotation_euler = g2b(c['forward']).to_track_quat('-Z', 'Y').to_euler()
sc.camera = ob
w, h = map(int, opt('--size', '960x540').split('x'))
sc.render.resolution_x, sc.render.resolution_y = w, h
sc.render.engine = 'CYCLES'
sc.cycles.device = 'CPU'
sc.render.threads_mode = 'FIXED'
sc.render.threads = 2
sc.cycles.samples = int(opt('--samples', '16'))
sc.cycles.use_denoising = True
sc.cycles.max_bounces = 4
sc.cycles.volume_bounces = 0
sc.cycles.volume_step_rate = 4.0
sc.view_settings.view_transform = 'AgX'
sc.view_settings.look = 'AgX - Punchy'
sc.view_settings.exposure = 1.2
sc.render.filepath = out
bpy.ops.render.render(write_still=True)
print('wrote', out)
