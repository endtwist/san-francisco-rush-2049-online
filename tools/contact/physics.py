"""tools/contact/physics.py -- the cars as the web build drew them (render2's wheels, every render2 frame) against the game's own trace of
the same drive run natively without any renderer (tools/parity/record.sh RECORD_WHEELS=1): did anything move the cars?

  python3 -I tools/contact/physics.py CONTACTS.ndjson WHEELS.tsv OUT.json

Per render2 wheel: the horizontal distance (ft) to the nearest of the trace's tyre contact points at the same field shifted by 0..6
fields (the page and the native bridge number fields differently, and a drawn frame trails its physics), and the height of the drawn
wheel's centre over the trace's tyre point. The shift with the least median is reported: median 0 ft is the gate.
"""
import json
import sys

import numpy as np

FT = 0.3048
O = np.array([5503.5, 122.7, -211.5])   # the stretch's origin, game feet (tools/rebuild/track4_layout.json origin)


def main():
    rows = []
    for line in open(sys.argv[1]):
        r = json.loads(line)
        w = np.array([np.nan if v is None else v for v in r['w']], float).reshape(-1, r.get('n', 16))
        for o in w:
            rows.append([r['field'], o[0], O[0] - o[1] / FT, O[1] + o[2] / FT, O[2] + o[3] / FT])
    R = np.array(rows)
    G = np.loadtxt(sys.argv[2], skiprows=1)
    fields = set(R[:, 0].astype(int))
    G = G[np.isin(G[:, 0].astype(int), list({f - s for f in fields for s in range(0, 7)}))]
    byf = {int(f): G[G[:, 0] == f] for f in np.unique(G[:, 0])}
    res = {}
    for shift in range(0, 7):
        d, dy = [], []
        for f, x, y, z in R[:, [0, 2, 3, 4]]:
            g = byf.get(int(f) - shift)
            if g is None:
                continue
            dd = np.hypot(g[:, 3] - x, g[:, 5] - z)
            k = int(np.argmin(dd))
            d.append(dd[k]); dy.append(y - g[k, 4])
        d = np.array(d)
        res[shift] = {'n': int(len(d)), 'median_ft': float(np.median(d)), 'p95_ft': float(np.percentile(d, 95)), 'max_ft': float(d.max()),
                      'within_0.5ft': float((d < 0.5).mean()), 'centre_over_tyre_point_median_ft': float(np.median(dy))}
    best = min(res, key=lambda k: res[k]['median_ft'])
    out = {'note': __doc__.strip().split('\n')[0], 'best_shift': best, 'best': res[best], 'by_shift': res}
    json.dump(out, open(sys.argv[3], 'w'), indent=1)
    print('PHYSICS best shift', best, json.dumps(res[best]))


if __name__ == '__main__':
    main()


def bodies(r2dir, trace_json):
    """the player's car body as render2 placed it in each captured frame (r2_f<field>.json) against the native trace's car position
    (tools/parity/record.sh .json), per field shift, as tools/rebuild/ingame_review.py's physics.json"""
    import glob
    import os
    tr = {x['field']: x for x in json.load(open(trace_json))['fields']}
    cams = [json.load(open(p)) for p in sorted(glob.glob(os.path.join(r2dir, 'r2_f*.json')))]
    res = {}
    for shift in range(0, 7):
        ds = []
        for cam in cams:
            t = tr.get(cam['want'] - shift)
            if not t or not cam.get('cars'):
                continue
            rc = np.array([(O[0] - c['world'][12] / FT, O[2] + c['world'][14] / FT) for c in cam['cars']])
            ds.append(float(np.min(np.linalg.norm(rc - np.array(t['pos'])[[0, 2]], axis=1))))
        if ds:
            res[shift] = {'n': len(ds), 'median_ft': float(np.median(ds)), 'p95_ft': float(np.percentile(ds, 95)), 'max_ft': float(np.max(ds))}
    best = min(res, key=lambda k: res[k]['median_ft'])
    return {'best_shift': best, 'best': res[best], 'by_shift': res}


if __name__ == '__main__' and len(sys.argv) > 4:
    r = bodies(sys.argv[4], sys.argv[5])
    out = json.load(open(sys.argv[3]))
    out['bodies'] = r
    json.dump(out, open(sys.argv[3], 'w'), indent=1)
    print('PHYSICS bodies best shift', r['best_shift'], json.dumps(r['best']))
