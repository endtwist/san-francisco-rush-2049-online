"""tools/parity/keepout.py -- the one keep-out definition of the rebuilt track: where the game's cars drive and its chase camera flies,
from the game's own data. The parity judge (tools/parity/geom.py check 3) and the scene's build (tools/rebuild/build.py) both use it.

  the course    the drivable polys of the road / collision resource (types other than 5, 6, 15) a car reaches from the road's spine
                (its segments' origins) without crossing a wall poly (type 5), rasterised in 1 ft cells (common.Course)
  the car       over a course cell, from floor_m to car_height_m over the game's ground under the point (its wheel ground query)
  the camera    within eye_radius_m of the chase camera's envelope: a car on every course cell (every 4 ft), heading along the road
                +- yaw_deg, the game camera's own offsets behind / over / beside it (config keepout.camera, measured over the recorded
                drive), kept where the game would put its eye (over the course: it pulls its eye in when its own collision blocks it);
                plus recorded eyes (the parity drive's trace, tools/rebuild/camera_eyes.json)
  Objects the scene matched to the N64 object at their place (n64_match) are not additions: the caller leaves them out (geom.py does).

  from keepout import KeepOut                       (sys.path: tools/parity)
  ko = KeepOut()                                    # TRACK 4, the stretch's box; KeepOut(box=(x0, z0, x1, z1)) in game feet
  ko.test(points_game_ft) -> (car, eye)             bool per point: in the car's volume, at the camera's eye
  ko.intrudes(points_game_ft) -> car | eye
  python3.13 -I tools/parity/keepout.py POINTS.npy  (game feet, (n, 3)): prints how many intrude
"""
import json
import os
import sys

import numpy as np
from scipy import ndimage
from scipy.spatial import cKDTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402


def recorded_eyes(trace=None):
    """recorded eye positions (game feet): the parity drive's trace and the scene lane's closest eyes"""
    out = []
    t = trace or os.path.join(C.CACHE, 'drive.json')
    if t and os.path.exists(t):
        tr = json.load(open(t))
        out.append(np.array([f['eye'] for f in tr['fields'] if f.get('eye') and f['state'] != 0xFFFFFFFF and any(f['eye'])], float))
    for ce in (os.environ.get('PARITY_CAMERA_EYES'), os.path.join(C.ROOT, 'tools', 'rebuild', 'camera_eyes.json'),
               '/tmp/online-rebuild/wt/tools/rebuild/camera_eyes.json'):
        if ce and os.path.exists(ce):
            out.append(np.array(json.load(open(ce))['eyes'], float).reshape(-1, 3))
            break
    return np.concatenate(out) if out else np.zeros((0, 3))


class KeepOut:
    def __init__(self, box=None, cfg=None, road=None, trace=None, seeds=None):
        self.cfg = cfg or C.config()
        self.road = road or C.Road()
        if box is None:   # the stretch and its vista, with room
            st = json.load(open(C.STRETCH))
            c = np.array(st['centre'], float)
            box = (c[:, 0].min() - 1200, c[:, 2].min() - 1200, c[:, 0].max() + 1200, c[:, 2].max() + 1200)
        self.box = box
        self.course = C.Course(self.road, box, 1.0, seeds=[] if seeds is None else seeds)
        self.dist_ft = ndimage.distance_transform_edt(~self.course.course) * self.course.cell
        self.segtree = cKDTree(self.road.segs[:, [0, 2]])
        self.eyes = self._envelope(recorded_eyes(trace))
        self.eye_tree = cKDTree(self.eyes)

    # the ground under car places: a query 3 ft over the nearest segment's height, then 1 ft over what it found
    def ground_y(self, xz):
        _, k = self.segtree.query(xz)
        y0 = self.road.segs[k, 1].copy()
        y = np.full(len(xz), np.nan)
        for dy in (3.0, 1.0):
            r = C.game_ground(np.c_[xz[:, 0], y0 + dy, xz[:, 1]])
            y0 = np.where(r['hit'], r['y'], y0)
            y = np.where(r['hit'], r['y'], y)
        return y

    def _envelope(self, extra, cell_ft=4.0):
        cam = self.cfg['keepout']['camera']
        co = self.course
        k = max(int(cell_ft / co.cell), 1)
        J, I = np.nonzero(co.course[::k, ::k])
        xz = np.stack([co.x0 + (I * k + 0.5) * co.cell, co.z0 + (J * k + 0.5) * co.cell], 1)
        gy = self.ground_y(xz)
        ok = np.isfinite(gy)
        xz, gy = xz[ok], gy[ok]
        hd = co.heading(xz)
        E = []
        for yaw in np.radians(np.linspace(-cam['yaw_deg'], cam['yaw_deg'], 5)):
            c, s_ = np.cos(yaw), np.sin(yaw)
            f = np.stack([hd[:, 0] * c - hd[:, 1] * s_, hd[:, 0] * s_ + hd[:, 1] * c], 1)
            side = np.stack([-f[:, 1], f[:, 0]], 1)
            for back in cam['back_m']:
                for up in cam['up_m']:
                    for sd in cam['side_m']:
                        e = xz - f * (back / C.FT) + side * (sd / C.FT)
                        E.append(np.c_[e[:, 0], gy + up / C.FT, e[:, 1]])
        E = np.concatenate(E)
        E = E[co.on_course(E[:, [0, 2]], grow=3)]
        if len(extra):
            E = np.concatenate([E, extra])
        return np.unique(np.round(E / 0.5) * 0.5, axis=0)   # game feet, half-foot cells

    def near(self, pts, pad_m=2.0):
        """points worth testing: over the course (grown by pad_m) or within 0.5 m of the camera envelope"""
        grow = int(round(pad_m / C.FT / self.course.cell))
        d = self.eye_tree.query(pts, distance_upper_bound=0.5 / C.FT)[0]
        return self.course.on_course(pts[:, [0, 2]], grow=grow) | np.isfinite(d)

    def keep_piece(self, T, edge_m):
        """a triangle piece (game feet, (n, 3, 3)) that may reach the course or the camera: for sampling big triangles (geom.refine)"""
        m = T.mean(1)
        i, j, ok = self.course.cells(m[:, [0, 2]])
        near = ok & (self.dist_ft[j, i] * C.FT <= edge_m + 3.0)
        _, k = self.segtree.query(m[:, [0, 2]])
        ry = self.road.segs[k, 1]
        band = ((T[:, :, 1].max(1) - ry) * C.FT > -10.0 - edge_m) & ((T[:, :, 1].min(1) - ry) * C.FT < 15.0 + edge_m)
        at_eye = self.eye_tree.query(m)[0] * C.FT <= edge_m + 1.0
        return (near & band) | at_eye

    def test(self, pts):
        """(car, eye) per game point (feet)"""
        c = self.cfg['keepout']
        pts = np.asarray(pts, float)
        car = np.zeros(len(pts), bool)
        over = self.course.on_course(pts[:, [0, 2]])
        if over.any():
            q = C.game_ground(pts[over])
            h = np.where(q['hit'], (pts[over, 1] - q['y']) * C.FT, np.nan)
            car[over] = np.isfinite(h) & (h > c['floor_m']) & (h < c['car_height_m'])
        eye = np.isfinite(self.eye_tree.query(pts, distance_upper_bound=c['eye_radius_m'] / C.FT)[0])
        return car, eye

    def intrudes(self, pts):
        car, eye = self.test(pts)
        return car | eye


if __name__ == '__main__':
    p = np.load(sys.argv[1])
    ko = KeepOut()
    car, eye = ko.test(p)
    print(f'{len(p)} points: {int(car.sum())} in the car volume, {int((eye & ~car).sum())} at the camera; envelope {len(ko.eyes)} eye cells')
