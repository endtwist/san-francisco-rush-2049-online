"""tools/rebuild/piece_gain.py -- (phase 1h lane 7) the per-piece wall and ground gain table for oneframe.py render --piece-gain: for every
original piece whose wall or road (lum_classes regions 2 and 1) covers at least MINPX pixels of a drive frame, the ratio of GL's median luma to ours
there, turned into a base-colour gain (luma is sRGB: gain ~ ratio^EXP, damped below 2.2) and multiplied into the table's previous gain. A piece seen
in several frames takes the geometric mean. Gains are held to [0.15, 6].

  python tools/rebuild/piece_gain.py TABLE.json OURS_PATTERN(with {f}) OMAP_PATTERN(with {f}) CLS_PATTERN(with {f}) FIELD...
  (OMAP: an ID map of OUR rendered objects through the field's camera, .npy + .txt: id, name, share -- the gain is keyed by the
  object the frame shows there, of_n64_..., since a rebuilt piece can stand where another original piece was)"""
import json
import os
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
GL = os.path.join(HERE, '..', '..', 'rebuild-assets', 'ingame', 'captures', 'gl', 'gl_f%06d.png')
MINPX = 120
EXP = float(os.environ.get('GAIN_EXP', '1.2'))   # (luma ~ light^(1/2.2); 1.2, damped: the washes and the fill share a piece)
SKIP = ('5c07', '4171', 'e5e5', '49e3', '7075', 'a304', '751e', '0b71', '18ba')   # (the flags and the checker, the boards,
# the ground and the trees: drawn as the game draws them or not facades)
L = np.array([0.2126, 0.7152, 0.0722])


def main():
    tbl_p, ours_p, om_p, cls_p = sys.argv[1:5]
    fields = [int(x) for x in sys.argv[5:]]
    tbl = json.load(open(tbl_p)) if os.path.exists(tbl_p) else {}
    acc = {}
    for f in fields:
        ids = np.load(om_p.format(f=f) + '.npy')
        H, W = ids.shape
        names = {int(l.split('\t')[0]): l.split('\t')[1] for l in open(om_p.format(f=f) + '.txt')}
        c = np.asarray(Image.fromarray(np.load(cls_p.format(f=f)).astype(np.uint8)).resize((W, H), Image.NEAREST))
        A = np.asarray(Image.open(GL % f).convert('RGB').resize((W, H)), np.float32) @ L
        B = np.asarray(Image.open(ours_p.format(f=f)).convert('RGB').resize((W, H)), np.float32) @ L
        for k in np.unique(ids[(c == 1) | (c == 2)]):
            m = ((c == 1) | (c == 2)) & (ids == k)
            if m.sum() < MINPX or names[k] == '-' or any(t in names[k] for t in SKIP):
                continue
            a, b = float(np.median(A[m])), float(np.median(B[m]))
            r = (max(a, 2.0) / max(b, 2.0)) ** EXP
            acc.setdefault(names[k], []).append(r)
    for n, rs in sorted(acc.items()):
        g = float(np.clip(tbl.get(n, 1.0) * np.exp(np.mean(np.log(rs))), 0.15, 6.0))
        print('PIECE_GAIN %-32s %.3f -> %.3f' % (n, tbl.get(n, 1.0), g))
        tbl[n] = round(g, 3)
    json.dump(tbl, open(tbl_p, 'w'), indent=1, sort_keys=True)


if __name__ == '__main__':
    main()
