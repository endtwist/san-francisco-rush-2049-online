"""tools/rebuild/phase1_review.py -- phase 1's review set, from its renders and masks (Pillow, numpy):

  python -I tools/rebuild/phase1_review.py PHASE1_DIR V2_RENDER V2_RERENDER ORIGINAL_GL ORIGINAL_N64

PHASE1_DIR holds remaster_1920x1080.png (v2+), regions_v2.png and regions_v2plus.png (tools/rebuild/v2b_regions.py on each scene),
buildings.png / buildings.tsv (tools/rebuild/phase1_masks.py on v2+), closeups/<piece>_base.png and _night.png. Writes there:
  v2_plus_f1429.png, v2_vs_v2plus_f1429.png   v2+ and v2 side by side
  crops/<key>.png                            each building in view: v2+, v2, the original (GL, N64) cropped alike; the original's
                                             piece flat (its texels) beside ours, square-on
  sidewalk_kerb_f1429.png                    the lamps' sidewalk and its kerb: v2+, v2, the original N64 and GL
  unchanged.tsv                              mean abs difference (0..255, RGB) v2+ vs v2 per region (the pixels both scenes give that
                                             region), and v2 re-rendered vs v2 (the renderer's own run-to-run floor)
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

D, V2, V2R, GL, N64 = sys.argv[1:6]
REG = {'rails': (255, 0, 0), 'road': (0, 0, 255), 'sidewalk': (255, 255, 0), 'grass': (0, 255, 0), 'trees': (0, 128, 0),
       'fence': (255, 0, 255), 'board': (255, 128, 0), 'buildings': (0, 255, 255), 'lamps': (255, 255, 255)}
CHECK = ['road', 'rails', 'grass', 'trees', 'lamps', 'sky']   # (what phase 1 must not change)
# the closeup piece shown for each building (one of its pieces in the frame)
PIECE = {'b171acf1d4ecd7ed': 'n64_b171acf1d4ecd7ed_000', '68a115d02371b4ec': 'n64_68a115d02371b4ec_004',
         '24bf94243e9083f5': 'n64_24bf94243e9083f5_000', 'ca5a7d5f82036f7f': 'n64_ca5a7d5f82036f7f_000',
         '50c6bc2ae14c4b7e': 'n64_50c6bc2ae14c4b7e_001', '7e8693591d8c0e69': 'n64_7e8693591d8c0e69_002',
         '616cae9c6cfa6c27': 'n64_616cae9c6cfa6c27_000', 'caff2b85daa39150': 'n64_caff2b85daa39150_000',
         'ef430f485292ece9': 'n64_ef430f485292ece9_001', '8b8345bfae5d6daa': 'n64_8b8345bfae5d6daa_006',
         'b1989bd7fa0a3478': 'n64_b1989bd7fa0a3478_000', 'c8a00e26dcd6c4ae': 'n64_c8a00e26dcd6c4ae_000',
         '1699839b604819b7': 'n64_1699839b604819b7_000'}


def enc(c):
    """a mask colour as the render writes it: given as 0..255 linear, written sRGB-encoded (the masks' Standard view)"""
    c = np.asarray(c, np.float64) / 255.0
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055) * 255.0


def blur(x, r=6):
    """a box blur (r px): what is left of a difference after the renderer's sample noise is averaged out"""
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
    out = Image.new('RGB', (sum(i.width for i in ims) + gap * (len(ims) - 1), h), (24, 24, 24))
    x = 0
    for i in ims:
        out.paste(i, (x, 0))
        x += i.width + gap
    return out


def col(ims, gap=6):
    w = max(i.width for i in ims)
    out = Image.new('RGB', (w, sum(i.height for i in ims) + gap * (len(ims) - 1)), (24, 24, 24))
    y = 0
    for i in ims:
        out.paste(i, (0, y))
        y += i.height + gap
    return out


plus = Image.open(os.path.join(D, 'remaster_1920x1080.png')).convert('RGB')
v2 = Image.open(V2).convert('RGB')
plus.save(os.path.join(D, 'v2_plus_f1429.png'))
row([label(v2, 'v2 (field 1429)'), label(plus, 'v2+ (phase 1: sidewalks and kerbs, facade wash, buildings)')]).save(os.path.join(D, 'v2_vs_v2plus_f1429.png'))

# ---- unchanged regions
a, b, r = load(V2), np.asarray(plus).astype(np.float32), load(V2R)
ma, mb = load(os.path.join(D, 'regions_v2.png'), 'RGBA'), load(os.path.join(D, 'regions_v2plus.png'), 'RGBA')


def cls(m, name):
    if name == 'sky':
        return m[..., 3] < 128
    c = enc(REG[name])
    return (m[..., 3] >= 128) & (np.abs(m[..., :3] - c).max(-1) < 6)


dm = blur(np.abs(a - b).mean(-1) * 0 + (a - b).mean(-1))   # (signed, then blurred: noise averages out, a real change stays)
changed = cls(mb, 'buildings') | cls(mb, 'sidewalk') | cls(ma, 'buildings') | cls(ma, 'sidewalk')
far = blur(changed.astype(np.float64), 40) == 0   # (more than 40 px from any surface phase 1 changed: past the bloom and the edges)
lines = ['region\tpixels\tv2+ vs v2\tv2 re-render vs v2 (floor)\t99th pct v2+ vs v2\tblurred (13 px) signed diff, mean abs\tpixels >40 px from a changed surface\tthere: v2+ vs v2\tthere: blurred']
for name in CHECK + [k for k in REG if k not in CHECK]:
    sel = cls(ma, name) & cls(mb, name)
    n = int(sel.sum())
    if n == 0:
        lines.append(f'{name}\t0\t-\t-\t-')
        continue
    d = np.abs(a - b).mean(-1)[sel]
    f = np.abs(a - r).mean(-1)[sel]
    lines.append(f'{name}\t{n}\t{d.mean():.3f}\t{f.mean():.3f}\t{np.percentile(d, 99):.1f}\t{np.abs(dm[sel]).mean():.3f}\t{int((sel & far).sum())}\t{np.abs(a - b).mean(-1)[sel & far].mean() if (sel & far).any() else float('nan'):.3f}\t{np.abs(dm[sel & far]).mean() if (sel & far).any() else float('nan'):.3f}')
lines.append(f'whole frame\t{a.shape[0] * a.shape[1]}\t{np.abs(a - b).mean():.3f}\t{np.abs(a - r).mean():.3f}\t-\t{np.abs(dm).mean():.3f}')
open(os.path.join(D, 'unchanged.tsv'), 'w').write('\n'.join(lines) + '\n')
print('\n'.join(lines))

# ---- building crops
gl, n64 = Image.open(GL).convert('RGB'), Image.open(N64).convert('RGB')
bm = load(os.path.join(D, 'buildings.png'))
os.makedirs(os.path.join(D, 'crops'), exist_ok=True)
for ln in open(os.path.join(D, 'buildings.tsv')):
    k, *c = ln.split()
    sel = np.abs(bm - enc([int(x) for x in c])).max(-1) < 4
    n = int(sel.sum())
    if n < 40:
        print('CROP', k, 'not in view (%d px)' % n)
        continue
    ys, xs = np.nonzero(sel)
    pad = 24
    box = (max(0, xs.min() - pad), max(0, ys.min() - pad), min(1920, xs.max() + pad + 1), min(1080, ys.max() + pad + 1))
    s = min(4.0, 360.0 / (box[3] - box[1]), 900.0 / (box[2] - box[0]))
    sz = (max(1, int((box[2] - box[0]) * s)), max(1, int((box[3] - box[1]) * s)))
    tiles = [label(im.crop(box).resize(sz, Image.LANCZOS), t) for im, t in ((plus, 'v2+'), (v2, 'v2'), (gl, 'original GL'), (n64, 'original N64'))]
    top = row(tiles[:2])
    mid = row(tiles[2:])
    parts = [top, mid]
    pc = PIECE.get(k)
    if pc and os.path.exists(os.path.join(D, 'closeups', pc + '_base.png')):
        parts.append(row([label(Image.open(os.path.join(D, 'closeups', pc + '_base.png')).convert('RGB'), 'original piece, its texels flat'),
                          label(Image.open(os.path.join(D, 'closeups', pc + '_night.png')).convert('RGB'), 'v2+ piece, square-on, night')]))
    col(parts).save(os.path.join(D, 'crops', k + '.png'))
    print('CROP', k, n, 'px, box', box)

# ---- the sidewalk and its kerb
box = (260, 380, 1500, 640)
sz = (box[2] - box[0], box[3] - box[1])
col([label(im.crop(box), t) for im, t in ((plus, 'v2+: the lamps\' sidewalk, slabs, kerb and gutter'), (v2, 'v2'), (n64, 'original N64'), (gl, 'original GL'))]).save(os.path.join(D, 'sidewalk_kerb_f1429.png'))
zb = (700, 440, 1100, 560)
row([label(im.crop(zb).resize((800, 240), Image.LANCZOS), t) for im, t in ((plus, 'v2+ 2x'), (v2, 'v2 2x'))]).save(os.path.join(D, 'sidewalk_kerb_zoom_f1429.png'))
