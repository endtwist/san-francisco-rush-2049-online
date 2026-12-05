"""tools/render2/match.py -- the match test: render2's still from the Blender camera (field 1429, no cars, no HUD: the viewer) against the
Blender render, per region (tools/rebuild/v2b_regions.py's mask), and the gate.

  python3 -I tools/render2/match.py R2.png BLENDER.png REGIONS.png OUT_DIR [PREV_R2.png]

Writes OUT_DIR/match.json and match.tsv (per region: pixels, mean luminance of each (sRGB 0..255, Rec. 709 weights), their ratio, mean
abs difference, mean colour of each, SSIM (luminance, 7 x 7 Gaussian windows, averaged over the region's pixels) and edge correlation
(Pearson's r of the two images' Sobel gradient magnitudes over the region)), match_sbs.png (render2 | Blender [| previous]),
match_diff.png (|difference| x 4). The gate: the whole frame's mean luminance within 10 % and every region of road, rails, sidewalk,
grass, trees, fence, board, buildings and sky within 15 %.
"""
import json
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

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
GATED = ('road', 'rails', 'sidewalk', 'grass', 'trees', 'fence', 'board', 'buildings', 'sky')
names = list(PAL)
pal = np.array([enc(np.array(c) / 255.0) for c in PAL.values()])
d = np.linalg.norm(m[..., None, :3] - pal[None, None], axis=-1)
cls = np.argmin(d, -1)
sky = m[..., 3] < 128
lum = lambda x: x @ np.array([0.2126, 0.7152, 0.0722])
la_img, lb_img = lum(a), lum(b)


def ssim_map(x, y, s=1.5):
    C1, C2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    g = lambda z: ndimage.gaussian_filter(z, s, truncate=2.0)
    mx, my = g(x), g(y)
    vx, vy, cxy = g(x * x) - mx * mx, g(y * y) - my * my, g(x * y) - mx * my
    return ((2 * mx * my + C1) * (2 * cxy + C2)) / ((mx * mx + my * my + C1) * (vx + vy + C2))


def sobel(x):
    return np.hypot(ndimage.sobel(x, 0), ndimage.sobel(x, 1))


S = ssim_map(la_img, lb_img)
ea, eb = sobel(la_img), sobel(lb_img)
res = {}
for i, n in enumerate(names + ['sky']):
    sel = sky if n == 'sky' else ((cls == i) & ~sky)
    if sel.sum() < 50:
        continue
    la, lb = float(la_img[sel].mean()), float(lb_img[sel].mean())
    xa, xb = ea[sel] - ea[sel].mean(), eb[sel] - eb[sel].mean()
    r = float((xa * xb).sum() / max(np.sqrt((xa * xa).sum() * (xb * xb).sum()), 1e-9))
    ratio = la / max(lb, 1e-3)
    res[n] = {'pixels': int(sel.sum()), 'lum_r2': round(la, 1), 'lum_blender': round(lb, 1), 'ratio': round(ratio, 3),
              'mad': round(float(np.abs(a[sel] - b[sel]).mean()), 1), 'ssim': round(float(S[sel].mean()), 3), 'edge_r': round(r, 3),
              'rgb_r2': [round(x) for x in a[sel].mean(0)], 'rgb_blender': [round(x) for x in b[sel].mean(0)],
              'pass': bool(abs(ratio - 1) <= 0.15) if n in GATED else None}
whole = float(la_img.mean()) / max(float(lb_img.mean()), 1e-3)
res['all'] = {'pixels': int(la_img.size), 'lum_r2': round(float(la_img.mean()), 1), 'lum_blender': round(float(lb_img.mean()), 1),
              'ratio': round(whole, 3), 'mad': round(float(np.abs(a - b).mean()), 1), 'ssim': round(float(S.mean()), 3),
              'edge_r': round(float(np.corrcoef(ea.ravel(), eb.ravel())[0, 1]), 3), 'pass': bool(abs(whole - 1) <= 0.10)}
gate = res['all']['pass'] and all(res[n]['pass'] for n in GATED if n in res)
res['gate'] = {'pass': bool(gate), 'rule': 'whole frame within 10 %, each of ' + ', '.join(GATED) + ' within 15 % (mean luminance)',
               'missing_regions': [n for n in GATED if n not in res]}
json.dump(res, open(os.path.join(OUT, 'match.json'), 'w'), indent=1)
with open(os.path.join(OUT, 'match.tsv'), 'w') as f:
    f.write('region\tpixels\tlum_render2\tlum_blender\tratio\tpass\tmad\tssim\tedge_r\n')
    for n in ['all'] + [k for k in res if k not in ('all', 'gate')]:
        r = res[n]
        f.write(f"{n}\t{r['pixels']}\t{r['lum_r2']}\t{r['lum_blender']}\t{r['ratio']}\t{'' if r['pass'] is None else ('PASS' if r['pass'] else 'FAIL')}\t{r['mad']}\t{r['ssim']}\t{r['edge_r']}\n")
    f.write(f"gate\t\t\t\t\t{'PASS' if gate else 'FAIL'}\t\t\t\n")
tiles = [Image.fromarray(a.astype(np.uint8)), Image.fromarray(b.astype(np.uint8))] + ([Image.open(PREV).convert('RGB').resize((1920, 1080))] if PREV else [])
sbs = Image.new('RGB', (1920 * len(tiles), 1080))
for k, t in enumerate(tiles):
    sbs.paste(t, (1920 * k, 0))
sbs.save(os.path.join(OUT, 'match_sbs.png'))
Image.fromarray(np.clip(np.abs(a - b) * 4, 0, 255).astype(np.uint8)).save(os.path.join(OUT, 'match_diff.png'))
print(open(os.path.join(OUT, 'match.tsv')).read())
