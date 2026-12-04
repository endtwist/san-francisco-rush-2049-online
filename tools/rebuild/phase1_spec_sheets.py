"""tools/rebuild/phase1_spec_sheets.py -- the reading sheets the phase 1 building specs (oneframe_facade.STRUCT) were written from: each
facade's N64 texture as the game lays it on the wall (row 0 at the foot, the texture mirrored at W across u 0..2), enlarged, with the
spec's coordinates on it (x in texels across the mirrored period, rows from the foot).

  python -I tools/rebuild/phase1_spec_sheets.py DUMP.npz OUT_DIR KEY...
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

dump, out, keys = sys.argv[1], sys.argv[2], sys.argv[3:]
d = np.load(dump, allow_pickle=True)
os.makedirs(out, exist_ok=True)
for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):
    kk = '%016x' % int(k)
    if kk not in keys:
        continue
    W, H = int(w), int(h)
    a = np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(H, W, 4)[..., :3]
    Image.fromarray(a).save(os.path.join(out, kk + '_texels.png'))
    m = np.concatenate([a, a[:, ::-1]], 1)[::-1]   # (the mirrored period; row 0 at the bottom, as on the wall)
    sx, sy = 12, max(4, 512 // H)
    im = Image.fromarray(np.ascontiguousarray(m)).resize((2 * W * sx, H * sy), Image.NEAREST)
    sheet = Image.new('RGB', (im.width + 40, im.height + 24), (20, 20, 20))
    sheet.paste(im, (40, 14))
    dr = ImageDraw.Draw(sheet)
    for x in range(0, 2 * W + 1, 2):
        X = 40 + x * sx
        dr.line([(X, 14), (X, 14 + im.height)], fill=(255, 0, 0) if x % 8 == 0 else (110, 0, 0))
        if x % 4 == 0:
            dr.text((X - 4, 2), str(x), fill=(255, 255, 0))
    for r in range(0, H + 1, 4):
        Y = 14 + im.height - r * sy
        dr.line([(40, Y), (40 + im.width, Y)], fill=(0, 255, 255) if r % 16 == 0 else (0, 90, 90))
        if r % 8 == 0:
            dr.text((2, Y - 6), str(r), fill=(0, 255, 255))
    sheet.save(os.path.join(out, kk + '_reading.png'))
    print('SHEET', kk, W, H)
