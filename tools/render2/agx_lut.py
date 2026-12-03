"""tools/render2/agx_lut.py -- Blender's own view transform as a 3D LUT for render2 (the remastered world's WebGPU renderer).

  Blender --background --factory-startup --python tools/render2/agx_lut.py -- OUT.bin [--size 48] [--look 'AgX - Punchy']

A grid of scene-linear Rec.709 colours (exposure already applied) is written into an image, saved through the scene's colour
management (view transform AgX, the look, display sRGB) as a 16-bit PNG, and read back: what Blender's renderer shows for each grid
colour. The grid's axes are log2-spaced: input c -> t = (log2(c) - LOG_MIN) / (LOG_MAX - LOG_MIN), clamped; c = 0 maps to t = 0.
OUT.bin: a small header (magic 'R2LT', size, log min, log max as float32) then size^3 RGBA16F texels, red fastest, display-encoded
sRGB in [0, 1] (render2's tone-map pass samples it with t and writes the result to an sRGB-unaware target unchanged).
"""
import struct
import sys

import bpy
import numpy as np

argv = sys.argv[sys.argv.index('--') + 1:]
OUT = argv[0]


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


N = int(opt('--size', '48'))
LOOK = opt('--look', 'AgX - Punchy')
LOG_MIN, LOG_MAX = -12.5, 8.0

t = np.linspace(0.0, 1.0, N, dtype=np.float32)
c = np.exp2(LOG_MIN + t * (LOG_MAX - LOG_MIN)).astype(np.float32)
c[0] = 0.0
b, g, r = np.meshgrid(c, c, c, indexing='ij')           # b slowest, r fastest
rgb = np.stack([r.ravel(), g.ravel(), b.ravel()], 1)     # N^3 x 3, red fastest
W = N * N
H = N
img = bpy.data.images.new('agx_grid', W, H, float_buffer=True, alpha=True)
img.colorspace_settings.name = 'Linear Rec.709'
px = np.ones((H, W, 4), np.float32)
px[:, :, :3] = rgb.reshape(H, W, 3)
img.pixels.foreach_set(px.ravel())

sc = bpy.context.scene
sc.display_settings.display_device = 'sRGB'
sc.view_settings.view_transform = 'AgX'
sc.view_settings.look = LOOK
sc.view_settings.exposure = 0.0
sc.view_settings.gamma = 1.0
sc.render.image_settings.file_format = 'PNG'
sc.render.image_settings.color_depth = '16'
sc.render.image_settings.color_mode = 'RGBA'
tmp = OUT + '.png'
img.save_render(tmp, scene=sc)
out = bpy.data.images.load(tmp)
out.colorspace_settings.name = 'Non-Color'
o = np.array(out.pixels[:], np.float32).reshape(H, W, 4)
o[:, :, 3] = 1.0
half = o.reshape(-1, 4).astype(np.float16)
with open(OUT, 'wb') as f:
    f.write(b'R2LT')
    f.write(struct.pack('<Iff', N, LOG_MIN, LOG_MAX))
    f.write(half.tobytes())
print('agx lut', OUT, N, LOOK, 'mid grey 0.18 ->', o.reshape(-1, 4)[0][:3])
