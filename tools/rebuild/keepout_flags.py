"""tools/rebuild/keepout_flags.py -- the parity judge's keep-out (tools/parity/keepout.py, the one definition) for the scene's export:
which of a set of points stand in the game's cars' volume or at its chase camera's eye.

  python3 -I tools/rebuild/keepout_flags.py POINTS.npy OUT.npy      (needs numpy and scipy; $PARITY_CACHE: the recorded drive)
  python3 -I tools/rebuild/keepout_flags.py --road OUT.npy           (the road's centreline, the whole lap)

POINTS.npy: (n, 3) game feet. OUT.npy: (n, 2) bool (--ground-y: (n,) the collision ground's height, feet, nan where none): [in the car's volume, at the camera's eye]; with --ground: [over the game's drivable ground] twice. With --ground: [on the judge's course] twice (the point
0.5 m over it in the cars' volume); --wheels: over ground the game's wheel query calls drivable. The keep-out is built as
the judge builds it (tools/parity/geom.py).
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))
from keepout import KeepOut  # noqa: E402

if '--road' in sys.argv:
    # the game's road centreline, the whole lap (tools/parity/common.Road: its segments' centres, game feet): OUT.npy (n, 3). The
    # structures' face roles read which way each face looks at it (tools/rebuild/structures.py)
    import common as C
    np.save(sys.argv[sys.argv.index('--road') + 1], np.asarray(C.Road().segs, np.float64)[:, :3])
    print('ROAD', len(C.Road().segs), 'segments')
    sys.exit(0)
pts = np.load(sys.argv[1])
if '--ground-y' in sys.argv:
    # the game's collision ground under each point (feet; nan where its wheel query finds none, or only a wall, within 1.5 ft)
    import common as C
    g = C.game_ground(pts + np.array([0, 1.5, 0]))
    ok = g['hit'].astype(bool) & ~np.isin(g['surf'], [5, 6, 15]) & np.isfinite(g['y']) & (np.abs(g['y'] - pts[:, 1]) < 1.5)
    np.save(sys.argv[2], np.where(ok, g['y'], np.nan))
    print('KEEPOUT ground-y', len(pts), 'points', int(ok.sum()), 'over the game\'s collision ground')
    sys.exit(0)
if '--wheels' in sys.argv:
    # where the game's own wheel ground query finds a drivable poly (not a wall: types 5, 6, 15) within 1.5 ft of the point: ground a
    # car can stand on, whether or not the judge's course reaches it (the bank the recorded drive runs up)
    import common as C
    g = C.game_ground(pts + np.array([0, 1.5, 0]))
    ok = g['hit'].astype(bool) & ~np.isin(g['surf'], [5, 6, 15]) & np.isfinite(g['y']) & (np.abs(g['y'] - pts[:, 1]) < 1.5)
    np.save(sys.argv[2], np.stack([ok, ok], 1))
    print('KEEPOUT wheels', len(pts), 'points', int(ok.sum()), 'over the game\'s drivable ground')
    sys.exit(0)
# the keep-out as the judge builds it (tools/parity/geom.py main): its course seeded with the stretch's drivable samples, a box over
# the points and the stretch, the recorded drive's eyes in the camera's envelope
import common as C  # noqa: E402
from geom import Samples  # noqa: E402
cfg = C.config()
road = C.Road()
sm = Samples(C.layout(), cfg, road)
allp = np.concatenate([pts[:, [0, 2]], np.asarray(sm.c, np.float64).reshape(-1, 3)[:, [0, 2]]])
box = (allp[:, 0].min() - 60, allp[:, 1].min() - 60, allp[:, 0].max() + 60, allp[:, 1].max() + 60)
trace = os.path.join(C.CACHE, 'drive.json')
ko = KeepOut(box=box, cfg=cfg, road=road, trace=trace if os.path.exists(trace) else None, seeds=sm.c)
if '--ground' in sys.argv:
    # on the judge's course: the point 0.5 m over it lies in the cars' volume
    car, _ = ko.test(pts + np.array([0, 0.5 / 0.3048, 0]))
    np.save(sys.argv[2], np.stack([car, car], 1))
    print('KEEPOUT ground', len(pts), 'points', int(car.sum()), 'on the judge\'s course')
    sys.exit(0)
car, eye = ko.test(pts)
np.save(sys.argv[2], np.stack([car, eye], 1))
print('KEEPOUT', len(pts), 'points', int(car.sum()), 'in the car volume', int(eye.sum()), 'at the eye')
