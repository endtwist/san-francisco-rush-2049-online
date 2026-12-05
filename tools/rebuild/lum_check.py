"""tools/rebuild/lum_check.py -- (phase 1h lane 5) the luminance target: each region of a drive frame (road, building walls, windows,
sky) against the original GL frame at the same field, from tools/rebuild/lum_classes.py's region map. The value is the region's
median Rec.709 luma of the sRGB pixels (0-255); the lit-window value is the 90th percentile (the lit panes, not the dark ones), the chevron boards' the 75th (their strokes). GL's HUD
boxes are left out. A region passes within +-15% of GL's (or within 4 levels, for very dark regions).
  python tools/rebuild/lum_check.py GL.png OURS.png CLASSES.npy [LABEL]  -> one TSV row per region"""
import sys
import numpy as np
from PIL import Image

NAMES = {1: 'road', 2: 'wall', 3: 'window', 4: 'sky', 5: 'chevron'}
Q = {'window': 90, 'chevron': 75}   # (the lit panes; the chevrons' strokes, not the board between them)


def luma(path, W, H):
    a = np.asarray(Image.open(path).convert('RGB').resize((W, H), Image.BILINEAR), np.float32)
    return a @ np.array([0.2126, 0.7152, 0.0722], np.float32)


def hud_mask(W, H):
    m = np.ones((H, W), bool)
    ys, xs = np.mgrid[0:H, 0:W] / np.array([H, W])[:, None, None]
    m &= ~((xs < 0.06) & (ys < 0.9))                    # (speedometer, the left bar)
    m &= ~((xs > 0.72) & (ys < 0.78))                   # (lap, coins, the map, the timer)
    m &= ~((xs > 0.25) & (xs < 0.75) & (ys < 0.12))     # (the start's banner line)
    return m


def check(gl, ours, cls, label=''):
    c = np.load(cls)
    H, W = c.shape
    a, b = luma(gl, W, H), luma(ours, W, H)
    keep = hud_mask(W, H)
    rows = []
    for k, n in NAMES.items():
        m = (c == k) & keep
        if m.sum() < 8:
            rows.append((label, n, int(m.sum()), None, None, None, 'n/a'))
            continue
        q = Q.get(n, 50)
        va, vb = float(np.percentile(a[m], q)), float(np.percentile(b[m], q))
        ok = abs(vb - va) <= max(0.15 * va, 4.0)
        rows.append((label, n, int(m.sum()), round(va, 1), round(vb, 1), round(vb / max(va, 1e-3), 2), 'PASS' if ok else 'FAIL'))
    return rows


if __name__ == '__main__':
    for r in check(*sys.argv[1:5]):
        print('\t'.join(str(x) for x in r))
