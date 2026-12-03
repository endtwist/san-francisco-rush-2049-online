"""tools/render2/compare.py -- render2's frame against a Blender still: side by side, a luminance difference map and numbers.

  Blender --background --factory-startup --python tools/render2/compare.py -- REFERENCE.png RENDER2.png OUT_PREFIX

Writes OUT_PREFIX_side.png (Blender left, render2 right, each at half size), OUT_PREFIX_diff.png (render2 minus Blender in
luminance: red brighter, blue darker, full scale at +-0.25) and prints the mean luminance of each (display-encoded), their ratio,
the mean absolute difference, and the same per region of a 4 x 3 grid (rows top to bottom).
"""
import sys

import bpy
import numpy as np

argv = sys.argv[sys.argv.index('--') + 1:]
REF, OURS, OUT = argv[0], argv[1], argv[2]


def load(path):
    im = bpy.data.images.load(path)
    im.colorspace_settings.name = 'Non-Color'
    w, h = im.size
    px = np.array(im.pixels[:], np.float32).reshape(h, w, 4)[::-1, :, :3]   # row 0 the top
    return px


def save(px, path):
    h, w = px.shape[:2]
    im = bpy.data.images.new('out', w, h, alpha=True)
    im.colorspace_settings.name = 'Non-Color'
    rgba = np.ones((h, w, 4), np.float32)
    rgba[:, :, :3] = np.clip(px, 0, 1)
    im.pixels.foreach_set(rgba[::-1].ravel())
    im.filepath_raw = path
    im.file_format = 'PNG'
    im.save()


def half(px):
    h, w = px.shape[0] // 2 * 2, px.shape[1] // 2 * 2
    p = px[:h, :w]
    return (p[0::2, 0::2] + p[1::2, 0::2] + p[0::2, 1::2] + p[1::2, 1::2]) / 4


ref, ours = load(REF), load(OURS)
if ref.shape != ours.shape:
    sys.exit(f'sizes differ: {ref.shape} {ours.shape}')
lum = lambda p: p @ np.array([0.2126, 0.7152, 0.0722], np.float32)
lr, lo = lum(ref), lum(ours)
d = lo - lr
save(np.concatenate([half(ref), half(ours)], 1), OUT + '_side.png')
s = np.clip(d / 0.25, -1, 1)
save(np.stack([np.clip(s, 0, 1), np.zeros_like(s), np.clip(-s, 0, 1)], 2) + lr[..., None] * 0.25, OUT + '_diff.png')
print(f'mean luminance blender {lr.mean():.4f} render2 {lo.mean():.4f} ratio {lo.mean() / max(lr.mean(), 1e-6):.3f} '
      f'mean |diff| {np.abs(d).mean():.4f}')
H, W = lr.shape
rows = []
for gy in range(3):
    cells = []
    for gx in range(4):
        a = lr[gy * H // 3:(gy + 1) * H // 3, gx * W // 4:(gx + 1) * W // 4].mean()
        b = lo[gy * H // 3:(gy + 1) * H // 3, gx * W // 4:(gx + 1) * W // 4].mean()
        cells.append(f'{a:.3f}/{b:.3f}')
    rows.append('  '.join(cells))
print('regions blender/render2:\n' + '\n'.join(rows))
