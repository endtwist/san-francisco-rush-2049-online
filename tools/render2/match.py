"""tools/render2/match.py -- the match test: render2's still from v2b's camera (field 1429, no cars, no HUD: the viewer) against v2b's
Blender render, per region (tools/rebuild/v2b_regions.py's mask).

  python3 -I tools/render2/match.py R2.png V2B.png REGIONS.png OUT_DIR [PREV_R2.png]

Writes OUT_DIR/match.json (per region: pixels, mean luminance of each, their ratio, mean abs difference in sRGB 0..255, and the
mean colour of each), match_sbs.png (render2 | v2b [| the previous round's render2]), match_diff.png (|difference| x 4).
"""
import json
import os
import sys

import numpy as np
from PIL import Image

R2, V2, RG, OUT = sys.argv[1:5]
PREV = sys.argv[5] if len(sys.argv) > 5 else None
os.makedirs(OUT, exist_ok=True)
a = np.asarray(Image.open(R2).convert('RGB').resize((1920, 1080)), np.float32)
b = np.asarray(Image.open(V2).convert('RGB').resize((1920, 1080)), np.float32)
m = Image.open(RG).convert('RGBA').resize((1920, 1080), Image.NEAREST)
m = np.asarray(m, np.float32)
enc = lambda c: (np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055) * 255)
PAL = {'rails': (255, 0, 0), 'road': (0, 0, 255), 'sidewalk': (255, 255, 0), 'grass': (0, 255, 0), 'trees': (0, 128, 0),
       'fence': (255, 0, 255), 'board': (255, 128, 0), 'buildings': (0, 255, 255), 'lamps': (255, 255, 255), 'other': (64, 64, 64)}
names = list(PAL)
pal = np.array([enc(np.array(c) / 255.0) for c in PAL.values()])
d = np.linalg.norm(m[..., None, :3] - pal[None, None], axis=-1)
cls = np.argmin(d, -1)
sky = m[..., 3] < 128
lum = lambda x: x @ np.array([0.2126, 0.7152, 0.0722])
res = {}
for i, n in enumerate(names + ['sky']):
    sel = sky if n == 'sky' else ((cls == i) & ~sky)
    if sel.sum() < 50:
        continue
    la, lb = float(lum(a[sel]).mean()), float(lum(b[sel]).mean())
    res[n] = {'pixels': int(sel.sum()), 'lum_r2': round(la, 1), 'lum_v2b': round(lb, 1), 'ratio': round(la / max(lb, 1e-3), 3),
              'mad': round(float(np.abs(a[sel] - b[sel]).mean()), 1), 'rgb_r2': [round(x) for x in a[sel].mean(0)], 'rgb_v2b': [round(x) for x in b[sel].mean(0)]}
res['all'] = {'mad': round(float(np.abs(a - b).mean()), 1), 'lum_r2': round(float(lum(a).mean()), 1), 'lum_v2b': round(float(lum(b).mean()), 1)}
json.dump(res, open(os.path.join(OUT, 'match.json'), 'w'), indent=1)
tiles = [Image.fromarray(a.astype(np.uint8)), Image.fromarray(b.astype(np.uint8))] + ([Image.open(PREV).convert('RGB').resize((1920, 1080))] if PREV else [])
sbs = Image.new('RGB', (1920 * len(tiles), 1080))
for k, t in enumerate(tiles):
    sbs.paste(t, (1920 * k, 0))
sbs.save(os.path.join(OUT, 'match_sbs.png'))
Image.fromarray(np.clip(np.abs(a - b) * 4, 0, 255).astype(np.uint8)).save(os.path.join(OUT, 'match_diff.png'))
for n, r in res.items():
    print(f"{n:10s} {json.dumps(r)}")
