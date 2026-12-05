"""tools/contact/settle_check.py -- no pop at a takeoff or a landing: how far render2 moves a wheel against its car from one drawn frame to
the next, over the recorded drive.

  python3 -I tools/contact/settle_check.py CONTACTS.ndjson OUT.json

CONTACTS.ndjson   tools/contact/replay.sh r2 (19 floats a wheel: render2_wheel_contacts; [16] the game's height of the tyre over its road,
                  0 on the ground, [17] how far render2 let the wheel down, [18] its game tyre)
Each wheel is followed by its game tyre from one drawn frame to the next (a frame the game drew anew: the page draws a game frame twice).
render2 draws a wheel where the game placed it less [17], so a step of [17] is the wheel jumping against its car: a pop. Steps are split
by what the game's tyre did between the two frames: on the ground both (a wheel following the road under it while the game's body,
drawn rigid, rolls and pitches: the steps of a bumpy road), in the air both, a takeoff, a landing. Writes the p50, p95, p99 and max |step|
(cm) of each and the 10 largest takeoff / landing steps (cm, field, game tyre).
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
        if n < 19:
            sys.exit('contacts have no game tyre ids (n < 19)')
        w = np.array([np.nan if v is None else v for v in r['w']], float).reshape(-1, n)
        w = w[(w[:, 18] >= 0) & (w[:, 18] < 1000)]   # (the lowest part drawn for each game tyre)
        if frames and len(w) == len(frames[-1][1]) and np.allclose(w[:, 1:4], frames[-1][1][:, 1:4], equal_nan=True):
            continue   # (the same game frame drawn again)
        frames.append((r['field'], w))
    cats = {'ground': [], 'air': [], 'takeoff': [], 'landing': []}
    worst = {'takeoff': [], 'landing': []}
    for (f0, a), (f1, b) in zip(frames, frames[1:]):
        if not 1 <= f1 - f0 <= 3:
            continue
        ida = {int(x[18]): x for x in a}
        for x in b:
            y = ida.get(int(x[18]))
            if y is None or np.isnan(x[16]) or np.isnan(y[16]):
                continue
            step = abs(x[17] - y[17]) * 100
            g0, g1 = y[16] < 0.02, x[16] < 0.02   # (as render2 settles: less than 2 cm over its road is on it)
            c = 'ground' if g0 and g1 else 'air' if not g0 and not g1 else 'landing' if g1 else 'takeoff'
            cats[c].append(step)
            if c in worst:
                worst[c].append((round(step, 2), int(f1), int(x[18])))
    res = {'frames': len(frames)}
    for c, v in cats.items():
        v = np.array(v)
        res[c] = {'steps': int(len(v))} if not len(v) else {'steps': int(len(v)), 'p50': round(float(np.median(v)), 2), 'p95': round(float(np.percentile(v, 95)), 2),
                                                              'p99': round(float(np.percentile(v, 99)), 2), 'max': round(float(v.max()), 2)}
    for c in worst:
        res[c + '_largest'] = sorted(worst[c], reverse=True)[:10]
    json.dump(res, open(out, 'w'), indent=1)
    for c in cats:
        print(c, res[c])
    for c in worst:
        print(c, 'largest (cm, field, tyre)', res[c + '_largest'][:5])


if __name__ == '__main__':
    main()
