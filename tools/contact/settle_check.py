"""tools/contact/settle_check.py -- no pop at a takeoff or a landing: how far render2 moves a wheel from one frame to the next beyond how
the game moves it, over the recorded drive.

  python3 -I tools/contact/settle_check.py CONTACTS.ndjson OUT.json

CONTACTS.ndjson   tools/contact/replay.sh r2 (18 floats a wheel: render2_wheel_contacts; [16] the game's height of the tyre over its road,
                  0 on the ground, [17] how far render2 let the wheel down)
Each wheel is followed from frame to frame (the nearest wheel of the same car within 1.3 m of where it was, a
field or two on: a car moves a metre a frame at speed). The step is the
change from one frame to the next of the drawn tyre's height over the surface drawn under it less the game's height of that tyre over its
road (0 where render2 draws the tyre as the physics has it): a pop is a jump the physics' own motion does not make. Steps
are split by what the game's tyre did between the two frames: on the ground both, in the air both, a takeoff, a landing. Writes the
p50, p95, p99 and max |step| (cm) of each and the 10 largest takeoff / landing steps.
"""
import json
import sys

import numpy as np


def main():
    src, out = sys.argv[1], sys.argv[2]
    frames = []
    for line in open(src):
        r = json.loads(line)
        n = r.get('n', 16)
        if n < 18:
            sys.exit('contacts have no game tyre data (n < 18)')
        w = np.array([np.nan if v is None else v for v in r['w']], float).reshape(-1, n)
        frames.append((r['field'], w))
    cats = {'ground': [], 'air': [], 'takeoff': [], 'landing': []}
    worst = {'takeoff': [], 'landing': []}
    for (f0, a), (f1, b) in zip(frames, frames[1:]):
        if not 1 <= f1 - f0 <= 2:   # (a frame a field or two on: the game draws every other field)
            continue
        for k in range(len(b)):
            if np.isnan(b[k, 16]):
                continue
            d = np.hypot(a[:, 1] - b[k, 1], a[:, 3] - b[k, 3]) + np.where(a[:, 0] == b[k, 0], 0, 99)
            j = int(np.argmin(d)) if len(d) else -1
            if j < 0 or d[j] > 1.3 or np.isnan(a[j, 16]):
                continue
            # the drawn tyre's height over the surface less the game's height of that tyre over its road: 0 when render2 draws the tyre
            # where the physics has it; a pop is a jump of this from one frame to the next
            off_a = (a[j, 4] - a[j, 14]) - a[j, 16]
            off_b = (b[k, 4] - b[k, 14]) - b[k, 16]
            # (a tyre over no surface render2 draws within a metre of the game's road: held as it was, nothing to follow)
            if np.isnan(off_a) or np.isnan(off_b) or abs(off_a) > 1 or abs(off_b) > 1 or (b.shape[1] > 18 and b[k, 18] >= 1000):
                continue
            step = (off_b - off_a) * 100
            g0, g1 = a[j, 16] == 0, b[k, 16] == 0
            c = 'ground' if g0 and g1 else 'air' if not g0 and not g1 else 'landing' if g1 else 'takeoff'
            cats[c].append(abs(step))
            if c in worst:
                worst[c].append((abs(step), int(f1), int(b[k, 0])))
    res = {}
    for c, v in cats.items():
        v = np.array(v)
        res[c] = {'steps': int(len(v))} if not len(v) else {'steps': int(len(v)), 'p50': float(np.median(v)), 'p95': float(np.percentile(v, 95)),
                                                              'p99': float(np.percentile(v, 99)), 'max': float(v.max())}
    for c in worst:
        res[c + '_largest'] = sorted(worst[c], reverse=True)[:10]
    json.dump(res, open(out, 'w'), indent=1)
    for c in cats:
        print(c, res[c])
    for c in worst:
        print(c, 'largest (cm, field, car)', res[c + '_largest'][:5])


if __name__ == '__main__':
    main()
