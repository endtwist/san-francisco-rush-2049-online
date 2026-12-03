"""tools/parity/frames.py -- part B of the parity judge: the recorded drive's sampled frames, the reference (the game's renderer, high
quality, the original track: gl_f<field>.png) against the frames under test (render2: r2_f<field>.png with r2_f<field>.json, render2's
camera, cars and their contact; or a second reference run, to check the judge itself).

  python3.13 -I tools/parity/frames.py --ref GL_DIR --test DIR --kind r2|gl --info R2_DIR --trace TRACE.json --out OUT [--frames N]

  5 cars        per car on screen (render2's records: its world transform, the pack model's bounds, render2's camera): where the game
                puts it against where render2 drew it (render2's lift onto the rebuilt ground, in px and cm); the car's contact with the
                rebuilt ground (render2's lowest point after the lift against the ground under it, cm); the image shift that best lines up
                the test frame's car with the reference's (gradient correlation around the car, px); the car's colour (mean hue and
                saturation over the inner part of its projected box) against the reference's
  6 layout      structure, not pixels: edge maps (the strongest tenth of the blurred luminance gradient) of the two frames, the share of
                edges with a counterpart within 6 px both ways (F1), and the skyline (per column the first strong edge from the top,
                its median difference)
  7 visibility  render2's own counts (r2_game.js stats): the player's car drawn every render2 frame, no frame left to the game's renderer
                in the race, no eye inside a rebuilt solid (clipEye), no car in one (clipCar); per sampled frame the player car drawn
  9 void        sky or the clear colour below the horizon (render2's camera) where the reference shows solid ground: a jump over a
                crest with the camera looking down must not show floating bases, voids beside the road or floating towers
  8 sanity      no frame much blacker than the reference, no white blot (a near-white, unsaturated blob the reference has not), no smear
                or flicker (the change from one sampled frame to the next against the reference's), and outside the rebuilt stretch
                render2 at least as sharp as the reference (variance of the Laplacian)
Writes OUT/frames.json and OUT/contact_<k>.jpg (reference | test per frame, failing checks marked).
"""
import argparse
import glob
import json
import os
import re
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw
from scipy import ndimage

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402

PACK = os.path.join(C.RES, 'pack', 'models')
HUD_BANDS = ((0.0, 0.16), (0.86, 1.0))   # rows (fractions of the height) the HUD covers: left out of the structure measures


def load(path):
    return np.asarray(Image.open(path).convert('RGB'), np.float32) / 255.0


def lum(img):
    return img @ np.array([0.2126, 0.7152, 0.0722], np.float32)


def hsv_mean(px):
    """mean hue (degrees, circular, weighted by saturation) and mean saturation of an (n, 3) set of pixels"""
    mx, mn = px.max(1), px.min(1)
    s = np.where(mx > 1e-4, (mx - mn) / np.maximum(mx, 1e-4), 0)
    d = np.maximum(mx - mn, 1e-6)
    r, g, b = px[:, 0], px[:, 1], px[:, 2]
    h = np.where(mx == r, ((g - b) / d) % 6, np.where(mx == g, (b - r) / d + 2, (r - g) / d + 4)) * 60
    w = s * (mx > 0.06)
    if w.sum() < 1e-6:
        return None, float(s.mean())
    a = np.radians(h)
    hue = np.degrees(np.arctan2((np.sin(a) * w).sum(), (np.cos(a) * w).sum())) % 360
    return float(hue), float(s.mean())


_bounds = {}


def model_bounds(name):
    """the pack model's position bounds (its accessors' min / max), metres"""
    if name in _bounds:
        return _bounds[name]
    lo, hi = np.array([-1.0, 0.0, -2.3]), np.array([1.0, 1.3, 2.3])
    path = os.path.join(PACK, f'{name}@paint.glb')
    if os.path.exists(path):
        d = open(path, 'rb').read()
        n, = struct.unpack_from('<I', d, 12)
        g = json.loads(d[20:20 + n])
        mins, maxs = [], []
        for m in g.get('meshes', []):
            for p in m['primitives']:
                a = g['accessors'][p['attributes']['POSITION']]
                if 'min' in a:
                    mins.append(a['min']); maxs.append(a['max'])
        if mins:
            lo, hi = np.min(mins, 0), np.max(maxs, 0)
    _bounds[name] = (lo, hi)
    return lo, hi


class Camera:
    def __init__(self, info):
        self.e = np.array(info['eye'], float)
        f = np.array(info['forward'], float); f /= np.linalg.norm(f)
        u = np.array(info['up'], float)
        r = np.cross(f, u); r /= np.linalg.norm(r)
        self.f, self.r, self.u = f, r, np.cross(r, f)
        fov = float(info['fovY'])
        self.t = np.tan((np.radians(fov) if fov > 3.2 else fov) / 2)
        self.W, self.H = info['width'], info['height']
        pr = info.get('projection') or [0, 0, 0]
        self.off = (pr[1] or 0, pr[2] or 0)

    def project(self, p):
        d = np.atleast_2d(p) - self.e
        z = d @ self.f
        x = (d @ self.r) / np.maximum(z, 1e-3) / (self.t * self.W / self.H) + self.off[0]
        y = (d @ self.u) / np.maximum(z, 1e-3) / self.t + self.off[1]
        return np.stack([(x + 1) / 2 * self.W, (1 - y) / 2 * self.H], 1), z

    def px_per_m(self, z):
        return self.H / (2 * self.t * max(z, 1e-3))


def car_box(car, lift=0.0):
    """the car body's bounds as drawn by render2 (its transform has the lift in it), moved down by `lift` (the game's own place)"""
    lo, hi = np.array(car['lo'], float), np.array(car['hi'], float)
    M = np.array(car['world'], float).reshape(4, 4).T   # column-major
    corners = np.array([[(hi if k & 1 else lo)[0], (hi if k & 2 else lo)[1], (hi if k & 4 else lo)[2], 1] for k in range(8)])
    w = (corners @ M.T)[:, :3]
    w[:, 1] -= lift
    return w


def edges(img):
    l = ndimage.gaussian_filter(lum(img), 2.0)
    g = np.hypot(ndimage.sobel(l, 0), ndimage.sobel(l, 1))
    H = g.shape[0]
    for a, b in HUD_BANDS:
        g[int(a * H):int(b * H)] = 0
    t = np.percentile(g[g > 0], 90) if (g > 0).any() else 1
    return g > max(t, 1e-3)


def edge_f1(a, b, tol=6):
    if a.sum() == 0 or b.sum() == 0:
        return 0.0
    da, db = ndimage.distance_transform_edt(~a), ndimage.distance_transform_edt(~b)
    p = (da[b] <= tol).mean()
    r = (db[a] <= tol).mean()
    return float(2 * p * r / max(p + r, 1e-9))


def skyline(e):
    """per column the first edge row from the top (below the HUD's top band); NaN where none"""
    H = e.shape[0]
    top = int(HUD_BANDS[0][1] * H)
    sub = e[top:]
    has = sub.any(0)
    return np.where(has, np.argmax(sub, 0) + top, np.nan)


def shift_between(a, b, box, search=24):
    """the (dx, dy) that best lines up b's gradient with a's inside box (x0, y0, x1, y1)"""
    x0, y0, x1, y1 = [int(v) for v in box]
    H, W = a.shape[:2]
    x0, y0, x1, y1 = max(x0, search), max(y0, search), min(x1, W - search), min(y1, H - search)
    if x1 - x0 < 12 or y1 - y0 < 12:
        return None
    ga = np.hypot(*np.gradient(ndimage.gaussian_filter(lum(a), 1.0)))
    gb = np.hypot(*np.gradient(ndimage.gaussian_filter(lum(b), 1.0)))
    A = ga[y0:y1, x0:x1]
    A = (A - A.mean()) / (A.std() + 1e-6)
    best, arg = -1e9, (0, 0)
    for dy in range(-search, search + 1, 2):
        for dx in range(-search, search + 1, 2):
            B = gb[y0 + dy:y1 + dy, x0 + dx:x1 + dx]
            B = (B - B.mean()) / (B.std() + 1e-6)
            c = (A * B).mean()
            if c > best:
                best, arg = c, (dx, dy)
    return arg[0], arg[1], float(best)


def horizon_rows(cam, W):
    """per column the image row of the horizon (the view directions level with the ground); NaN where the camera looks straight down"""
    asp = W / cam.H
    ndcx = (np.arange(W) + 0.5) / W * 2 - 1 - cam.off[0]
    num = -(cam.f[1] + cam.r[1] * cam.t * asp * ndcx)
    den = cam.u[1] * cam.t
    ndcy = num / den if abs(den) > 1e-6 else np.full(W, np.nan)
    ndcy = ndcy + cam.off[1]
    return (1 - ndcy) / 2 * cam.H


def void_mask(img, hz, sky_rgb, cfg):
    """pixels below the horizon (by margin rows) that show the sky or the clear colour: within void_dist of the sky colour (this
    frame's own band just over its horizon, else the run's) or of a listed clear colour, and smooth (no texture)"""
    H, W = img.shape[:2]
    rows = np.arange(H)[:, None]
    below = rows > (np.nan_to_num(hz, nan=-1e9)[None, :] + cfg.get('void_margin_px', 8))
    for a, b in HUD_BANDS:
        below[int(a * H):int(b * H)] = False
    cols = [np.asarray(c, np.float32) for c in ([sky_rgb] if sky_rgb is not None else []) + cfg.get('void_colours', [])]
    if not cols:
        return np.zeros((H, W), bool)
    d = np.min([np.linalg.norm(img - c, axis=2) for c in cols], axis=0)
    l = lum(img)
    smooth = ndimage.uniform_filter(np.abs(l - ndimage.uniform_filter(l, 5)), 5) < cfg.get('void_texture', 0.012)
    return below & (d < cfg.get('void_dist', 0.05)) & smooth


def sky_colour(img, hz):
    """the median colour of the band 8..30 rows over the horizon, where the horizon is on screen"""
    H, W = img.shape[:2]
    px = []
    for x in range(0, W, 8):
        h = hz[x]
        if np.isfinite(h) and 40 <= h <= H:
            px.append(img[int(h) - 30:int(h) - 8, x])
    if not px:
        return None
    return np.median(np.concatenate(px), 0)


def white_blots(img, ref, min_px):
    m = (img.min(2) > 0.93) & ((img.max(2) - img.min(2)) < 0.08)
    mr = ndimage.binary_dilation((ref.min(2) > 0.85), iterations=6)
    # the HUD is the game's own pixels in both frames (render2 lays it over pixel for pixel): where the two agree is not a blot
    same = ndimage.binary_dilation(np.abs(img - ref).max(2) < 0.04, iterations=2)
    H_, W_ = img.shape[:2]
    for a0, b0 in HUD_BANDS:
        same[int(a0 * H_):int(b0 * H_)] = True
    same[:int(0.86 * H_), :int(0.12 * W_)] = True    # the HUD's side widgets: the position ladder (left)
    same[:int(0.75 * H_), int(0.78 * W_):] = True    # place, lap, coins, map, clock (right)
    mr |= same
    lab, n = ndimage.label(m & ~mr)
    if n == 0:
        return []
    sizes = ndimage.sum(np.ones_like(lab), lab, range(1, n + 1))
    out = []
    for k in np.flatnonzero(sizes >= min_px):
        ys, xs = np.nonzero(lab == k + 1)
        out.append({'px': int(sizes[k]), 'at': [int(xs.mean()), int(ys.mean())]})
    return out


def lap_var(img, mask):
    l = lum(img)
    v = ndimage.laplace(l)
    return float(v[mask].var())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ref', required=True)
    ap.add_argument('--test', required=True)
    ap.add_argument('--kind', default='r2')
    ap.add_argument('--info', help='the r2 run (r2_f*.json): the camera and cars of each frame')
    ap.add_argument('--trace')
    ap.add_argument('--export', help='the export render2 draws: the rebuilt road under each car against the game\'s')
    ap.add_argument('--out', required=True)
    ap.add_argument('--config', default=C.CONFIG)
    ap.add_argument('--frames', type=int, default=0, help='at most this many frames (evenly spread)')
    ap.add_argument('--whole-track', action='store_true', help='render2 draws every race frame (RUSH_RENDER2_TRACK=1): judged everywhere as in the stretch')
    ap.add_argument('--crops', action='store_true', help='save each measured car window, reference | test (car_f<field>_<car>.png)')
    a = ap.parse_args()
    cfg = C.config(a.config)['frames']
    os.makedirs(a.out, exist_ok=True)
    info_dir = a.info or (a.test if a.kind == 'r2' else None)
    refs = sorted(glob.glob(os.path.join(a.ref, 'gl_f*.png')))
    fields = [int(re.search(r'f(\d+)', os.path.basename(p)).group(1)) for p in refs]
    tpre = 'r2_' if a.kind == 'r2' else 'gl_'
    pairs = []
    for f, r in zip(fields, refs):
        t = os.path.join(a.test, f'{tpre}f{f:06d}.png')
        if not os.path.exists(t) and a.kind == 'r2':
            t = os.path.join(a.test, f'r2gl_f{f:06d}.png')   # a frame render2 did not draw: the game's own picture of it
        if os.path.exists(t):
            pairs.append((f, r, t))
    if a.frames and len(pairs) > a.frames:
        pairs = [pairs[int(k)] for k in np.linspace(0, len(pairs) - 1, a.frames)]
    L = C.layout()
    S = C.Space(L['origin'])
    ground = None
    if a.export and os.path.exists(os.path.join(a.export, 'track4_stretch.gltf')):
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import geom as G
        scn = C.Scene(a.export)
        grid = C.TriGrid(scn.tris, 2.0)
        ground = {'visible': lambda xz, ceil: G.visible_ground(scn, grid, xz, ceil)}
    st = json.load(open(C.STRETCH))
    cen = np.array(st['centre'], float)
    from scipy.spatial import cKDTree
    ctree = cKDTree(cen[:, [0, 2]])

    def in_stretch(eye_gltf):
        g = S.game(np.asarray(eye_gltf, float))
        d, k = ctree.query(g[[0, 2]])
        return bool(d < 60 and st['s0'] <= cen[k, 3] <= st['s1'])   # the eye within ~18 m of the stretch's centre line
    trace = None
    if a.trace and os.path.exists(a.trace):
        trace = {f['field']: f for f in json.load(open(a.trace))['fields']}
    air = {}
    if trace:   # the player's car in the air (a jump): its height over the game's ground at each sampled field
        fs = [f for f, _, _ in pairs if f in trace]
        if fs:
            pos = np.array([trace[f]['pos'] for f in fs], float)
            q = C.game_ground(pos + [0, 2.0, 0])
            for f, hit, y, p in zip(fs, q['hit'], q['y'], pos):
                air[f] = round(float((p[1] - y) * C.FT), 2) if hit else None
    rows = []
    prev = None
    sky_t_run = sky_r_run = None
    run_ratios = []
    for f, rp, tp in pairs:
        ref, img = load(rp), load(tp)
        if ref.shape != img.shape:
            img = np.asarray(Image.fromarray((img * 255).astype(np.uint8)).resize((ref.shape[1], ref.shape[0])), np.float32) / 255
        info = None
        ip = os.path.join(info_dir, f'r2_f{f:06d}.json') if info_dir else None
        if ip and os.path.exists(ip):
            info = json.load(open(ip))
        fail = []
        row = {'field': f, 'ref': rp, 'test': tp, 'car_over_ground_m': air.get(f)}
        # where the eye is
        if info:
            row['stretch'] = in_stretch(info['eye'])
        elif trace and f in trace:
            row['stretch'] = in_stretch(S.gltf(np.array(trace[f]['eye'])))
        else:
            row['stretch'] = None
        # the whole frame's shift (capture timing), from the picture below the HUD's top band at half size
        gshift = None
        if info is not None:
            Hh_, Ww_ = ref.shape[:2]
            gs = shift_between(ref, img, (40, int(0.18 * Hh_), Ww_ - 40, int(0.84 * Hh_)), search=16)
            gshift = (gs[0], gs[1]) if gs and gs[2] > 0.3 else (0, 0)
            row['frame_shift_px'] = list(gshift)
        # 5 cars
        cars = []
        Hh = ref.shape[0]
        wbal = {id(im): np.maximum(im[int(0.16 * Hh):int(0.86 * Hh)].reshape(-1, 3).mean(0), 1e-3) for im in (ref, img)}
        if info:
            cam = Camera(info)
            H, W = ref.shape[:2]
            for car in info['cars']:
                i = car['index']
                if car.get('world') is None or None in car['world'] or None in car['lo']:
                    continue
                lift = (car.get('lift') or 0.0) if a.kind == 'r2' else 0.0
                wg = car_box(car, lift)                 # where the game has it
                pg, zg = cam.project(wg)
                if (zg <= 0.5).any():
                    continue
                x0, y0 = pg.min(0); x1, y1 = pg.max(0)
                if x0 < 0 or y0 < 0 or x1 > W or y1 > H or (y1 - y0) < cfg.get('car_min_px', 40):   # whole on screen and big enough to judge
                    continue
                pt, _ = cam.project(car_box(car, 0.0))  # where render2 drew it
                zc = float(np.mean(zg))
                c = {'car': i, 'box_px': [round(float(v)) for v in (x0, y0, x1, y1)], 'depth_m': round(zc, 1)}
                c['lift_cm'] = round(lift * 100, 1)
                c['lift_px'] = round(float(np.abs(pt - pg)[:, 1].max()), 1)
                if a.kind == 'r2' and car.get('gap') is not None:
                    c['gap_before_cm'] = round(car['gap'] * 100, 1)   # render2's own: its wheels over the rebuilt ground (info)
                if ground is not None:
                    # the visible road under the car against the game's: the rebuilt ground (the export) and the game's ground (its wheel
                    # ground query) under the car's middle; in a jump as on the road
                    mid = wg.mean(0)
                    rb, _ = ground['visible'](np.array([[mid[0], mid[2]]]), np.array([mid[1] + 0.5]))
                    gq = C.game_ground(S.game(mid[None]) + [0, 1.0, 0])
                    if np.isfinite(rb[0]) and gq['hit'][0]:
                        gy = (gq['y'][0] - S.o[1]) * C.FT   # glTF y of the game's ground
                        c['over_game_ground_m'] = round(float(wg[:, 1].min() - gy), 2)
                        c['road_dh_cm'] = round(float((rb[0] - gy) * 100), 1)
                        c['road_dh_px'] = round(c['road_dh_cm'] / 100 * cam.px_per_m(zc), 1)
                sh = shift_between(ref, img, (x0 - 10, y0 - 10, x1 + 10, y1 + 10))
                if sh:
                    c['shift_px'] = [sh[0], sh[1]]
                    c['shift_corr'] = round(sh[2], 2)
                # colour: the body's paint only, the same window of the car in both frames (the game's place: the box without the
                # lift, the lift being a few pixels): its upper middle (roof, hood, flanks: x 25..75 %, y 15..55 % of the box), no
                # shadow (value under 0.10), no lights or glints (value over 0.92, or red-orange and bright: tail and brake lights)
                def body(box, im):
                    bx0, by0, bx1, by1 = box
                    w_, h_ = bx1 - bx0, by1 - by0
                    ys = slice(int(max(by0 + 0.20 * h_, 0)), int(min(by0 + 0.50 * h_, H)))
                    xs = slice(int(max(bx0 + 0.30 * w_, 0)), int(min(bx0 + 0.70 * w_, W)))
                    px = im[ys, xs].reshape(-1, 3)
                    # the frame's own white balance (grey world over the picture less the HUD bands): a renderer's night tint is
                    # the look, not the car's paint
                    wb = wbal[id(im)]
                    px = np.clip(px / wb * wb.mean(), 0, 1)
                    v = px.max(1)
                    light = (px[:, 0] > 0.6) & (px[:, 0] > 1.6 * px[:, 2]) & (px[:, 0] > 1.3 * px[:, 1]) & (v > 0.7)
                    return px[(v > 0.10) & (v < 0.92) & ~light]
                win = (x0, y0, x1, y1)
                hr, sr = hsv_mean(body(win, ref)) if len(body(win, ref)) > 20 else (None, 0.0)
                ht, stt = hsv_mean(body(win, img)) if len(body(win, img)) > 20 else (None, 0.0)
                if a.crops:
                    bx0, by0, bx1, by1 = [int(v) for v in win]
                    crop = np.concatenate([ref[max(by0, 0):by1, max(bx0, 0):bx1], img[max(by0, 0):by1, max(bx0, 0):bx1]], 1)
                    if crop.size:
                        Image.fromarray((np.clip(crop, 0, 1) * 255).astype(np.uint8)).save(os.path.join(a.out, f'car_f{f:06d}_{i}.png'))
                c['hue_ref'], c['sat_ref'], c['hue'], c['sat'] = (None if hr is None else round(hr)), round(sr, 2), (None if ht is None else round(ht)), round(stt, 2)
                why = []
                airborne = (c.get('over_game_ground_m') or 0) > cfg.get('airborne_m', 0.6)   # in a jump: its contact is not judged
                c['airborne'] = bool(airborne)
                if a.kind == 'r2' and not airborne and abs(c['lift_cm']) > cfg['contact_cm']:
                    why.append(f"car {i} lifted {c['lift_cm']:+.0f} cm ({c['lift_px']:.0f} px) off the game's place")
                if 'road_dh_cm' in c and not airborne and abs(c['road_dh_cm']) > cfg['contact_cm']:
                    why.append(f"car {i}: the rebuilt road under it {c['road_dh_cm']:+.0f} cm ({abs(c['road_dh_px']):.0f} px) off the game's")
                if sh and gshift is not None:
                    # less the whole frame's shift (a capture of another sub-frame moves everything alike) and the lift's own pixels
                    rx, ry = sh[0] - gshift[0], sh[1] - gshift[1] + (c['lift_px'] if a.kind == 'r2' else 0)
                    c['shift_net_px'] = [int(rx), round(float(ry), 1)]
                    if sh[2] > 0.5 and max(abs(rx), abs(ry)) > cfg['car_px'] + 2:
                        why.append(f"car {i} drawn {rx:+.0f},{ry:+.0f} px from the reference (net of the frame's {gshift[0]:+d},{gshift[1]:+d})")
                # the paint's identity, not the grade: judged across the frame's cars below
                c['fail'] = why
                cars.append(c)
        # paint identity: render2 grades the picture its own way (AgX, warm street light), so a car's hue is judged against the other
        # cars of the same frame: each pair's hue difference against the reference's, and its saturation against the frame's own
        # saturation change (the grade); a car whose paint is wrong breaks both, a different grade breaks neither
        # the grade's own change of saturation: the median over this frame's cars (with three or more), else the run's so far
        ratios = [c['sat'] / c['sat_ref'] for c in cars if c['sat_ref'] > 0.2]
        run_ratios.extend(ratios)
        grade = float(np.median(ratios)) if len(ratios) >= 3 else (float(np.median(run_ratios)) if run_ratios else 1.0)
        col = [c for c in cars if c['hue_ref'] is not None and c['hue'] is not None and c['sat_ref'] > 0.3 and c['sat'] > 0.15]
        for c in cars:
            bad_pairs = []
            for o in col:
                if o is c or c not in col:
                    continue
                dr = ((c['hue_ref'] - o['hue_ref'] + 180) % 360) - 180
                dt = ((c['hue'] - o['hue'] + 180) % 360) - 180
                if abs(((dt - dr) + 180) % 360 - 180) > cfg['hue_deg'] * 1.5:
                    bad_pairs.append(o['car'])
            if col and len(bad_pairs) > max(1, (len(col) - 1) // 2):
                c['fail'].append(f"car {c['car']} paint: its hue against cars {bad_pairs} is not the reference's")
            if c['sat_ref'] > 0.25 and c['sat'] < c['sat_ref'] * grade * cfg.get('paint_sat_ratio', 0.5):
                c['fail'].append(f"car {c['car']} paint lost: saturation {c['sat']:.2f} vs {c['sat_ref']:.2f} (the frame's grade x{grade:.2f})")
        for c in cars:   # the paint is advisory (likeness); the car's place and its road are the gate
            fail += [('A5 ' if ' paint' in w else '5 ') + w for w in c['fail'] if (('A5 ' if ' paint' in w else '5 ') + w) not in fail]
        row['cars'] = cars
        # 6 layout
        ea, eb = edges(ref), edges(img)
        f1 = edge_f1(ea, eb)
        sa, sb = skyline(ea), skyline(eb)
        both = np.isfinite(sa) & np.isfinite(sb)
        sky = float(np.median(np.abs(sa[both] - sb[both]))) if both.sum() > 50 else None
        row['edge_f1'] = round(f1, 3)
        row['skyline_px'] = None if sky is None else round(sky, 1)
        # render2's frames are a rebuilt street (other detail, other edges): gross differences only; frames the game's own look drew
        # are the same track and renderer as the reference: close
        lim_f1, lim_sky = (cfg['layout_edge_f1'], cfg['skyline_px']) if info is not None or a.kind != 'r2' else (cfg['layout_edge_f1_game'], cfg['skyline_px_game'])
        if f1 < lim_f1:
            fail.append(f'A6 edges F1 {f1:.2f}')
        if sky is not None and sky > lim_sky:
            fail.append(f'A6 skyline {sky:.0f} px')
        # style (sharpness, smear, blots) is judged on render2's frames; a frame the game's own high-quality look drew (outside the
        # corridor, the shipping default) is judged on track feel only: layout, void, black
        style = a.kind != 'r2' or info is not None or a.whole_track
        # 9 void: sky or the clear colour below the horizon where the original shows solid ground
        if not info:
            # no render2 camera (the game drew it): no horizon; sky-coloured smooth pixels in the lower two thirds where the
            # reference's same pixels are not
            H_ = ref.shape[0]
            hz = np.full(ref.shape[1], H_ * 0.33)
            vt = void_mask(img, hz, img[int(0.17 * H_):int(0.25 * H_)].reshape(-1, 3).mean(0), cfg)
            vr = void_mask(ref, hz, ref[int(0.17 * H_):int(0.25 * H_)].reshape(-1, 3).mean(0), cfg)
            excess = vt & ~ndimage.binary_dilation(vr, iterations=4)
            lab, n = ndimage.label(excess)
            big = int(ndimage.sum(np.ones_like(lab), lab, range(1, n + 1)).max()) if n else 0
            row['void_px'] = [int(vt.sum()), int(vr.sum()), int(excess.sum()), big]
            if big >= cfg.get('void_blob_px', 300) or excess.mean() > cfg.get('void_frac', 0.003):
                # without render2's coverage pass (the game's own look drew it) the void is a colour estimate: advisory
                fail.append(f'A9 void (colour estimate): {excess.sum()} px of sky colour where the original has ground (largest {big} px)')
        if info:
            camv = Camera(info)
            hz = horizon_rows(camv, ref.shape[1])
            sk_t, sk_r = sky_colour(img, hz), sky_colour(ref, hz)
            if sk_t is not None:
                sky_t_run = sk_t
            if sk_r is not None:
                sky_r_run = sk_r
            cov = os.path.join(a.test, f'r2cov_f{f:06d}.png')
            if os.path.exists(cov):
                # render2's coverage pass (the same frame with no sky and no fog, exposed bright): whatever is black has no geometry
                cv = load(cov)
                Hc = cv.shape[0]
                vt = (cv.max(2) <= 3 / 255) & (np.arange(Hc)[:, None] > (np.nan_to_num(hz, nan=-1e9)[None, :] + cfg.get('void_margin_px', 8)))
                for a0, b0 in HUD_BANDS:
                    vt[int(a0 * Hc):int(b0 * Hc)] = False
                row['void_source'] = 'coverage'
            else:
                vt = void_mask(img, hz, sk_t if sk_t is not None else sky_t_run, cfg)
            vr = void_mask(ref, hz, sk_r if sk_r is not None else sky_r_run, cfg)
            excess = vt & ~ndimage.binary_dilation(vr, iterations=4)
            lab, n = ndimage.label(excess)
            big = 0
            if n:
                sizes = ndimage.sum(np.ones_like(lab), lab, range(1, n + 1))
                big = int(sizes.max())
            row['void_px'] = [int(vt.sum()), int(vr.sum()), int(excess.sum()), big]
            if big >= cfg.get('void_blob_px', 300) or excess.mean() > cfg.get('void_frac', 0.003):
                ys, xs = np.nonzero(lab == (np.argmax(sizes) + 1)) if n else ([0], [0])
                fail.append(f'9 void: {excess.sum()} px of sky / clear colour where the original has ground (largest {big} px at {int(np.mean(xs))},{int(np.mean(ys))})')
                row['void_at'] = [int(np.mean(xs)), int(np.mean(ys))]
                ov = (np.clip(img, 0, 1) * 255).astype(np.uint8).copy()
                ov[excess] = (255, 0, 255)
                hzi = np.clip(np.nan_to_num(hz, nan=-1), -1, ov.shape[0] - 1).astype(int)
                ok_ = hzi >= 0
                ov[hzi[ok_], np.flatnonzero(ok_)] = (0, 255, 0)
                Image.fromarray(np.concatenate([(np.clip(ref, 0, 1) * 255).astype(np.uint8), ov], 1)).save(os.path.join(a.out, f'void_f{f:06d}.jpg'))
                row['void_image'] = f'void_f{f:06d}.jpg'
        # 7 visibility (per frame)
        if info is not None and a.kind == 'r2':
            if info.get('player') == 0:   # render2 had the player's car and did not draw it (-1..-3: no car near the eye, r2_game.js)
                fail.append("7 player car not drawn")
            row['player'] = info.get('player')
            clip = info.get('clip') or [0]
            if int(clip[0]) & 1:
                fail.append('7 eye in a rebuilt solid')
            if int(clip[0]) & 2:
                fail.append('7 car in a rebuilt solid')
        elif a.kind == 'r2' and row['stretch']:
            fail.append('7 inside the stretch, no render2 frame')
        row['renderer'] = 'render2' if info is not None else ('game' if a.kind == 'r2' else 'reference')
        # 8 sanity
        black = float((img.max(2) < 0.02).mean()) - float((ref.max(2) < 0.02).mean())
        row['black_extra'] = round(black, 3)
        if black > cfg['black_frac'] * 0.6 or not np.isfinite(img).all():
            fail.append(f'8 black {black:.0%} more than the reference')
        blots = white_blots(img, ref, cfg['white_blot_px']) if style else []
        row['white_blots'] = blots
        if blots:
            fail.append(f"8 white blot {blots[0]['px']} px at {blots[0]['at']}")
        if prev is not None:
            # each in its own picture's contrast (render2's grade is punchier: the same motion changes more pixel values)
            dt = float(np.abs(lum(img) - lum(prev[1])).mean()) / max(float(lum(img).std()), 1e-3)
            dr = float(np.abs(lum(ref) - lum(prev[0])).mean()) / max(float(lum(ref).std()), 1e-3)
            row['motion'] = [round(dt, 4), round(dr, 4)]
            if style and dr > 0.05 and (dt / dr > cfg['smear_ratio'] or dr / max(dt, 1e-6) > cfg['smear_ratio'] * 1.5):
                fail.append(f'8 frame-to-frame change {dt:.3f} vs reference {dr:.3f}')
        prev = (ref, img)
        if row['stretch'] is False and style:
            H = ref.shape[0]
            m = np.zeros(ref.shape[:2], bool)
            m[int(0.16 * H):int(0.86 * H)] = True
            sr_, st_ = lap_var(ref, m), lap_var(img, m)
            row['sharpness'] = [round(st_, 6), round(sr_, 6)]
            if st_ < sr_ * cfg['sharp_ratio']:
                fail.append(f'A8 softer than the reference outside the stretch ({st_ / max(sr_, 1e-9):.2f}x)')
        row['fail'] = fail
        rows.append(row)
        print(f"[frames] f{f}: {'ok' if not fail else '; '.join(fail)[:160]}", flush=True)
    # 7 visibility (the run's counts)
    vis = []
    sp = os.path.join(a.test, 'stats_r2.json')
    stats = None
    if a.kind == 'r2' and os.path.exists(sp):
        stats = json.load(open(sp)).get('stats') or {}
        if stats.get('playerMissing', 0):
            vis.append(f"player car missing in {stats['playerMissing']} render2 frames")
        if stats.get('clipEye', 0):
            vis.append(f"eye inside a rebuilt solid in {stats['clipEye']} frames (last at {stats.get('clipEyeAt')})")
        if stats.get('clipCar', 0):
            vis.append(f"car inside a rebuilt solid in {stats['clipCar']} frames (last at {stats.get('clipCarAt')})")
        if stats.get('game', 0) and a.whole_track:
            vis.append(f"{stats['game']} race frames drawn by the game's renderer instead of render2")
    # contact sheets
    sheets = []
    per = 24
    tw, th = 400, 225
    for k in range(0, len(rows), per):
        chunk = rows[k:k + per]
        sheet = Image.new('RGB', (2 * tw + 360, th * len(chunk)), (16, 16, 16))
        d = ImageDraw.Draw(sheet)
        for n, r in enumerate(chunk):
            y = n * th
            sheet.paste(Image.open(r['ref']).convert('RGB').resize((tw, th)), (0, y))
            sheet.paste(Image.open(r['test']).convert('RGB').resize((tw, th)), (tw, y))
            for c in r['cars']:
                sx, sy = tw / ref.shape[1], th / ref.shape[0]
                bx = c['box_px']
                col = (255, 60, 60) if c['fail'] else (80, 220, 80)
                d.rectangle([bx[0] * sx, y + bx[1] * sy, bx[2] * sx, y + bx[3] * sy], outline=col)
                d.rectangle([tw + bx[0] * sx, y + bx[1] * sy, tw + bx[2] * sx, y + bx[3] * sy], outline=col)
            gate = [t for t in r['fail'] if not t.startswith('A')]
            col = (255, 80, 80) if gate else (240, 190, 80) if r['fail'] else (120, 230, 120)
            d.text((2 * tw + 8, y + 6), f"field {r['field']}  t {(r['field'] - rows[0]['field']) / 60:.1f} s  "
                   f"{'stretch' if r['stretch'] else 'outside' if r['stretch'] is False else ''}", fill=(230, 230, 230))
            d.text((2 * tw + 8, y + 22), f"edges F1 {r['edge_f1']}  skyline {r['skyline_px']} px", fill=(200, 200, 200))
            for m, t in enumerate((sorted(r['fail'], key=lambda t: t.startswith('A')) or ['ok'])[:10]):
                d.text((2 * tw + 8, y + 40 + 14 * m), t[:58], fill=(240, 190, 80) if t.startswith('A') else col)
            if gate:
                d.rectangle([0, y, 2 * tw - 1, y + th - 1], outline=(255, 40, 40), width=3)
        name = f'contact_{k // per:02d}.jpg'
        sheet.save(os.path.join(a.out, name), quality=85)
        sheets.append(name)
    by = {}
    for r in rows:
        for t in r['fail']:
            by.setdefault(t.split(' ')[0], []).append(r['field'])
    res = {'kind': a.kind, 'frames': len(rows), 'airborne_frames': sum(1 for r in rows if (r['car_over_ground_m'] or 0) > 1.0), 'failing_frames': sum(bool(r['fail']) for r in rows), 'by_check': {k: len(v) for k, v in by.items()},
           'visibility': vis, 'stats': stats, 'rows': rows, 'sheets': sheets}
    checks = {}
    # the gate: the functional track (cars on the road, visibility, void, blots and smear); advisory: likeness (paint, layout, sharpness)
    for k, name in (('5', '5 cars'), ('7', '7 visibility'), ('8', '8 sanity'), ('9', '9 void')):
        n = len(set(by.get(k, [])))
        checks[name] = {'pass': n == 0 and not (k == '7' and vis), 'frames': n}
    res['checks'] = checks
    res['advisory'] = {name: len(set(by.get(k, []))) for k, name in (('A5', 'paint frames'), ('A6', 'layout frames'), ('A8', 'sharpness frames'),
                                                                     ('A9', 'void estimate frames (the game drew them)'))}
    res['pass'] = all(c['pass'] for c in checks.values())
    json.dump(res, open(os.path.join(a.out, 'frames.json'), 'w'), indent=1)
    print(f"[frames] {len(rows)} frames, {res['failing_frames']} with a finding; " + ', '.join(f"{k} {'pass' if v['pass'] else 'FAIL'}" for k, v in checks.items())
          + f"; advisory {res['advisory']}")
    sys.exit(0 if res['pass'] else 1)


if __name__ == '__main__':
    main()
