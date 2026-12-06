"""Night brightness by region (scene-spec 1.5: each region within +-15% of the original's): the GL reference vs our in-place
render, over world-space quads the record lists ('lum_regions': name -> four world corners), per field.

usage: python3.13 tools/objects/lum.py <id> [field ...]     (Pillow + numpy; writes rebuild-assets/objects/<id>/lum.json)
Reports per region: mean linear luminance of the region (all pixels), of its darker 80 % (the wall) and of its brightest 5 %
(lit windows), GL vs ours and the ratio; and the mean sRGB colour of the wall pixels (the darker 80 %), to compare the hue."""
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402


def lin(a):
    a = a / 255.0
    return np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)


def lum(img):
    a = lin(np.asarray(img.convert('RGB')).astype(np.float64))
    return a @ np.array([0.2126, 0.7152, 0.0722])


def stats(L, mask, rgb=None):
    v = np.sort(L[mask])
    if v.size < 50:
        return None
    n = v.size
    out = dict(mean=float(v.mean()), wall=float(v[:int(n * 0.8)].mean()), lit=float(v[int(n * 0.95):].mean()), px=int(n))
    if rgb is not None:
        lm, cm = L[mask], rgb[mask]
        wall = cm[lm <= v[int(n * 0.8) - 1]]
        out['wall_srgb'] = [round(float(c), 1) for c in wall.mean(axis=0)]
    return out


def main():
    oid = sys.argv[1]
    rec = C.load_record(oid)
    fields = [int(f) for f in sys.argv[2:]] or [int(f) for f in rec.get('fields', [1381, 1387])]
    out = {}
    for f in fields:
        ours_p = os.path.join(C.obj_dir(oid), 'renders', '%s_inplace_f%d.jpg' % (oid, f))
        gl_p = os.path.join(C.GL_DIR, 'gl_f%06d.png' % f)
        if not os.path.exists(ours_p):
            continue
        ig, io = Image.open(gl_p).convert('RGB'), Image.open(ours_p).convert('RGB')
        Lg, Lo = lum(ig), lum(io)
        Cg, Co = np.asarray(ig).astype(np.float64), np.asarray(io).astype(np.float64)
        mp = os.path.join(C.obj_dir(oid), 'renders', '%s_mask_f%d.png' % (oid, f))
        vis = np.asarray(Image.open(mp).convert('L')) > 128 if os.path.exists(mp) else np.ones(Lg.shape, bool)
        H, W = Lg.shape
        out[f] = {}
        for name, quad in rec.get('lum_regions', {}).items():
            pp = C.project(f, quad)
            if any(p is None for p in pp):
                continue
            m = Image.new('L', (W, H), 0)
            ImageDraw.Draw(m).polygon([tuple(p) for p in pp], fill=255)
            # the HUD's fixed areas are not scenery: leave out the top-right lap/coin counters and the map
            mk = (np.asarray(m) > 0) & vis
            for x0, y0, x1, y1 in rec.get('hud_boxes', [[1600, 20, 1920, 420], [1520, 380, 1880, 800], [0, 0, 260, 220]]):
                mk[y0:y1, x0:x1] = False
            sg, so = stats(Lg, mk, Cg), stats(Lo, mk, Co)
            if not sg or not so:
                continue
            out[f][name] = dict(gl=sg, ours=so, ratio={k: round(so[k] / max(sg[k], 1e-6), 3) for k in ('mean', 'wall', 'lit')})
            print(f, name, 'px', sg['px'], ' '.join('%s %.4f/%.4f=%.2f' % (k, sg[k], so[k], so[k] / max(sg[k], 1e-6))
                                                    for k in ('mean', 'wall', 'lit')),
                  ' wall sRGB GL %s ours %s' % (sg['wall_srgb'], so['wall_srgb']))
    with open(os.path.join(C.obj_dir(oid), 'lum.json'), 'w') as fh:
        json.dump(out, fh, indent=1)


if __name__ == '__main__':
    main()
