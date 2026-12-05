"""tools/contact/settle_check.py -- no pop at a takeoff or a landing, no jumps over bumps: how far render2 moves a wheel against its car
from one drawn frame to the next, over the recorded drive.

  python3 -I tools/contact/settle_check.py CONTACTS.ndjson OUT.json [--up 0.08 --down 0.12]

CONTACTS.ndjson   tools/contact/replay.sh r2 (render2_wheel_contacts: [16] the game's height of the tyre over its road, 0 on the ground,
                  [17] the wheel's travel against its body, [18] its game tyre; from 28 floats a wheel also [24] the body's tilt onto its
                  wheels, [25] the tilt fitted before the limits, [26] what was left of where the wheel should stand; from 30 floats [28]
                  the body's lift, [29] how much sooner its tilt came in than eased)
Each wheel is followed by its game tyre from one drawn frame to the next. A step of [17] is the wheel moving against its car. Per game
frame (a frame the game drew anew: the page draws a game frame twice) the steps are split by what the game's tyre did between the two
frames: on the ground both, in the air both, a takeoff, a landing (p50, p95, p99, max |step| cm; the 10 largest takeoff / landing steps:
cm, field, game tyre). Per drawn frame (60 a second): the steps down out of the arch (extension: at most --rate, default 3 cm) and up
into it (compression: at once on the ground) apart. The travel's range against --up / --down; what was left of
where a grounded wheel should stand; the body's tilt (degrees) and its change per drawn frame.
"""
import json
import sys

import numpy as np


def pct(v):
    v = np.asarray(v, float)
    v = v[np.isfinite(v)]
    if not len(v):
        return {'n': 0}
    return {'n': int(len(v)), 'p50': round(float(np.median(v)), 2), 'p95': round(float(np.percentile(v, 95)), 2), 'p99': round(float(np.percentile(v, 99)), 2),
            'max': round(float(v.max()), 2)}


def main():
    src, out = sys.argv[1], sys.argv[2]
    up = float(sys.argv[sys.argv.index('--up') + 1]) if '--up' in sys.argv else 0.08
    down = float(sys.argv[sys.argv.index('--down') + 1]) if '--down' in sys.argv else 0.12
    frames, drawn = [], []
    for line in open(src):
        r = json.loads(line)
        n = r.get('n', 16)
        if n < 19:
            sys.exit('contacts have no game tyre ids (n < 19)')
        w = np.array([np.nan if v is None else v for v in r['w']], float).reshape(-1, n)
        w = w[(w[:, 18] >= 0) & (w[:, 18] < 1000)]   # (the lowest part drawn for each game tyre)
        drawn.append((r['field'], w))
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
    # per drawn frame (60 a second): the wheel against its body, the body's tilt
    step60, tilt60, worst60, ext60, comp60 = [], [], [], [], []
    for (f0, a), (f1, b) in zip(drawn, drawn[1:]):
        if not 0 <= f1 - f0 <= 1:
            continue
        ida = {int(x[18]): x for x in a}
        for x in b:
            y = ida.get(int(x[18]))
            if y is None or np.isnan(x[16]) or np.isnan(y[16]):
                continue
            st = abs(x[17] - y[17]) * 100
            step60.append(st)
            (ext60 if x[17] > y[17] else comp60).append(st)
            worst60.append((round(st, 2), int(f1), int(x[18])))
            if x.shape[0] > 24 and np.isfinite(x[24]) and np.isfinite(y[24]):
                tilt60.append(abs(x[24] - y[24]))
    res['drawn_frames'] = len(drawn)
    res['step_per_drawn_frame_cm'] = pct(step60)
    res['step_per_drawn_frame_over_3cm'] = int((np.array(step60) > 3.0001).sum())
    res['extension_per_drawn_frame_cm'] = pct(ext60)
    res['extension_per_drawn_frame_over_3cm'] = int((np.array(ext60) > 3.0001).sum())
    res['compression_per_drawn_frame_cm'] = pct(comp60)
    res['step_per_drawn_frame_largest'] = sorted(worst60, reverse=True)[:10]
    allw = np.concatenate([w for _, w in drawn]) if drawn else np.zeros((0, 20))
    if allw.shape[1] >= 28:
        fit = np.isfinite(allw[:, 24])
        tr = allw[fit, 17]
        res['travel_cm'] = {'min': round(float(tr.min()) * 100, 2), 'max': round(float(tr.max()) * 100, 2), 'limits': [-up * 100, down * 100],
                            'outside': int(((tr < -up - 1e-4) | (tr > down + 1e-4)).sum()), 'samples': int(fit.sum())}
        g = fit & (allw[:, 16] < 0.02)
        res['grounded_left_cm'] = pct(np.abs(allw[g, 26]) * 100)
        res['tilt_deg'] = pct(allw[fit, 24])
        res['tilt_fitted_deg'] = pct(allw[fit, 25])
        res['tilt_change_per_drawn_frame_deg'] = pct(tilt60)
        res['wheels_not_tilted'] = int((~fit).sum())
    if allw.shape[1] >= 30:
        fit = np.isfinite(allw[:, 28])
        res['body_lift_cm'] = pct(allw[fit, 28] * 100)
        res['body_lifted_samples'] = int((allw[fit, 28] > 0.001).sum())
        res['tilt_sooner'] = pct(allw[fit, 29])
        res['tilt_sooner_samples'] = int((allw[fit, 29] > 0).sum())
    json.dump(res, open(out, 'w'), indent=1)
    for c in cats:
        print(c, res[c])
    for k in ('step_per_drawn_frame_cm', 'extension_per_drawn_frame_cm', 'extension_per_drawn_frame_over_3cm', 'compression_per_drawn_frame_cm',
              'body_lift_cm', 'body_lifted_samples', 'tilt_sooner', 'tilt_sooner_samples', 'travel_cm', 'grounded_left_cm', 'tilt_deg', 'tilt_fitted_deg', 'tilt_change_per_drawn_frame_deg'):
        if k in res:
            print(k, res[k])
    for c in worst:
        print(c, 'largest (cm, field, tyre)', res[c + '_largest'][:5])


if __name__ == '__main__':
    main()
