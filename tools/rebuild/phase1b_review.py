"""tools/rebuild/phase1b_review.py -- phase 1b's review set, from its renders, masks and crops (Pillow, numpy):

  python -I tools/rebuild/phase1b_review.py PHASE1B_DIR PHASE1_DIR V2_DIR CAPTURES_DIR OUT_DIR

PHASE1B_DIR holds remaster_1920x1080.png (v2+ 1b, field 1429), remaster_f<field>_1920x1080.png (the drive's other cameras),
regions_v2plus.png (tools/rebuild/v2b_regions.py), buildings.png / .tsv (tools/rebuild/phase1_masks.py), crops1b/<key>_{base,night,q34}.png
(oneframe.py crops1b). PHASE1_DIR: phase 1's render, its regions_v2.png and v2's re-render (the run-to-run floor). V2_DIR: v2's render.
CAPTURES_DIR: the original's captures (gl/gl_f00NNNN.png, orig/orig_1429.png). Writes to OUT_DIR:
  v2_plus_f1429.png                     v2+ (phase 1b) at field 1429
  v2_phase1_phase1b_f1429.png           v2, phase 1 and phase 1b side by side
  drive_f<field>.png                    phase 1b from the drive's camera at that field beside the original (GL) there
  unchanged.tsv                         per region, mean abs difference (0..255) phase 1b vs v2 and the renderer's own floor
  crops/<key>.png                       every facade key: the original's piece flat, the SF reference photo (refs/<key>), ours
                                        square-on by night, ours at three quarters with its neighbours; where it is in field
                                        1429's frame, the frame cropped to it (phase 1b, phase 1, v2, the original GL)
  fence_f1429.png, fence_close.png, fence_low.png   the chain-link in the frame (phase 1b, v2), and close (square-on, low
                                        along it), ours beside the original's piece from the same camera
  gate/                                 the layout gate's sheets and gate.tsv (tools/rebuild/phase1b_gate.py)
"""
import os
import shutil
import sys

import numpy as np
from PIL import Image, ImageDraw

D, P1, V2D, CAP, OUT = sys.argv[1:6]
REG = {'rails': (255, 0, 0), 'road': (0, 0, 255), 'sidewalk': (255, 255, 0), 'grass': (0, 255, 0), 'trees': (0, 128, 0),
       'fence': (255, 0, 255), 'board': (255, 128, 0), 'buildings': (0, 255, 255), 'lamps': (255, 255, 255)}
CHECK = ['road', 'rails', 'grass', 'trees', 'lamps', 'sky']
os.makedirs(os.path.join(OUT, 'crops'), exist_ok=True)


def enc(c):
    c = np.asarray(c, np.float64) / 255.0
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055) * 255.0


def blur(x, r=6):
    k = 2 * r + 1
    c = np.cumsum(np.cumsum(np.pad(x, ((r + 1, r), (r + 1, r))), 0), 1)
    return (c[k:, k:] - c[:-k, k:] - c[k:, :-k] + c[:-k, :-k]) / (k * k)


def load(p, mode='RGB'):
    return np.asarray(Image.open(p).convert(mode)).astype(np.float32)


def label(im, text):
    im = im.copy()
    dr = ImageDraw.Draw(im)
    dr.rectangle([0, 0, 8 + 7 * len(text), 16], fill=(0, 0, 0))
    dr.text((4, 2), text, fill=(255, 255, 0))
    return im


def row(ims, gap=6):
    h = max(i.height for i in ims)
    o = Image.new('RGB', (sum(i.width for i in ims) + gap * (len(ims) - 1), h), (24, 24, 24))
    x = 0
    for i in ims:
        o.paste(i, (x, 0))
        x += i.width + gap
    return o


def col(ims, gap=6):
    w = max(i.width for i in ims)
    o = Image.new('RGB', (w, sum(i.height for i in ims) + gap * (len(ims) - 1)), (24, 24, 24))
    y = 0
    for i in ims:
        o.paste(i, (0, y))
        y += i.height + gap
    return o


def full(p):
    return Image.open(p).convert('RGB').resize((1920, 1080), Image.LANCZOS)


plus = Image.open(os.path.join(D, 'remaster_1920x1080.png')).convert('RGB')
p1 = Image.open(os.path.join(P1, 'remaster_1920x1080.png')).convert('RGB')
v2 = Image.open(os.path.join(V2D, 'remaster_1920x1080.png')).convert('RGB')
gl = full(os.path.join(CAP, 'gl', 'gl_f001429.png'))
plus.save(os.path.join(OUT, 'v2_plus_f1429.png'))
row([label(v2, 'v2 (field 1429)'), label(p1, 'phase 1'), label(plus, 'phase 1b: every building from its own spec')]).save(os.path.join(OUT, 'v2_phase1_phase1b_f1429.png'))
for f in (1150, 1381, 1600):
    p = os.path.join(D, f'remaster_f{f}_1920x1080.png')
    if os.path.exists(p):
        row([label(Image.open(p).convert('RGB'), f'phase 1b, the drive at field {f}'), label(full(os.path.join(CAP, 'gl', f'gl_f{f:06d}.png')), f'original GL, field {f}')]).save(os.path.join(OUT, f'drive_f{f}.png'))
        shutil.copy(p, os.path.join(OUT, f'phase1b_f{f}.png'))

# ---- unchanged regions (phase 1b vs v2, as phase 1's check)
a, b, r = load(os.path.join(V2D, 'remaster_1920x1080.png')), np.asarray(plus).astype(np.float32), load(os.path.join(P1, 'v2_rerender_1920x1080.png'))
ma, mb = load(os.path.join(P1, 'regions_v2.png'), 'RGBA'), load(os.path.join(D, 'regions_v2plus.png'), 'RGBA')


def cls(m, name):
    if name == 'sky':
        return m[..., 3] < 128
    c = enc(REG[name])
    return (m[..., 3] >= 128) & (np.abs(m[..., :3] - c).max(-1) < 6)


dm = blur((a - b).mean(-1))
changed = cls(mb, 'buildings') | cls(mb, 'sidewalk') | cls(ma, 'buildings') | cls(ma, 'sidewalk')
far = blur(changed.astype(np.float64), 40) == 0
lines = ['region\tpixels\tv2+ 1b vs v2\tv2 re-render vs v2 (floor)\t99th pct\tblurred (13 px) signed diff, mean abs\tpixels >40 px from a changed surface\tthere: vs v2\tthere: blurred']
for name in CHECK + [k for k in REG if k not in CHECK]:
    sel = cls(ma, name) & cls(mb, name)
    n = int(sel.sum())
    if n == 0:
        lines.append(f'{name}\t0\t-\t-\t-')
        continue
    dd = np.abs(a - b).mean(-1)[sel]
    ff = np.abs(a - r).mean(-1)[sel]
    sf = sel & far
    lines.append(f'{name}\t{n}\t{dd.mean():.3f}\t{ff.mean():.3f}\t{np.percentile(dd, 99):.1f}\t{np.abs(dm[sel]).mean():.3f}\t{int(sf.sum())}\t{np.abs(a - b).mean(-1)[sf].mean() if sf.any() else float("nan"):.3f}\t{np.abs(dm[sf]).mean() if sf.any() else float("nan"):.3f}')
lines.append(f'whole frame\t{a.shape[0] * a.shape[1]}\t{np.abs(a - b).mean():.3f}\t{np.abs(a - r).mean():.3f}\t-\t{np.abs(dm).mean():.3f}')
open(os.path.join(OUT, 'unchanged.tsv'), 'w').write('\n'.join(lines) + '\n')
print('\n'.join(lines))

# ---- a crop sheet per key
bm = load(os.path.join(D, 'buildings.png'))
cols = {}
for ln in open(os.path.join(D, 'buildings.tsv')):
    k, *c = ln.split()
    cols[k] = [int(x) for x in c]
cd = os.path.join(D, 'crops1b')
REFS = os.path.join(D, 'refs')


def ref_image(k):
    """the key's reference photo (refs/<key>/ref1.*, or the file its sources.tsv points to)"""
    rd = os.path.join(REFS, k)
    if not os.path.isdir(rd):
        return None
    for f in sorted(os.listdir(rd)):
        if f.lower().endswith(('.jpg', '.jpeg', '.png')):
            return os.path.join(rd, f)
    tsv = os.path.join(rd, 'sources.tsv')
    if os.path.exists(tsv):
        for ln in open(tsv).read().splitlines()[1:]:
            p_ = os.path.normpath(os.path.join(rd, ln.split('\t')[0]))
            if p_.lower().endswith(('.jpg', '.jpeg', '.png')) and os.path.exists(p_):
                return p_
    return None


def fit(im, h=640):
    return im.resize((max(1, int(im.width * h / im.height)), h), Image.LANCZOS)
keys = sorted({f.split('_')[0] for f in os.listdir(cd) if f.endswith('_night.png')})
for k in keys:
    tiles = []
    for t, lab in (('base', 'original piece, its texels flat'), ('ref', 'SF reference photo (refs/)'), ('night', 'ours square-on, night (+ fill light)'), ('q34', 'ours at 3/4, with its neighbours')):
        if t == 'ref':
            rp = ref_image(k)
            if rp:
                tiles.append(label(fit(Image.open(rp).convert('RGB')), lab))
            continue
        p = os.path.join(cd, f'{k}_{t}.png')
        if os.path.exists(p):
            tiles.append(label(Image.open(p).convert('RGB'), lab))
    parts = [row(tiles)]
    if k in cols:
        sel = np.abs(bm - enc(cols[k])).max(-1) < 4
        n = int(sel.sum())
        if n >= 40:
            ys, xs = np.nonzero(sel)
            pad = 24
            box = (max(0, xs.min() - pad), max(0, ys.min() - pad), min(1920, xs.max() + pad + 1), min(1080, ys.max() + pad + 1))
            s = min(4.0, 300.0 / (box[3] - box[1]), 470.0 / (box[2] - box[0]))
            sz = (max(1, int((box[2] - box[0]) * s)), max(1, int((box[3] - box[1]) * s)))
            parts.append(row([label(im.crop(box).resize(sz, Image.LANCZOS), t) for im, t in ((plus, 'field 1429: phase 1b'), (p1, 'phase 1'), (v2, 'v2'), (gl, 'original GL'))]))
    col(parts).save(os.path.join(OUT, 'crops', k + '.png'))
    print('CROP', k)

# ---- the chain-link fence
FK = '88860846c4b67f2d'
box = (380, 190, 1120, 470)
row([label(plus.crop(box), 'phase 1b: the chain-link, modelled'), label(v2.crop(box), 'v2: the perforated panel')]).save(os.path.join(OUT, 'fence_f1429.png'))
for t in ('close', 'low'):
    a_, b_ = os.path.join(cd, f'{FK}_{t}.png'), os.path.join(cd, f'{FK}_{t}_base.png')
    if os.path.exists(a_):
        row([label(Image.open(a_).convert('RGB'), f'phase 1b, {t}: wire, posts, rails, the scene through it (night + fill)'),
             label(Image.open(b_).convert('RGB'), 'the original piece from the same camera, its texels flat')]).save(os.path.join(OUT, f'fence_{t}.png'))
gd = os.path.join(D, 'gate')
if os.path.isdir(gd):
    os.makedirs(os.path.join(OUT, 'gate'), exist_ok=True)
    for f in os.listdir(gd):
        if f.endswith('_gate.png') or f == 'gate.tsv':
            shutil.copy(os.path.join(gd, f), os.path.join(OUT, 'gate', f))
