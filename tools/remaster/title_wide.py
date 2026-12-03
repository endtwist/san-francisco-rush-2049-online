#!/usr/bin/env python3
"""tools/remaster/title_wide.py -- the title screen's picture for a wide window, into a pack's local/ folder.

  tools/remaster/title_wide.py PACK_DIR [--aspect 2.4]

The page's loading screen covers the window with the title picture (web/tools/title_art.py from the pack's title strips,
web/shell/site.css .loader-art: as wide as the window, its top on the window's top). With the remaster look the game's title
screen does the same (hle_backdrop.c, RHLEBackdrop.swift: a "covering" wide picture), so the page and the game meet without a
jump. This writes:
  PACK_DIR/local/wide/<KEY>.png    the picture (the same pixels as the page's, title_art.picture) with its sides extended for windows
                                   wider than the picture shows at (up to --aspect): each side the picture's edge mirrored, blurred
                                   more and darkened toward the outside, so nothing is stretched;
  PACK_DIR/local/wide/<KEY>.cover  "picture X Y W H rows R look 1": the picture's rectangle in it, the share of its height a window
                                   keeps (9/11: what the page shows at 16:9, the logo and the cars), and the page's look (its
                                   brightness, saturation, vignette and bottom fade, drawn by the renderer in window terms).
KEY is the first title strip's texture key (the renderers look the wide picture up by the keys of the background's textures).
Game art: PACK_DIR/local is not committed (.gitignore). Needs Pillow and numpy.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'web', 'tools'))
import title_art  # noqa: E402

ROWS = 9.0 / 11.0          # the share of the picture's height on a 16:9 window (the page's framing)
SHADE_FAR = 0.55           # the extension's brightness at its outer edge
BLUR_FAR = 48.0            # its blur radius there, in picture pixels at 8x (scaled with the picture)


def extend(art, side):
    """art with `side` pixels added on each side: the edge mirrored, blurred and darkened outward"""
    w, h = art.size
    if side <= 0:
        return art
    levels = [art]
    radii = [0.0, 0.25, 0.5, 0.75, 1.0]
    scale = art.width / 2560.0
    blurred = [np.asarray(art.filter(ImageFilter.GaussianBlur(r * BLUR_FAR * scale)) if r else art).astype(np.float32) for r in radii]
    out = np.zeros((h, w + 2 * side, 3), np.float32)
    out[:, side:side + w] = blurred[0]
    for k in range(side):
        t = (k + 1) / side                                   # 0 at the seam, 1 at the outer edge
        src = min(k, w - 1)                                  # mirrored at the seam
        f = t * (len(radii) - 1)
        i = min(int(f), len(radii) - 2)
        a = f - i
        shade = 1.0 + (SHADE_FAR - 1.0) * t
        left = (blurred[i][:, src] * (1 - a) + blurred[i + 1][:, src] * a) * shade
        right = (blurred[i][:, w - 1 - src] * (1 - a) + blurred[i + 1][:, w - 1 - src] * a) * shade
        out[:, side - 1 - k] = left
        out[:, side + w + k] = right
    return Image.fromarray(np.clip(out + 0.5, 0, 255).astype(np.uint8))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('pack', help='the pack folder (writes PACK/local/wide)')
    ap.add_argument('--aspect', type=float, default=2.4, help='the widest window the extension covers (default 2.4: 21:9)')
    a = ap.parse_args()
    art, scale, local = title_art.picture(a.pack)
    if not local:
        sys.exit('error: no title strips in ' + os.path.join(a.pack, 'local', 'textures') + ' (tools/remaster/title_hd.py first)')
    w, h = art.size
    need = a.aspect * ROWS * h                               # the picture's pixels across the widest window
    side = max(0, int(np.ceil((need - w) / 2)))
    wide = extend(art, side)
    key = title_art.title_strips()[0][0]
    out = os.path.join(a.pack, 'local', 'wide')
    os.makedirs(out, exist_ok=True)
    wide.save(os.path.join(out, key + '.png'), optimize=True)
    with open(os.path.join(out, key + '.cover'), 'w') as f:
        f.write(f'picture {side} 0 {w} {h} rows {ROWS:.6f} look 1\n')
    print(f'[title_wide] {out}/{key}.png {wide.width}x{wide.height}: the {w}x{h} picture ({scale}x), {side} px added each side; '
          f'{key}.cover')


if __name__ == '__main__':
    main()
