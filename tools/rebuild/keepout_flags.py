"""tools/rebuild/keepout_flags.py -- the parity judge's keep-out (tools/parity/keepout.py, the one definition) for the scene's export:
which of a set of points stand in the game's cars' volume or at its chase camera's eye.

  python3 -I tools/rebuild/keepout_flags.py POINTS.npy OUT.npy      (needs numpy and scipy; $PARITY_CACHE: the recorded drive)

POINTS.npy: (n, 3) game feet. OUT.npy: (n, 2) bool: [in the car's volume, at the camera's eye]; with --ground: [over the game's drivable ground] twice. Also, for ground queries:
OUT.npy's sibling OUT_ground.npy: (n,) the game's ground height under each point (feet; nan off the course).
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'parity'))
from keepout import KeepOut  # noqa: E402

pts = np.load(sys.argv[1])
if '--ground' in sys.argv:
    # where a car can stand: the game's own wheel ground query (tools/parity/common.py) finds a drivable poly (not a wall: types
    # 5, 6, 15) within 1.5 ft of the point, whether or not the course's flood fill reaches it (a bank the drive runs up)
    import common as C
    g = C.game_ground(pts + np.array([0, 1.5, 0]))
    ok = g['hit'].astype(bool) & ~np.isin(g['surf'], [5, 6, 15]) & np.isfinite(g['y']) & (np.abs(g['y'] - pts[:, 1]) < 1.5)
    np.save(sys.argv[2], np.stack([ok, ok], 1))
    print('KEEPOUT ground', len(pts), 'points', int(ok.sum()), 'over the game\'s drivable ground')
    sys.exit(0)
ko = KeepOut()
car, eye = ko.test(pts)
np.save(sys.argv[2], np.stack([car, eye], 1))
print('KEEPOUT', len(pts), 'points', int(car.sum()), 'in the car volume', int(eye.sum()), 'at the eye')
