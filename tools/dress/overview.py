"""tools/dress/overview.py -- an offline picture of a stretch's dressing over the dumped scenery, from any viewpoint (wide shots for
judging density, side views for spotting anything not on a surface). Flat-shaded triangles (painter's order), tubes as coloured lines,
signs as their outlines. Not the game's renderer: the geometry is what RUSH_LOOK_DUMP saw.

  python3 -I tools/dress/overview.py LOG DRESS.json --frames 100:1000 --eye x y z --at x y z --out view.png [--fov 60]
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_parse as dp  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log'); ap.add_argument('dress')
    ap.add_argument('--frames', default='0:100000')
    ap.add_argument('--eye', nargs=3, type=float, required=True)
    ap.add_argument('--at', nargs=3, type=float, required=True)
    ap.add_argument('--fov', type=float, default=60)
    ap.add_argument('--size', nargs=2, type=int, default=[1600, 900])
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    lo, hi = map(int, a.frames.split(':'))
    tris = np.concatenate([f['tris'] for f in dp.parse(a.log) if lo <= f['frame'] <= hi and len(f['tris'])])
    q = np.round(tris.reshape(len(tris), -1) * 2).astype(np.int64)
    _, u = np.unique(q, axis=0, return_index=True)
    tris = tris[np.sort(u)]
    d = json.load(open(a.dress))
    W, H = a.size
    eye, at = np.array(a.eye), np.array(a.at)
    f = at - eye; f /= np.linalg.norm(f)
    r = np.cross(f, [0, 1, 0]); r /= np.linalg.norm(r)
    up = np.cross(r, f)
    k = (H / 2) / np.tan(np.radians(a.fov) / 2)

    def proj(p):
        v = np.asarray(p) - eye
        z = v @ f
        return np.stack([W / 2 + (v @ r) * k / np.maximum(z, 1e-3), H / 2 - (v @ up) * k / np.maximum(z, 1e-3)], -1), z

    img = Image.new('RGB', (W, H), (8, 10, 18))
    dr = ImageDraw.Draw(img)
    n = np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0])
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
    light = 0.35 + 0.5 * np.abs(n @ np.array([0.3, 0.8, 0.5]) / np.linalg.norm([0.3, 0.8, 0.5]))
    pts, z = proj(tris.reshape(-1, 3))
    pts = pts.reshape(-1, 3, 2); z = z.reshape(-1, 3)
    order = np.argsort(-z.mean(1))
    for i in order:
        if (z[i] < 1).any():
            continue
        g = int(70 * light[i])
        dr.polygon([tuple(p) for p in pts[i]], fill=(g, g, int(g * 1.1)))
    for t in d.get('neon', []):
        p, zz = proj(np.array(t['points']))
        if (zz > 1).all():
            c = tuple(int(255 * min(1, x)) for x in t['colour'])
            dr.line([tuple(x) for x in p], fill=c, width=3)
    for s in d.get('signs', []):
        p, zz = proj(np.array(s['mount'][:4] if len(s['mount']) >= 4 else s['mount']))
        if (zz > 1).all():
            dr.line([tuple(x) for x in p] + ([tuple(p[0])] if len(p) >= 4 else []), fill=(255, 255, 255), width=2)
    img.save(a.out)


if __name__ == '__main__':
    main()
