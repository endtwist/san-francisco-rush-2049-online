#!/usr/bin/env python3
"""tools/remaster/ui_blender/ui_pieces.py -- ui_render.py's renders as menu_hd.py's pieces.

  ui_pieces.py RENDER_DIR PIECES_DIR [--texels 16]

Each RENDER_DIR/<record>.png is the piece as the camera saw it (display orientation, framed on the texture's rectangle);
<record>.json says the texture's N64 size and whether its rows are flipped. The piece is resized to --texels pixels per texel,
its rows put in texel order (t grows with the model's z, which is down the render), and, for the opaque textures, the pixels
the render left empty (outside the piece's outline: corners the game's mesh never shows, the rows above the pills) filled
from the nearest drawn ones (push-pull), so filtering at the outline never mixes in black. The arrow keeps its alpha, its
empty pixels coloured the same way. A pill texture's rows above the pill (t < 9, which its face never shows) are made
near black: the smooth pills' walls sample them (ui_meshes.py). Writes PIECES_DIR/<record>.png for `menu_hd.py --pieces PIECES_DIR`.
Needs numpy and Pillow (as menu_hd.py).
"""
import argparse
import json
import os

import numpy as np
from PIL import Image


DARK = (0.012, 0.014, 0.022)   # the pills' walls: near black, as the N64's dark edges


def push_pull(rgb, a):
    """fill colour where alpha is 0 from the drawn pixels nearby: a premultiplied pyramid, coarse levels filling the fine"""
    levels = [(rgb * a[..., None], a)]
    while min(levels[-1][1].shape) > 1:
        c, w = levels[-1]
        h2, w2 = (c.shape[0] + 1) // 2 * 2, (c.shape[1] + 1) // 2 * 2
        c = np.pad(c, ((0, h2 - c.shape[0]), (0, w2 - c.shape[1]), (0, 0)), mode='edge')
        w = np.pad(w, ((0, h2 - w.shape[0]), (0, w2 - w.shape[1])), mode='edge')
        levels.append(((c[0::2, 0::2] + c[1::2, 0::2] + c[0::2, 1::2] + c[1::2, 1::2]) / 4,
                       (w[0::2, 0::2] + w[1::2, 0::2] + w[0::2, 1::2] + w[1::2, 1::2]) / 4))
    c, w = levels[-1]
    filled = c / np.maximum(w, 1e-6)[..., None]
    for c, w in reversed(levels[:-1]):
        up = np.repeat(np.repeat(filled, 2, 0), 2, 1)[:c.shape[0], :c.shape[1]]
        here = c / np.maximum(w, 1e-6)[..., None]
        k = np.clip(w, 0, 1)[..., None]
        filled = here * k + up * (1 - k)
    return filled


def piece(render_png, meta, texels):
    img = Image.open(render_png).convert('RGBA')
    tw, th = meta['texture_size']
    size = (tw * texels, th * texels)
    # resize premultiplied (no dark fringes from the transparent black around the outline)
    a = np.asarray(img, np.float32) / 255
    pm = np.concatenate([a[..., :3] * a[..., 3:], a[..., 3:]], -1)
    pm = np.stack([np.asarray(Image.fromarray(pm[..., k]).resize(size, Image.LANCZOS)) for k in range(4)], -1)
    pm = np.clip(pm, 0, 1)
    alpha = pm[..., 3]
    rgb = pm[..., :3] / np.maximum(alpha, 1e-6)[..., None]
    if meta.get('flip_rows'):
        rgb, alpha = rgb[::-1], alpha[::-1]
    filled = push_pull(np.clip(rgb, 0, 1), alpha)
    if meta.get('alpha'):
        rgb = np.where(alpha[..., None] > 0.004, rgb, filled)
        out = np.concatenate([rgb, alpha[..., None]], -1)
    else:   # opaque: the drawn piece over its own fill
        rgb = rgb * alpha[..., None] + filled * (1 - alpha[..., None])
        out = np.concatenate([rgb, np.ones_like(alpha)[..., None]], -1)
    if meta.get('dark_rows'):     # texel rows the model's own surface never shows: the pills' walls sample them (ui_meshes.py)
        out[:meta['dark_rows'] * texels, :, :3] = DARK
    return Image.fromarray((np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('renders')
    ap.add_argument('pieces')
    ap.add_argument('--texels', type=int, default=16)
    a = ap.parse_args()
    os.makedirs(a.pieces, exist_ok=True)
    for f in sorted(os.listdir(a.renders)):
        if not f.endswith('.json'):
            continue
        meta = json.load(open(os.path.join(a.renders, f)))
        record = meta['record'].lower()
        out = piece(os.path.join(a.renders, record + '.png'), meta, a.texels)
        out.save(os.path.join(a.pieces, record + '.png'))
        print(f'[ui_pieces] {record}: {out.size[0]}x{out.size[1]}')


if __name__ == '__main__':
    main()
