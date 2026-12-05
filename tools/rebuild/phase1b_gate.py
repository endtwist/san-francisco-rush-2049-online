"""tools/rebuild/phase1b_gate.py -- phase 1b's layout gate: does each building's rebuild have the original's layout?

  python -I tools/rebuild/phase1b_gate.py GATE_DIR        (oneframe.py gate1b's renders: <key>_orig.png, <key>_ours.png, <key>.json)

Both renders (the original's face, its texels flat; ours, its own materials under a soft sky and a sun from above the street in
front, the light the original's painter shaded by: its depth gives the shadows the original paints) are taken
down to the face's texel size on the pixels the original covers, and each pixel classed against that image's own wall (its median
lightness): dark (under 0.6 of it: an opening, a shadowed recess, a pier's shade), light (over 1.6 of it: lit glass, light trim),
or wall. Paint colours do not count (our cream trim on a dark wall, the original's night palette), the layout does:
  edges      correlation of their edge maps (Sobel magnitude, at about a texel's blur)
  occupancy  per 4x4-texel cell, the share whose majority class agrees
  recall     of the original's cells that are not wall (its openings, piers, bands), the share where ours has something that is not
             wall in that cell or next to it: an opening, pier or bay the texture has and ours lacks lowers it
  blank      the share of all cells where the original has something and ours has plain wall in that cell and all round it
  tiling     a repeating texture in ours: the strongest peak of the autocorrelation of our wall's fine detail (high-passed, at the
             render's own resolution, away from the origin), less the original's own (its architecture repeats too: only a repeat
             ours has and the original lacks counts); over 0.15 is a visible repeat
  verdict    pass: recall >= 0.6, blank <= 0.15, occupancy >= 0.4 and tiling <= 0.15; else LOOK (looked at, and said what it is in
             the README)
Writes GATE_DIR/gate.tsv and GATE_DIR/<key>_gate.png (the original's class map, ours, and the original's cells ours misses in red).
"""
import json
import os
import sys

import numpy as np
from PIL import Image

D = sys.argv[1]
LUMW = np.array([0.2126, 0.7152, 0.0722])


def load(p, size):
    a = np.asarray(Image.open(p).convert('RGBA').resize(size, Image.BOX)).astype(np.float64) / 255
    return a[..., :3] @ LUMW, a[..., 3]


def box(x, r):
    k = 2 * r + 1
    p = np.pad(x, r, mode='edge')
    c = np.pad(np.cumsum(np.cumsum(p, 0), 1), ((1, 0), (1, 0)))
    return (c[k:, k:] - c[:-k, k:] - c[k:, :-k] + c[:-k, :-k]) / (k * k)


def classes(x, m):
    w = np.median(x[m])
    c = np.ones(x.shape, int)
    c[x < 0.6 * w] = 0
    c[x > 1.6 * w + 0.02] = 2
    return c


def sobel(x):
    gx = np.zeros_like(x)
    gy = np.zeros_like(x)
    gx[:, 1:-1] = x[:, 2:] - x[:, :-2]
    gy[1:-1] = x[2:] - x[:-2]
    return np.hypot(gx, gy)


def acpeak(x, m):
    """the strongest autocorrelation peak of x's fine detail on m, 8 px or more from the origin, up to a third of the image"""
    hp = (x - box(x, 6)) * m
    hp = hp - hp[m > 0].mean() * m
    F = np.fft.rfft2(hp, s=(2 * x.shape[0], 2 * x.shape[1]))
    ac = np.fft.irfft2(F * np.conj(F))[:x.shape[0], :x.shape[1]]
    cnt = np.fft.irfft2(np.abs(np.fft.rfft2(m.astype(float), s=(2 * x.shape[0], 2 * x.shape[1]))) ** 2)[:x.shape[0], :x.shape[1]]
    ac = ac / np.maximum(cnt, 1) / max(ac[0, 0] / max(cnt[0, 0], 1), 1e-12)
    yy, xx = np.mgrid[:x.shape[0], :x.shape[1]]
    ok = (np.hypot(yy, xx) >= 8) & (yy < x.shape[0] // 3) & (xx < x.shape[1] // 3) & (cnt > 0.25 * cnt[0, 0])
    return float(ac[ok].max()) if ok.any() else 0.0


def tiling(k):
    a = np.asarray(Image.open(os.path.join(D, k + '_orig.png')).convert('RGBA')).astype(np.float64) / 255
    b = np.asarray(Image.open(os.path.join(D, k + '_ours.png')).convert('RGBA')).astype(np.float64) / 255
    m = a[..., 3] > 0.5
    la, lb = a[..., :3] @ LUMW, b[..., :3] @ LUMW
    # (our wall only: the pixels near our own median, away from openings and trim)
    w = np.median(lb[m])
    mw = m & (np.abs(lb - w) < 0.35 * w + 0.01)
    if mw.sum() < 400:
        return 0.0
    return acpeak(lb, mw) - acpeak(la, m)


rows = ['key\tpiece\ttexels\tedges\toccupancy\trecall\tblank\ttiling\tverdict']
for f in sorted(os.listdir(D)):
    if not f.endswith('.json'):
        continue
    j = json.load(open(os.path.join(D, f)))
    k = j['key']
    tw, th = j['texels']
    s = max(1, int(np.ceil(48 / max(1, min(tw, th)))))
    size = (max(8, tw * s), max(8, th * s))
    a, am = load(os.path.join(D, k + '_orig.png'), size)
    b, bm = load(os.path.join(D, k + '_ours.png'), size)
    m = am > 0.5
    if m.sum() < 16:
        continue
    ab, bb = box(a, max(1, s // 2)), box(b, max(1, s // 2))
    ea, eb = sobel(ab)[m], sobel(bb)[m]
    ea, eb = ea - ea.mean(), eb - eb.mean()
    edges = float((ea * eb).sum() / max(np.sqrt((ea * ea).sum() * (eb * eb).sum()), 1e-9))
    ca, cb = classes(ab, m), classes(bb, m)
    cs = 4 * s
    ny, nx = size[1] // cs, size[0] // cs
    A = -np.ones((ny, nx), int)
    Bc = -np.ones((ny, nx), int)
    for iy in range(ny):
        for ix in range(nx):
            sl = (slice(iy * cs, (iy + 1) * cs), slice(ix * cs, (ix + 1) * cs))
            if m[sl].mean() < 0.6:
                continue
            A[iy, ix] = np.bincount(ca[sl].ravel(), minlength=3).argmax()
            Bc[iy, ix] = np.bincount(cb[sl].ravel(), minlength=3).argmax()
    v = A >= 0
    occ = float((A[v] == Bc[v]).mean()) if v.any() else 0.0
    some = (A != 1) & v
    ours_some = (Bc != 1) & (Bc >= 0)
    near = np.zeros_like(ours_some)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            near |= np.roll(np.roll(ours_some, dy, 0), dx, 1)
    recall = float(near[some].mean()) if some.any() else 1.0
    miss = some & ~near
    blank = float(miss.sum() / max(1, v.sum()))
    til = tiling(k)
    ok = recall >= 0.6 and blank <= 0.15 and occ >= 0.4 and til <= 0.15
    rows.append(f'{k}\t{j["piece"]}\t{tw}x{th}\t{edges:.3f}\t{occ:.3f}\t{recall:.3f}\t{blank:.3f}\t{til:.3f}\t{"pass" if ok else "LOOK"}')
    pal = np.array([[30, 30, 60], [120, 120, 120], [250, 230, 150]], np.uint8)
    sc = max(1, 300 // max(1, ny))
    ia = Image.fromarray(np.where(A[..., None] >= 0, pal[np.clip(A, 0, 2)], 0).astype(np.uint8)).resize((nx * sc, ny * sc), Image.NEAREST)
    ib = Image.fromarray(np.where(Bc[..., None] >= 0, pal[np.clip(Bc, 0, 2)], 0).astype(np.uint8)).resize((nx * sc, ny * sc), Image.NEAREST)
    mm = np.where(miss[..., None], np.array([255, 0, 0], np.uint8), np.asarray(Image.fromarray(np.where(A[..., None] >= 0, pal[np.clip(A, 0, 2)], 0).astype(np.uint8))))
    im_ = Image.fromarray(mm.astype(np.uint8)).resize((nx * sc, ny * sc), Image.NEAREST)
    out = Image.new('RGB', (ia.width * 3 + 12, ia.height), (20, 20, 20))
    for i_, x_ in enumerate((ia, ib, im_)):
        out.paste(x_, (i_ * (ia.width + 6), 0))
    out.save(os.path.join(D, k + '_gate.png'))
open(os.path.join(D, 'gate.tsv'), 'w').write('\n'.join(rows) + '\n')
print('\n'.join(rows))
