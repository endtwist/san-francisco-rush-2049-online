"""tools/contact/landing_split.py -- the grounded tyre to drawn surface gap, split into the frames just after a tyre lands (while the body's
tilt and the wheel's travel come in at their limited rates) and all the rest.

  python3 -I tools/contact/landing_split.py CONTACTS.ndjson OUT.json [--after 8]

CONTACTS.ndjson   tools/contact/replay.sh r2 (render2_wheel_contacts, 28 or 30 floats a wheel)
A sample: the lowest part drawn for a game tyre the game has on the ground ([16] 0) with a surface under it; its gap [4] - [14] (cm,
+ floating, - sunk). "landing" samples are those within --after fields (default 8) of that tyre's last frame in the air.
"""
import json
import sys

import numpy as np


def stats(g):
    g = np.asarray(g)
    if not len(g):
        return {'samples': 0}
    a = np.abs(g)
    return {'samples': int(len(g)), 'p50': round(float(np.median(g)), 2), 'abs_p95': round(float(np.percentile(a, 95)), 2),
            'abs_p99': round(float(np.percentile(a, 99)), 2), 'abs_max': round(float(a.max()), 2), 'over_5cm': int((a > 5).sum())}


def main():
    src, out = sys.argv[1], sys.argv[2]
    after = int(sys.argv[sys.argv.index('--after') + 1]) if '--after' in sys.argv else 8
    lastAir, land, rest, worst = {}, [], [], []
    for line in open(src):
        r = json.loads(line)
        w = np.array([np.nan if v is None else v for v in r['w']], float).reshape(-1, r['n'])
        f = r['field']
        for o in w:
            if not 0 <= o[18] < 1000 or np.isnan(o[16]):
                continue
            t = int(o[18])
            if o[16] > 0:
                lastAir[t] = f
                continue
            if np.isnan(o[14]):
                continue
            g = (o[4] - o[14]) * 100
            if t in lastAir and f - lastAir[t] <= after:
                land.append(g)
                worst.append((round(abs(g), 1), f, t))
            else:
                rest.append(g)
    res = {'after_fields': after, 'landing': stats(land), 'rest': stats(rest), 'landing_largest': sorted(worst, reverse=True)[:10]}
    json.dump(res, open(out, 'w'), indent=1)
    print(json.dumps(res))


if __name__ == '__main__':
    main()
