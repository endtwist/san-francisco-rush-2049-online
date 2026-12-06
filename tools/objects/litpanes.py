"""Lit windows in game (scene-spec 1.5 and 2-Night): colour and brightness of matched lit panes, the GL reference vs our in-place
render. Pixel boxes, not world quads: around some objects the GL captures and the camera files disagree by tens of pixels
(B133: ~50 px in f1381), so each pane has its own box in each image, read off the two frames by eye.

usage: python3.13 tools/objects/litpanes.py <id>     (Pillow + numpy; record.json 'lit_panes': [{field, name, gl: box, ours: box}])
Prints per pane the mean sRGB and CIE L* of the whole box and of its brightest 30 % (the glass between the bars), and the
linear-luminance ratio ours / GL; writes rebuild-assets/objects/<id>/litpanes.json."""
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402

W = np.array([0.2126, 0.7152, 0.0722])


def lin(a):
    a = a / 255.0
    return np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)


def lstar(y):
    return 116 * y ** (1 / 3) - 16 if y > 0.008856 else 903.3 * y


def measure(path, box):
    a = np.asarray(Image.open(path).convert('RGB')).astype(float)[box[1]:box[3], box[0]:box[2]].reshape(-1, 3)
    y = lin(a) @ W
    top = a[np.argsort(y)[-max(1, len(y) * 3 // 10):]]
    m, t = a.mean(0), top.mean(0)
    return dict(rgb=[round(v) for v in m], L=round(lstar(float(lin(m) @ W)), 1), Y=float(y.mean()),
                top_rgb=[round(v) for v in t], top_L=round(lstar(float(lin(t) @ W)), 1))


def main():
    oid = sys.argv[1]
    rec = C.load_record(oid)
    out = []
    for p in rec.get('lit_panes', []):
        f = int(p['field'])
        g = measure(os.path.join(C.GL_DIR, 'gl_f%06d.png' % f), p['gl'])
        o = measure(os.path.join(C.obj_dir(oid), 'renders', '%s_inplace_f%d.jpg' % (oid, f)), p['ours'])
        r = round(o['Y'] / max(g['Y'], 1e-9), 3)
        out.append(dict(field=f, name=p['name'], gl=g, ours=o, luminance_ratio=r))
        print('f%d %-14s GL %s L* %.1f (top %s L* %.1f) | ours %s L* %.1f (top %s L* %.1f) | Y ratio %.2f' % (
            f, p['name'], g['rgb'], g['L'], g['top_rgb'], g['top_L'], o['rgb'], o['L'], o['top_rgb'], o['top_L'], r))
    with open(os.path.join(C.obj_dir(oid), 'litpanes.json'), 'w') as fh:
        json.dump(out, fh, indent=1)


if __name__ == '__main__':
    main()
