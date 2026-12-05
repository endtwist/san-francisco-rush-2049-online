#!/usr/bin/env python3
"""tools/remaster/trackmap.py -- the track-select screen's map of San Francisco redrawn: vector source and renders at 8x, 4:3 and wide.

  tools/remaster/trackmap.py osm --shapes DIR --coast FILE
                                            OpenStreetMap -> remaster-art/trackmap/osm.json: the streets, parks and water of the
                                            city in the picture's texel units (an affine fit of the OSM coastline to the picture's
                                            coast); run once, its output is committed
  tools/remaster/trackmap.py trace          the N64 picture -> remaster-art/trackmap/vectors.json (the vector source)
  tools/remaster/trackmap.py render [--pack PACK_DIR]
                                            vectors.json + osm.json -> remaster-art/menu/background2.png (2560 x 1760 RGBA: the
                                            picture of BACKGROUND2_A / _B, its alpha the holes), remaster-art/menu/wide/
                                            background2.png + .cover (the picture on a 2.4:1 canvas, its sides continued); with
                                            --pack also installs them (menu_hd.py --background2 / --wide2)

What the screen is and how the game draws it: remaster-art/trackmap/NOTES.md. In short: the menus' scrolling glow (four mirrored
quads of BACKGROUND_SFX) and over it the 320 x 220 picture BACKGROUND2 in 35 strips whose transparent texels (the coastline, the
freeways, the Golden Gate Bridge and the circuit callouts) show the glow; the track outlines, the preview disc, the pills and
the text are the game's, drawn over it.

The picture's parts (trace):
  - the ground: the navy, a vertical ramp quantised to six bands (66 .. 24 blue): kept as the smooth ramp through the bands'
    steps (monotone cubic), dithered;
  - the land: the peninsula inside the coastline (the region the coast holes close off from the water, potrace curves), its
    tone the texels' own (a low-pass of their brightness on the texel grid, kept in the source), its fine detail the city
    itself: the streets, parks and lakes of OpenStreetMap (osm.json), placed by the fit, so the original's speckle becomes
    the street grid and its dark patches keep their place (the detail is scaled to the texels' low-pass tone);
  - the map lines (holes on the land and at its edge: the coastline, the freeways, the bridge): smooth curves through their
    texels' centre lines (Douglas-Peucker, then corner-keeping Chaikin), a width each from its texels; the faint dark rim the
    original has outside the coast, as a soft shadow;
  - the circuit callouts (holes off the land): as the menus' traces (menubg.trace_traces: straight runs snapped to the eight
    directions, square pads drawn round);
  - the emblem (right): outline and colour level contours as menubg.py's.
The wide picture: the same source on a canvas 2.4 times its height (screen-square pixels: a texel is 0.917 as wide as high),
the ramp continued, the sides (the Pacific left, the bay right: in the original only the city is drawn, the rest is the navy)
given new callouts in the original's style (seeded), every one inside the part the narrowest 21:9 window shows (none cut by its edge).
Needs numpy, Pillow, scipy, pycairo (render); scikit-image, potracer (trace); pyshp (osm).
"""
import argparse
import json
import math
import os
import subprocess
import sys

import numpy as np
from PIL import Image
from scipy import ndimage as ndi

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE)
from title_hd import N64_TEXTURES, picture_strips, screen_rows  # noqa: E402
import menubg  # noqa: E402
from menubg import Canvas, mask_of, shapes_path, traces_draw, emblem_colour, dither8, write_rgba  # noqa: E402

ART = os.path.join(ROOT, 'remaster-art')
SRC_DIR = os.path.join(ART, 'trackmap')
VECTORS = os.path.join(SRC_DIR, 'vectors.json')
OSM = os.path.join(SRC_DIR, 'osm.json')
MENU = os.path.join(ART, 'menu')
IMAGES = {'BACKGROUND2_A': 0, 'BACKGROUND2_B': 256}
PW, PH = 320, 220
SCALE = 8
TEXEL_ASPECT = (4.0 / 3.0) * PH / PW
WIDE_ASPECT = 2.4                 # the wide picture's aspect (21:9 windows are 2.33 .. 2.39)
WIDE_SHOWN = 2.33                 # the narrowest 21:9 window (2560 x 1080 is 2.37, 2520 x 1080 2.33): new callouts stay inside it
WIDE_HEIGHT = 1680
MAP_X = 140                       # the city and its lines are left of this texel column; the emblem right of it
BANDS = [(0, 66), (121, 57), (143, 49), (163, 41), (184, 33), (215, 24)]   # the ground's bands: first row, blue
BRIDGES = [(38, 0, 57, 42),       # x0, y0, x1, y1: the Golden Gate Bridge's line and the Bay Bridge's west span (map lines with
           (104, 30, 137, 56)]    # the coast's dark rim, not callouts)


# ---------------------------------------------------------------------------------------------------------------- the N64 picture

def n64_rgba():
    pic = np.zeros((PH, PW, 4), np.uint8)
    for key, image, y, w, h in picture_strips(IMAGES):
        t = np.asarray(Image.open(os.path.join(N64_TEXTURES, key + '.png')).convert('RGBA'))
        top, bottom = screen_rows(y, h, 1)
        pic[top:bottom, IMAGES[image]:IMAGES[image] + w] = t[::-1]
    return pic


def band_blue():
    b = np.zeros(PH, np.int32)
    for y0, v in BANDS:
        b[y0:] = v
    return b


def parts(pic):
    """the picture's parts on the texel grid: holes, ground (the band's own navy), land (the peninsula, its holes included),
    emblem (the rest right of MAP_X)"""
    rgb = pic[..., :3].astype(np.int32)
    holes = pic[..., 3] == 0
    ground = (rgb[..., 0] == 0) & (rgb[..., 1] == 0) & (rgb[..., 2] == band_blue()[:, None]) & ~holes
    # the water: everything the open navy reaches without crossing a hole (holes thickened by one texel to close their
    # diagonal gaps); the land is what it does not reach left of MAP_X: one region, the coast holes on its edge
    deep = ndi.binary_erosion(ground, np.ones((7, 7)), border_value=1)
    wall = ndi.binary_dilation(holes, np.ones((2, 2)))
    lab, _ = ndi.label(~wall)
    ids = np.unique(lab[deep & ~wall])
    water = np.isin(lab, ids[ids > 0])
    core = ~water & ~wall
    core[:, MAP_X:] = False
    # every piece of land between the freeways and the coast; not the slivers along the callouts, which are the navy (their
    # texels have no green: the land's palette ramp has)
    lab, n = ndi.label(core)
    green = ndi.mean((rgb[..., 1] > 0).astype(np.float32), lab, range(n + 1))
    green[0] = 0
    core = green[lab] >= 0.25
    land = ndi.binary_dilation(core, np.ones((3, 3))) & (core | holes | wall)
    # islands: the few texels of land colour off the peninsula (Yerba Buena Island, on the Bay Bridge)
    lab, n = ndi.label((rgb[..., 1] > 0) & ~holes & ~land, np.ones((3, 3)))
    sizes = ndi.sum(np.ones_like(lab), lab, range(n + 1))
    isl = (sizes[lab] >= 6) & (lab > 0)
    isl[:, MAP_X:] = False
    land |= ndi.binary_closing(isl, np.ones((2, 2)))
    # closed along the picture's bottom edge (the freeways leave through it): the cuts are filled
    land = ndi.binary_fill_holes(np.vstack([land, land.any(0, keepdims=True) & (np.cumsum(land[-1]) > 0) &
                                             (np.cumsum(land[-1][::-1])[::-1] > 0)]))[:-1]
    emblem = ~(ground | holes)
    emblem[:, :MAP_X] = False
    return dict(holes=holes, ground=ground, land=land, core=core, emblem=emblem)


# ---------------------------------------------------------------------------------------------------------------- trace

def chaikin(pts, corner_deg=70.0, iters=3):
    """corner-keeping Chaikin smoothing of an open polyline: a vertex turning more than corner_deg stays"""
    P = [np.asarray(p, float) for p in pts]
    for _ in range(iters):
        if len(P) < 3:
            return P
        out = [P[0]]
        for i in range(len(P) - 1):
            a, b = P[i], P[i + 1]
            keep_a = 0 < i and turn(P[i - 1], a, b) > corner_deg
            keep_b = i + 2 < len(P) and turn(a, b, P[i + 2]) > corner_deg
            q, r = a + (b - a) * 0.25, a + (b - a) * 0.75
            if keep_a:
                out.append(a)
            if i > 0:
                out.append(q)
            if i + 1 < len(P) - 1:
                out.append(r)
            if keep_b:
                out.append(b)
        out.append(P[-1])
        dedup = [out[0]]
        for p in out[1:]:
            if np.hypot(*(p - dedup[-1])) > 1e-6:
                dedup.append(p)
        P = dedup
    return P


def turn(a, b, c):
    u, v = b - a, c - b
    nu, nv = np.hypot(*u), np.hypot(*v)
    if nu < 1e-9 or nv < 1e-9:
        return 0.0
    return math.degrees(math.acos(max(-1.0, min(1.0, float(u @ v) / (nu * nv)))))


def trace_map_and_callouts(P_holes, map_region):
    """the holes split along their centre lines: the runs in the map region are map lines (smooth curves), the rest callouts
    (menubg traces, from the hole texels nearest those runs)"""
    S, paths, deg = menubg.skeleton_paths(P_holes)
    runs = []                                    # (path pixels, is map)
    for P in paths:
        cls = [bool(map_region[y, x]) for y, x in P]
        # runs of one class; a run of under 3 pixels between two of the other class takes theirs
        groups = []
        for q, c in zip(P, cls):
            if groups and groups[-1][1] == c:
                groups[-1][0].append(q)
            else:
                groups.append([[q], c])
        for i in range(1, len(groups) - 1):
            if len(groups[i][0]) < 3 and groups[i - 1][1] == groups[i + 1][1]:
                groups[i][1] = groups[i - 1][1]
        merged = []
        for g, c in groups:
            if merged and merged[-1][1] == c:
                merged[-1][0].extend(g)
            else:
                merged.append([list(g), c])
        for i, (g, c) in enumerate(merged):       # each run shares its first pixel with the run before (no gap between them)
            if i > 0:
                g.insert(0, merged[i - 1][0][-1])
            runs.append((g, c))
    pid = {}
    for k, (P, c) in enumerate(runs):
        for q in P:
            pid.setdefault(q, k)
    _, idx = ndi.distance_transform_edt(~S, return_indices=True)
    ys, xs = np.nonzero(P_holes)
    owner = np.full(P_holes.shape, -1, np.int32)
    owner[ys, xs] = [pid[(idx[0, y, x], idx[1, y, x])] for y, x in zip(ys, xs)]
    lines = []
    for k, (P, c) in enumerate(runs):
        if not c:
            continue
        n = len(P)
        ends_free = deg.get(P[0], 2) == 1 or deg.get(P[-1], 2) == 1
        if n <= 2 and ends_free:          # a skeleton spur at a junction or an end
            continue
        xy = np.array([(x + 0.5, y + 0.5) for y, x in P], float)
        ids = menubg.dp_idx(xy, 0.45, 0, n - 1) if n > 2 else [0, n - 1]
        pts = chaikin([xy[i] for i in ids])
        L = sum(float(np.hypot(*(b - a))) for a, b in zip(pts[:-1], pts[1:]))
        cnt = int((owner == k).sum())
        w_raw = cnt / max(L, 1.0)
        w = 1.0 if w_raw < 1.25 else 1.45 if w_raw < 1.8 else 2.0
        lines.append({'pts': [[round(float(p[0]), 3), round(float(p[1]), 3)] for p in pts], 'w': w})
    callout_mask = np.isin(owner, [k for k, (P, c) in enumerate(runs) if not c])
    # fragments of a few texels the split leaves at a junction with a map line (its round end covers them)
    lab, n = ndi.label(callout_mask, np.ones((3, 3)))
    sizes = ndi.sum(np.ones_like(lab), lab, range(n + 1))
    callout_mask &= sizes[lab] >= 4
    return lines, menubg.trace_traces(callout_mask)


def land_tone(pic, P, sigma, exclude=None):
    """the land's brightness on the texel grid, 0..1 (blue / 198), the holes (and `exclude`) filled from their neighbours,
    low-passed (sigma texels, normalised inside the land)"""
    b = pic[..., 2].astype(np.float32) / 198.0
    known = P['land'] & ~P['holes']
    if exclude is not None:
        known &= ~exclude
    _, idx = ndi.distance_transform_edt(~known, return_indices=True)
    f = b[idx[0], idx[1]]
    m = P['land'].astype(np.float32)
    num = ndi.gaussian_filter(f * m, sigma)
    den = ndi.gaussian_filter(m, sigma)
    return np.where(den > 1e-3, num / np.maximum(den, 1e-3), 0.0)


PATCH_SIGMA = 0.6      # the dark patches: the texels' brightness low-passed this much (texels) ...
PATCH_LEVEL = 0.2      # ... below this level (blue 40), upsampled PATCH_UP times (cubic) and traced
PATCH_UP = 4
PATCH_MIN = 1.2        # (texels squared: smaller specks are left to the street detail)


def dark_patches(pic, P):
    """the land's black patches (the parks, the hills, the reservoirs of the aerial picture the texels were made from): smooth
    curves, texel units; and their mask on the texel grid"""
    t = land_tone(pic, P, PATCH_SIGMA)
    up = ndi.zoom(t, PATCH_UP, order=3, grid_mode=True, mode='nearest')
    land_up = ndi.zoom(P['land'].astype(np.float32), PATCH_UP, order=1, grid_mode=True, mode='nearest') > 0.5
    m = (up < PATCH_LEVEL) & land_up
    curves = menubg.trace_shapes(m, int(PATCH_MIN * PATCH_UP * PATCH_UP), 1.0)
    k = 1.0 / PATCH_UP
    scaled = [[[round(st[0] * k, 3), round(st[1] * k, 3)],
               [[sg[0]] + [round(v * k, 3) for v in sg[1:]] for sg in segs]] for st, segs in curves]
    mask = ndi.zoom(m.astype(np.float32), 1.0 / PATCH_UP, order=1, grid_mode=True, mode='grid-constant') > 0.5
    return scaled, mask


def land_ramp(pic, P):
    """green as a function of blue on the land (the palette's single-hue ramp): [[blue, green], ...]"""
    rgb = pic[..., :3].astype(np.int32)
    sel = P['land'] & ~P['holes']
    out = []
    for b in np.unique(rgb[sel][:, 2]):
        g = rgb[sel][rgb[sel][:, 2] == b][:, 1]
        out.append([int(b), round(float(g.mean()), 2)])
    return out


def cmd_trace(a):
    pic = n64_rgba()
    P = parts(pic)
    map_region = ndi.binary_dilation(P['core'], np.ones((5, 5))) | ndi.binary_dilation(P['land'], np.ones((3, 3)))
    for x0, y0, x1, y1 in BRIDGES:
        map_region[y0:y1, x0:x1] = True
    lines, callouts = trace_map_and_callouts(P['holes'], map_region)
    # rim: the dark texels just outside the coast (their mean darkening of the band colour)
    d = ndi.distance_transform_edt(~P['holes'])
    rim_sel = ~P['land'] & ~P['holes'] & (d < 1.5) & map_region
    rim_sel[:, MAP_X:] = False
    rim = float(1.0 - (pic[..., 2][rim_sel].astype(np.float32) / band_blue()[:, None].repeat(PW, 1)[rim_sel]).mean())
    patches, pmask = dark_patches(pic, P)
    tone = land_tone(pic, P, 2.0, ndi.binary_dilation(pmask))
    fine = land_tone(pic, P, 0.7, ndi.binary_dilation(pmask))
    lx1 = int(np.nonzero(P['land'].any(0))[0].max()) + 2
    src = {
        'about': 'tools/remaster/trackmap.py trace: the vector source of the track-select background (BACKGROUND2_A/_B), texel '
                 'units (x 0..320, y 0..220 top down); see remaster-art/trackmap/NOTES.md',
        'size': [PW, PH],
        'bands': BANDS,
        'land': menubg.trace_shapes(P['land'], 2),
        'patches': patches,
        'land_fine': {'w': lx1, 'h': PH, 'v': [round(float(v), 3) for v in fine[:, :lx1].ravel()]},
        'land_tone': {'w': lx1, 'h': PH, 'v': [round(float(v), 3) for v in tone[:, :lx1].ravel()]},
        'land_ramp': land_ramp(pic, P),
        'rim': round(rim, 3),
        'map_lines': lines,
        'traces': callouts,
        'emblem': menubg.trace_shapes(P['emblem'], 2),
        'levels': menubg.trace_levels(pic, P['emblem']),
    }
    os.makedirs(SRC_DIR, exist_ok=True)
    with open(VECTORS, 'w') as f:
        json.dump(src, f, separators=(',', ':'))
    print(f'[trackmap] {VECTORS}: land {len(src["land"])} curves, {len(lines)} map lines, {len(callouts)} callout paths '
          f'({sum(len(t["pads"]) for t in callouts)} pads), {len(patches)} dark patches, rim {rim:.2f}, emblem {len(src["emblem"])} curves')


# ---------------------------------------------------------------------------------------------------------------- osm

def cmd_osm(a):
    """OpenStreetMap -> osm.json in texel units. The fit: an affine map lon/lat -> texel (x, y), by iterated closest points
    between the OSM coastline (Overpass 'natural=coastline' ways, a.coast) and the picture's coast (the land's edge texels), both ways, from three hand-placed points (the Golden Gate Bridge's south end, Point Lobos, Pier 39)."""
    import shapefile
    from scipy.spatial import cKDTree
    pic = n64_rgba()
    P = parts(pic)
    outside = ~P['land']
    outside[:, MAP_X:] = False
    coast = P['land'] & ndi.binary_dilation(outside, np.ones((3, 3)))
    ys, xs = np.nonzero(coast)
    tex = np.c_[xs + 0.5, ys + 0.5]
    tex = tex[(tex[:, 1] > 36) & (tex[:, 1] < 214)]
    ll = np.array([(g['lon'], g['lat']) for e in json.load(open(a.coast))['elements'] if e['type'] == 'way'
                   for g in e['geometry']])
    ll = ll[(ll[:, 1] > 37.60) & (ll[:, 1] < 37.815) & (ll[:, 0] < -122.35)]

    def fit(s, d):
        return np.linalg.lstsq(np.c_[s, np.ones(len(s))], d, rcond=None)[0]

    def apply(M, s):
        return np.c_[s, np.ones(len(s))] @ M
    M = fit(np.array([[-122.4770, 37.8105], [-122.5140, 37.7800], [-122.4098, 37.8087]]),
            np.array([[50.0, 40.0], [27.0, 57.0], [106.0, 52.0]]))
    tt = cKDTree(tex)
    for thr in np.linspace(12.0, 2.5, 60):     # pairs nearer than a threshold shrinking from 12 to 2.5 texels
        Q = apply(M, ll)
        inside = (Q[:, 1] > 36) & (Q[:, 1] < 214) & (Q[:, 0] > 0) & (Q[:, 0] < 150)
        dd, ii = tt.query(Q[inside])
        d2, i2 = cKDTree(Q[inside]).query(tex)
        M = fit(np.r_[ll[inside][dd < thr], ll[inside][i2[d2 < thr]]], np.r_[tex[ii[dd < thr]], tex[d2 < thr]])
    Q = apply(M, ll)
    inside = (Q[:, 1] > 36) & (Q[:, 1] < 214) & (Q[:, 0] > 0) & (Q[:, 0] < 150)
    dd, _ = tt.query(Q[inside])
    print(f'[trackmap] fit: OSM coast -> picture coast, median {np.median(dd):.2f} texels, mean {dd.mean():.2f}')
    # then a smooth warp (thin-plate spline) that takes the real coast onto the picture's stylised one, so the city fills the
    # land as drawn: pairs of nearest points along the coast (every second picture coast texel to the warped OSM coast within
    # 10 texels), refitted three times as the warp settles
    from scipy.interpolate import RBFInterpolator
    tex_s = tex[::2]
    A = apply(M, ll)
    src_pts, warp = None, None
    for it in range(3):
        W = A if warp is None else A + warp(A)
        d, i = cKDTree(W).query(tex_s)
        ok = d < 10.0
        src_pts = A[i[ok]]
        disp = tex_s[ok] - src_pts
        warp = RBFInterpolator(src_pts, disp, kernel='thin_plate_spline', smoothing=40.0, degree=1)
    W = A + warp(A)
    inside = (W[:, 1] > 36) & (W[:, 1] < 214) & (W[:, 0] > 0) & (W[:, 0] < 150)
    dd, _ = tt.query(W[inside])
    print(f'[trackmap] warp: OSM coast -> picture coast, median {np.median(dd):.2f} texels, mean {dd.mean():.2f} '
          f'({len(src_pts)} pairs)')
    box = (-6.0, -6.0, MAP_X + 6.0, PH + 6.0)

    def project(pts):
        q = apply(M, np.asarray(pts, float))
        return q + warp(q)

    def simplify(q, tol=0.04):
        if len(q) < 3:
            return list(range(len(q)))
        return menubg.dp_idx(q, tol, 0, len(q) - 1)

    land = P['land']

    def on_land(s):
        xi = np.clip(s[:, 0].astype(int), 0, PW - 1)
        yi = np.clip(s[:, 1].astype(int), 0, PH - 1)
        return land[yi, xi].mean()

    def collect(name, kinds, closed, land_only=False):
        out = {}
        r = shapefile.Reader(os.path.join(a.shapes, name))
        for sr in r.iterShapeRecords(fields=['type']):
            t = sr.record['type']
            if t not in kinds:
                continue
            sh = sr.shape
            pts, pp = sh.points, list(sh.parts) + [len(sh.points)]
            for i0, i1 in zip(pp[:-1], pp[1:]):
                q = project(pts[i0:i1])
                if len(q) < 2:
                    continue
                if q[:, 0].max() < box[0] or q[:, 0].min() > box[2] or q[:, 1].max() < box[1] or q[:, 1].min() > box[3]:
                    continue
                # a jump of over 2 km between two vertices is a broken way (the extract's clipping): split there
                seg = np.hypot(*np.diff(q, axis=0).T)
                cuts = [0] + [j + 1 for j in np.nonzero(seg > 15.0)[0]] + [len(q)]
                for c0, c1 in zip(cuts[:-1], cuts[1:]):
                    s = q[c0:c1]
                    if len(s) < (3 if closed else 2):
                        continue
                    if land_only and on_land(s) < 0.9:     # (the bay and the ocean where the warp takes them onto the land)
                        continue
                    s = s[simplify(s)]
                    out.setdefault(t, []).append([[round(float(x), 3), round(float(y), 3)] for x, y in s])
        return out
    road_kinds = {'motorway', 'trunk', 'primary', 'secondary', 'tertiary', 'residential', 'unclassified', 'living_street',
                  'service', 'pedestrian', 'motorway_link', 'trunk_link', 'primary_link', 'secondary_link', 'tertiary_link',
                  'footway', 'path', 'track', 'cycleway'}
    data = {
        'about': 'tools/remaster/trackmap.py osm: OpenStreetMap data (c) OpenStreetMap contributors, ODbL '
                 '(https://www.openstreetmap.org/copyright), from the BBBike extract SanFrancisco.osm.shp, projected into the '
                 'track-select picture\'s texel units by the affine fit "affine" (lon, lat, 1) -> (x, y) and a thin-plate-spline warp '
                 'of the coast onto the picture\'s',
        'affine': [[round(float(v), 6) for v in row] for row in M],
        'roads': collect('roads', road_kinds, False),
        'green': collect('natural', {'park', 'forest'}, True),
        'grass': collect('landuse', {'grass', 'cemetery', 'meadow', 'recreation_groun', 'village_green', 'allotments'}, True),
        'water': collect('natural', {'water'}, True, land_only=True),
    }
    with open(OSM, 'w') as f:
        json.dump(data, f, separators=(',', ':'))
    n = sum(len(v) for k in ('roads', 'green', 'grass', 'water') for v in data[k].values())
    print(f'[trackmap] {OSM}: {n} ways, {os.path.getsize(OSM) / 1e6:.1f} MB')


# ---------------------------------------------------------------------------------------------------------------- render

def canvas_43():
    return Canvas(PW * SCALE, PH * SCALE, 0.0, float(SCALE), float(SCALE))


def canvas_wide():
    h = WIDE_HEIGHT
    sy = h / PH
    sx = sy * TEXEL_ASPECT
    w = int(round(WIDE_ASPECT * h))
    w += w % 2
    return Canvas(w, h, PW / 2 - (w / 2) / sx, sx, sy)


def ground_ramp(cv, bands):
    """the navy's blue per canvas row: the monotone cubic through the bands' steps (each step halfway between two bands' blues
    at the band's first row), flat above the first step"""
    from scipy.interpolate import PchipInterpolator
    ys = [0.0, bands[1][0] - 16.0]
    vs = [float(bands[0][1]), float(bands[0][1])]
    for (y0, v0), (y1, v1) in zip(bands[:-1], bands[1:]):
        ys.append(float(y1))
        vs.append((v0 + v1) / 2.0)
    ys.append(float(PH))
    vs.append(bands[-1][1] - 2.0)
    f = PchipInterpolator(ys, vs, extrapolate=True)
    _, ty = cv.texel_coords()
    return f(np.clip(ty, 0, PH)).astype(np.float32)


def polyline_path(c, pts, close=False):
    c.move_to(*pts[0])
    for p in pts[1:]:
        c.line_to(*p)
    if close:
        c.close_path()


def map_lines_draw(c, lines, extra=0.0):
    import cairo
    c.set_line_cap(cairo.LINE_CAP_ROUND)
    c.set_line_join(cairo.LINE_JOIN_ROUND)
    for ln in lines:
        c.set_line_width(ln['w'] + extra)
        polyline_path(c, ln['pts'])
        c.stroke()


ROAD_W = {'motorway': 0.34, 'trunk': 0.30, 'primary': 0.26, 'secondary': 0.22, 'tertiary': 0.18, 'residential': 0.14,
          'unclassified': 0.14, 'living_street': 0.12, 'pedestrian': 0.10, 'service': 0.07, 'motorway_link': 0.16,
          'trunk_link': 0.16, 'primary_link': 0.14, 'secondary_link': 0.13, 'tertiary_link': 0.12}
PATH_W = {'footway': 0.05, 'path': 0.05, 'track': 0.06, 'cycleway': 0.05}


def city_detail(cv, osm):
    """the city's fine detail on the canvas, 0..1: the blocks 0.5, the streets 1, the park paths 0.3 over the parks 0.07,
    lakes 0; and where the map has anything (the rest is land the real city does not cover: open hillside, or the picture's
    stylised edge)"""
    import cairo

    def fill(groups):
        def draw(c):
            c.set_fill_rule(cairo.FILL_RULE_EVEN_ODD)
            for g in groups:
                for ring in g:
                    polyline_path(c, ring, True)
            c.fill()
        return mask_of(cv, draw)

    def stroke(groups, widths):
        def draw(c):
            c.set_line_cap(cairo.LINE_CAP_ROUND)
            c.set_line_join(cairo.LINE_JOIN_ROUND)
            for kind, ways in groups.items():
                w = widths.get(kind)
                if not w:
                    continue
                c.set_line_width(w)
                for way in ways:
                    polyline_path(c, way)
                c.stroke()
        return mask_of(cv, draw)
    green = fill(osm['green'].values())
    grass = fill(osm['grass'].values())
    water = fill(osm['water'].values())
    streets = stroke(osm['roads'], ROAD_W)
    paths = stroke(osm['roads'], PATH_W)
    d = np.full((cv.h, cv.w), 0.5, np.float32)
    park = np.clip(green + 0.75 * grass, 0, 1)
    d += (0.07 - d) * park
    d += (0.3 - d) * paths * park
    d += (1.0 - d) * streets
    d *= 1.0 - water
    return d, np.clip(streets + paths + park + water, 0, 1)


def tone_on(cv, tone):
    """the texel-grid tone (land_tone) sampled on the canvas (cubic, its own grid's texel centres)"""
    g = np.array(tone['v'], np.float32).reshape(tone['h'], tone['w'])
    xs, ys = cv.texel_coords()
    X = np.clip(xs - 0.5, 0, tone['w'] - 1)
    Y = np.clip(ys - 0.5, 0, tone['h'] - 1)
    out = ndi.map_coordinates(g, np.meshgrid(Y, X, indexing='ij'), order=3, mode='nearest')
    return np.clip(out, 0, 1).astype(np.float32)


def land_colour(cv, src, osm, land_m):
    """the land's RGB on the canvas: the city detail scaled so its broad low-pass (sigma 2 texels) is the texels' (both without
    the dark patches); where the map has nothing within a texel, the texels' own fine tone (land_fine); the dark patches over
    it; through the palette's blue -> green ramp"""
    d, has = city_detail(cv, osm)
    tone = tone_on(cv, src['land_tone'])
    fine = tone_on(cv, src['land_fine'])
    pm = mask_of(cv, lambda c: (shapes_path(c, src['patches']), c.fill()))
    sig = (cv.sy * 2.0, cv.sx * 2.0)
    empty = 1.0 - np.clip(ndi.gaussian_filter(has, (cv.sy * 0.8, cv.sx * 0.8)) * 4.0, 0, 1)
    m = np.clip(land_m, 0, 1) * (1.0 - pm) * (1.0 - empty)
    lp = ndi.gaussian_filter(d * m, sig) / np.maximum(ndi.gaussian_filter(m, sig), 1e-3)
    gain = np.clip(tone / np.maximum(lp, 0.05), 0.3, 2.5)
    lum = np.clip(d * gain, 0, 1.1)
    lum += (fine - lum) * empty
    lum += (PATCH_TONE - lum) * pm
    blue = lum * 198.0
    ramp = np.array(src['land_ramp'], np.float32)
    green = np.interp(blue, ramp[:, 0], ramp[:, 1])
    out = np.zeros((cv.h, cv.w, 3), np.float32)
    out[..., 1] = green
    out[..., 2] = np.clip(blue, 0, 255)
    return out


PATCH_TONE = 0.025     # the patches' brightness (blue 5: the texels' blacks are 0 .. 16)


def compose(cv, src, osm, callouts):
    """the picture on canvas cv: float RGB 0..255 and the holes' coverage"""
    ramp = ground_ramp(cv, src['bands'])
    rgb = np.zeros((cv.h, cv.w, 3), np.float32)
    rgb[..., 2] = ramp[:, None]
    land_m = mask_of(cv, lambda c: (shapes_path(c, src['land']), c.fill()))
    # the rim: a soft shadow along the map lines, outside the land
    sh = mask_of(cv, lambda c: map_lines_draw(c, src['map_lines'], 1.6))
    sh = ndi.gaussian_filter(sh, (0.35 * cv.sy, 0.35 * cv.sx))
    rgb *= (1.0 - src['rim'] * sh * (1.0 - land_m))[..., None]
    rgb += (land_colour(cv, src, osm, land_m) - rgb) * land_m[..., None]
    m_emb = mask_of(cv, lambda c: (shapes_path(c, src['emblem']), c.fill()))
    rgb += (emblem_colour(cv, src['levels']) - rgb) * m_emb[..., None]
    holes = mask_of(cv, lambda c: (map_lines_draw(c, src['map_lines']), traces_draw(c, callouts)))
    return rgb, holes


def side_callouts(src, cv, seed=2049):
    """new callouts for the wide picture's sides in the original's style: long level runs with 45-degree chamfers, brackets,
    a pad at the free end; inside the part of the canvas a WIDE_SHOWN window shows, clear of the frame's own; seeded"""
    rng = np.random.default_rng(seed)
    half = WIDE_SHOWN * cv.h / cv.sx / 2.0                     # the shown half-width (texels)
    x_lo, x_hi = PW / 2 - half + 3.0, PW / 2 + half - 3.0
    gx0 = math.floor(x_lo) - 4
    gw = int(math.ceil(x_hi - gx0)) + 8
    occ = np.zeros((PH, gw), bool)

    def cells(pts, r):
        for (xa, ya), (xb, yb) in zip(pts[:-1], pts[1:]):
            L = max(math.hypot(xb - xa, yb - ya), 1e-6)
            for t in np.linspace(0, 1, int(L * 3) + 2):
                x, y = xa + (xb - xa) * t, ya + (yb - ya) * t
                yield int(y - r), int(y + r), int(x - r - gx0), int(x + r - gx0)

    def mark(pts, r):
        for y0, y1, xa, xb in cells(pts, r):
            occ[max(0, y0):max(0, y1 + 1), max(0, xa):max(0, xb + 1)] = True

    # the 16:10 and 16:9 windows' edges: no vertical run or pad right at one (it would hug the edge of the screen)
    edges = [PW / 2 + sgn * a * cv.h / cv.sx / 2.0 for a in (1.6, 16 / 9) for sgn in (-1, 1)]

    def free(pts, r):
        for (x, y) in pts:
            if not (x_lo <= x <= x_hi and 6 <= y <= PH - 6):
                return False
        for e in edges:
            if any(abs(x - e) < 5.0 for x, _ in (pts[0], pts[-1])):
                return False
            for (xa, ya), (xb, yb) in zip(pts[:-1], pts[1:]):
                if abs(xa - xb) < 1e-6 and abs(xa - e) < 5.0:
                    return False
        for y0, y1, xa, xb in cells(pts, r):
            if y0 < 0 or y1 >= PH or xa < 0 or xb >= gw or occ[y0:y1 + 1, xa:xb + 1].any():
                return False
        return True
    occ[:, max(0, int(-2 - gx0)):min(gw, int(PW + 2 - gx0) + 1)] = True   # the frame's inside is the original's
    # the original's callouts off the map: their share of the area right of the emblem's column, the target density
    pic = n64_rgba()
    holes = pic[..., 3] == 0
    target = 0.9 * holes[:, 150:].mean()
    side_area = (x_hi - x_lo - PW - 4) * PH
    area, out, attempts = 0.0, [], 0
    while area / max(side_area, 1) < target and attempts < 8000:
        attempts += 1
        side = rng.choice([-1, 1])
        lo, hi = (x_lo, -4.0) if side < 0 else (PW + 4.0, x_hi)
        x, y = rng.uniform(lo, hi), rng.uniform(10, PH - 10)
        hd = -side if rng.random() < 0.5 else side                 # heading of the first run
        kind = rng.random()
        pts = [(x, y)]
        if kind < 0.35:                                            # a long run ending in a chamfered turn down or up
            L1 = rng.uniform(30, 90)
            p1 = (x + hd * L1, y)
            c = rng.uniform(4, 9)
            vd = rng.choice([-1, 1])
            p2 = (p1[0] + hd * c, p1[1] + vd * c)
            pts += [p1, p2, (p2[0], p2[1] + vd * rng.uniform(15, 60))]
        elif kind < 0.6:                                           # a bracket: run, chamfer, long vertical, chamfer, run
            L1 = rng.uniform(15, 50)
            c = rng.uniform(4, 9)
            vd = rng.choice([-1, 1])
            V = rng.uniform(30, 90)
            p1 = (x + hd * L1, y)
            p2 = (p1[0] + hd * c, p1[1] + vd * c)
            p3 = (p2[0], p2[1] + vd * V)
            p4 = (p3[0] - hd * c, p3[1] + vd * c)
            pts += [p1, p2, p3, p4, (p4[0] - hd * rng.uniform(15, 50), p4[1])]
        elif kind < 0.85:                                          # a straight run
            pts += [(x + hd * rng.uniform(30, 100), y)]
        else:                                                      # a run, a 45-degree dogleg, a run
            L1 = rng.uniform(20, 60)
            dy = rng.choice([-1, 1]) * rng.uniform(5, 18)
            p1 = (x + hd * L1, y)
            p2 = (p1[0] + hd * abs(dy), p1[1] + dy)
            pts += [p1, p2, (p2[0] + hd * rng.uniform(20, 60), p2[1])]
        if free(pts, 4.0):
            mark(pts, 4.5)
            w = 1.1
            pad = 2.6 if rng.random() < 0.7 else 3.2
            pads = [[round(pts[-1][0], 3), round(pts[-1][1], 3), pad]]
            if rng.random() < 0.5:
                pads.append([round(pts[0][0], 3), round(pts[0][1], 3), pad])
            items = [{'line': [round(a_[0], 3), round(a_[1], 3), round(b_[0], 3), round(b_[1], 3)], 'w': w}
                     for a_, b_ in zip(pts[:-1], pts[1:])]
            out.append({'items': items, 'pads': pads})
            area += sum(math.hypot(b_[0] - a_[0], b_[1] - a_[1]) for a_, b_ in zip(pts[:-1], pts[1:])) * w + len(pads) * pad * pad * 0.785
    return out


def cmd_render(a):
    src = json.load(open(VECTORS))
    osm = json.load(open(OSM))
    cv = canvas_43()
    rgb, holes = compose(cv, src, osm, src['traces'])
    bg = os.path.join(MENU, 'background2.png')
    write_rgba(bg, rgb, 1.0 - holes, 11)
    print(f'[trackmap] {bg} {cv.w}x{cv.h}')
    cw = canvas_wide()
    extra = side_callouts(src, cw)
    rgb, holes = compose(cw, src, osm, src['traces'] + extra)
    wp = os.path.join(MENU, 'wide', 'background2.png')
    write_rgba(wp, rgb, 1.0 - holes, 13)
    px0 = (0 - cw.x0) * cw.sx
    with open(os.path.join(MENU, 'wide', 'background2.cover'), 'w') as f:
        f.write(f'picture {px0:.3f} 0 {PW * cw.sx:.3f} {cw.h} rows 1 look 0 layers 1\n')
    with open(os.path.join(SRC_DIR, 'side_callouts.json'), 'w') as f:
        json.dump(extra, f, separators=(',', ':'))
    print(f'[trackmap] {wp} {cw.w}x{cw.h}: the picture at x {px0:.1f} .. {px0 + PW * cw.sx:.1f}, {len(extra)} new callouts')
    if a.pack:
        install(a.pack)


def install(pack):
    subprocess.run([sys.executable, os.path.join(HERE, 'menu_hd.py'), '--out', pack, '--background2',
                    os.path.join(MENU, 'background2.png'), '--wide2', os.path.join(MENU, 'wide', 'background2.png')],
                   check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    o = sub.add_parser('osm', help='OpenStreetMap shapes -> remaster-art/trackmap/osm.json')
    o.add_argument('--shapes', required=True, help='the folder of the BBBike SanFrancisco.osm.shp extract\'s shape files')
    o.add_argument('--coast', required=True, help='Overpass JSON of the natural=coastline ways (37.6..37.85, -122.55..-122.35)')
    sub.add_parser('trace', help='the N64 picture -> remaster-art/trackmap/vectors.json')
    r = sub.add_parser('render', help='vectors.json + osm.json -> remaster-art/menu/ (and a pack with --pack)')
    r.add_argument('--pack', help='also install into this pack folder (menu_hd.py)')
    a = ap.parse_args()
    {'osm': cmd_osm, 'trace': cmd_trace, 'render': cmd_render}[a.cmd](a)


if __name__ == '__main__':
    main()
