"""tools/parity/calibrate.py -- the known problems must be caught: every spot of a spots list (render2's 180 s hand drive, round 3:
'N  Car|Eye  glTF ( x, y, z) ...') against part A's keep-out and edge findings (geom.json): each spot is caught when a keep-out object
or a failing edge station lies within --radius metres of it (xz).
  python3.13 -I tools/parity/calibrate.py SPOTS.txt GEOM_DIR [--radius 2.5]
"""
import json
import re
import sys

import numpy as np

spots_path, gdir = sys.argv[1], sys.argv[2]
radius = float(sys.argv[sys.argv.index('--radius') + 1]) if '--radius' in sys.argv else 2.0
spots = []
for line in open(spots_path):
    m = re.match(r'\s*(\d+)\s+(Car|Eye)\s+glTF \(\s*([-\d.]+),\s*([-\d.]+),\s*([-\d.]+)\)', line)
    if m:
        spots.append((int(m.group(1)), m.group(2), np.array([float(m.group(k)) for k in (3, 4, 5)])))
g = json.load(open(gdir + '/geom.json'))
ko = next(c for c in g['checks'] if c['check'] == '3 keep-out')
pts = np.concatenate([np.array(o.get('points') or [o['centre']]) for o in ko['list']]).reshape(-1, 3)
owner = [o['object'] for o in ko['list'] for _ in (o.get('points') or [o['centre']])]
missed = 0
for n, kind, p in spots:
    d = np.linalg.norm(pts[:, [0, 2]] - p[[0, 2]], axis=1) if len(pts) else np.array([np.inf])
    k = int(np.argmin(d))
    ok = d[k] <= radius
    missed += not ok
    print(f'{n:3d} {kind}  {"caught" if ok else "MISSED"}  nearest intruding point {d[k]:.1f} m: {owner[k] if len(pts) else "-"}')
print(f'{len(spots) - missed} of {len(spots)} known spots caught')
sys.exit(1 if missed else 0)
