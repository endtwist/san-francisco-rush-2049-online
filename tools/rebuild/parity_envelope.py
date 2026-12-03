"""tools/rebuild/parity_envelope.py -- the keep-out of the parity judge (tools/parity: its course, its car volume, its chase-camera
envelope), computed by the judge's own code and saved for tools/rebuild/build.py, so the scene is built against the one keep-out it is
judged by.

  /opt/homebrew/bin/python3.13 -I tools/rebuild/parity_envelope.py OUT.npz [--parity DIR]          the placement grid
  /opt/homebrew/bin/python3.13 -I tools/rebuild/parity_envelope.py OUT.npy --test POINTS.npy       the judge's own test (tools/parity/keepout.py)

DIR is tools/parity (default: this tree's, else $PARITY_DIR, else /tmp/online-parity/wt/tools/parity). It needs scipy and the judge's
ground query (tools/xtrack/ground_cmp.c, built by tools/parity/common.py). Writes, in the game's world (feet):
  x0, z0, cell     the grid
  course           the course (tools/parity/common.py Course: the drivable cells a car reaches from the road's spine without a wall)
  ground           the game's ground under each course cell (its wheel ground query; nan off the course)
  eyes             the chase camera's eye points (tools/parity/geom.py camera_envelope: a car on every course cell, the camera's
                   offsets behind / over / beside it, yawing; with tools/rebuild/camera_eyes.json)
  car_floor_m, car_height_m, eye_radius_m   from the judge's config
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
argv = sys.argv[1:]
OUT = argv[0]
PAR = argv[argv.index('--parity') + 1] if '--parity' in argv else next(
    p for p in (os.path.join(ROOT, 'tools', 'parity'), os.environ.get('PARITY_DIR', ''), '/tmp/online-parity/wt/tools/parity')
    if p and os.path.exists(os.path.join(p, 'geom.py')))
sys.path.insert(0, PAR)
import common as C  # noqa: E402
from keepout import KeepOut  # noqa: E402  (the judge's one keep-out definition)


def stretch_seeds():
    """the stretch's centre line every 0.5 m (as the judge seeds its course: geom.py seeds=Samples.c)"""
    return C.stations(C.layout(), 0.5)[0]


def main():
    if '--test' in argv:   # the build's check: the judge's own test on the scene's points (POINTS.npy, game feet) -> OUT.npy masks
        pts = np.load(argv[argv.index('--test') + 1])
        ko = KeepOut(seeds=stretch_seeds())
        car, eye = ko.test(pts)
        np.save(OUT, np.stack([car, eye], 1))
        print('parity keep-out test', len(pts), 'points:', int(car.sum()), 'car,', int((eye & ~car).sum()), 'eye')
        return
    ko = KeepOut(seeds=stretch_seeds())
    course = ko.course
    E = ko.eyes
    # the ground under every course cell (every 2 ft, spread to its 1 ft cells; the nearest found where the query finds none)
    J, I = np.nonzero(course.course[::2, ::2])
    xz = np.stack([course.x0 + (I * 2 + 1.0) * course.cell, course.z0 + (J * 2 + 1.0) * course.cell], 1)
    gy = ko.ground_y(xz)
    ground = np.full(course.course.shape, np.nan, np.float32)
    for dj in (0, 1):
        for di in (0, 1):
            jj, ii = J * 2 + dj, I * 2 + di
            ok = (jj < ground.shape[0]) & (ii < ground.shape[1])
            ground[jj[ok], ii[ok]] = gy[ok]
    from scipy import ndimage
    miss = ~np.isfinite(ground)
    if miss.any() and (~miss).any():
        _, (jj, ii) = ndimage.distance_transform_edt(miss, return_indices=True)
        ground = ground[jj, ii]
    ground[~course.course] = np.nan
    k = ko.cfg['keepout']
    np.savez_compressed(OUT, x0=course.x0, z0=course.z0, cell=course.cell, course=course.course, wall=course.wall, ground=ground,
                        eyes=E.astype(np.float32), car_floor_m=k['floor_m'], car_height_m=k['car_height_m'], eye_radius_m=k['eye_radius_m'],
                        parity=PAR)
    print('parity envelope', OUT, 'course cells', int(course.course.sum()), 'eyes', len(E), 'ground hits', int(np.isfinite(gy).sum()), '/', len(gy))


main()
