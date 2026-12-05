"""tools/rebuild/phase1b_sheets.py -- the reading sheets the phase 1b specs (tools/rebuild/oneframe_specs.py) were written from: each
key's N64 texture as the game lays it on the wall (row 0 at the foot; the texture mirrored at W across u 0..2), enlarged, its levels
stretched so the dark facades can be read, with the spec's grid (x in texels across the mirrored period, rows from the foot). Beside
it, the same period at the texture's true levels.

  python -I tools/rebuild/phase1b_sheets.py DUMP.npz OUT_DIR KEY[:flip]...     (:flip -- a key the game lays with row 0 at the top)
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

dump, out, args = sys.argv[1], sys.argv[2], sys.argv[3:]
want = {a.split(':')[0]: a.endswith(':flip') for a in args}
d = np.load(dump, allow_pickle=True)
os.makedirs(out, exist_ok=True)
for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):
    kk = '%016x' % int(k)
    if kk not in want:
        continue
    W, H = int(w), int(h)
    a = np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(H, W, 4)[..., :3]
    Image.fromarray(a).save(os.path.join(out, kk + '_texels.png'))
    m = np.concatenate([a, a[:, ::-1]], 1)
    if not want[kk]:
        m = m[::-1]   # (row 0 at the bottom, as on the wall)
    f = m.astype(np.float64)
    lo, hi = np.percentile(f, 1), np.percentile(f, 99.5)
    br = np.clip((f - lo) / max(hi - lo, 1) * 255, 0, 255) ** 1.0
    br = (255 * (br / 255) ** 0.6).astype(np.uint8)
    sx = max(4, min(16, 768 // (2 * W)))
    sy = max(4, min(16, 768 // H))
    ims = [Image.fromarray(np.ascontiguousarray(x)).resize((2 * W * sx, H * sy), Image.NEAREST) for x in (br, m)]
    sheet = Image.new('RGB', (2 * ims[0].width + 60, ims[0].height + 24), (20, 20, 20))
    for j, im in enumerate(ims):
        ox = 40 + j * (im.width + 20)
        sheet.paste(im, (ox, 14))
        dr = ImageDraw.Draw(sheet)
        for x in range(0, 2 * W + 1, 2):
            X = ox + x * sx
            if j == 0:
                dr.line([(X, 14), (X, 14 + im.height)], fill=(255, 0, 0) if x % 8 == 0 else (90, 0, 0))
            if x % (4 if W <= 32 else 8) == 0:
                dr.text((X - 4, 2), str(x), fill=(255, 255, 0))
        step = 4 if H >= 64 else 2
        for r in range(0, H + 1, step):
            Y = 14 + im.height - r * sy
            if j == 0:
                dr.line([(ox, Y), (ox + im.width, Y)], fill=(0, 255, 255) if r % 16 == 0 else (0, 80, 80))
            if r % (8 if H >= 64 else 4) == 0 and j == 0:
                dr.text((2, Y - 6), str(r), fill=(0, 255, 255))
    sheet.save(os.path.join(out, kk + '_reading.png'))
    print('SHEET', kk, W, H)
