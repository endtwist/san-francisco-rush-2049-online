"""Find the Dreamcast texture behind each N64 texture key through the geometry both versions share.

The Dreamcast levels hold the N64's objects under the same OBHD names with the same object-local
vertex positions (tools/dc/dcobjs.py; the N64 meshes are tools/content/meshes/<venue>[_props|_sky]_mesh.json).
Triangles are compared in world space, the Dreamcast objects at their <level>WORLDS placements (names are not
relied on: battle arena 1's N64 instance names are other objects'; the sky, camera-anchored, pairs by name). For
every N64 triangle the matcher finds the Dreamcast triangle it lies on,
carries the N64 triangle's corners into that triangle's texture space, and solves the affine map from
N64 texel coordinates to Dreamcast texel coordinates. Each key's triangles vote, weighted by area:
first for the Dreamcast texture and the linear part of the map (its scale and orientation), then,
among those, for the offset (the N64 tile's origin in the Dreamcast texture). The result does not
depend on palettes, recolouring or tiling periods; the image matcher only cross-checks it.

  match_venue(venue, blob, sid_of) -> {key: candidate | None}

A candidate has the matcher's fields (source, cw, ch, cc, mae, kind='geometry') plus 'affine'
(2x2, N64 texel -> Dreamcast texel), 'offset', 'support' (share of the key's triangle area that voted
for the chosen texture and scale), 'offset_support' and 'paired' (share that lay on a Dreamcast
triangle). extract() resamples the Dreamcast texture through the map, wrapping at its edges.
Everything is deterministic: objects, triangles and votes are visited in a fixed order, ties break
on the texture index, the map and the offset.
"""
import collections, json, os, sys

import numpy as np
import cv2

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'dc'))
MESHES = os.path.join(ROOT, 'tools', 'content', 'meshes')

PLANE_TOLERANCE = 0.5      # feet: an N64 triangle's centre must lie this close to the Dreamcast triangle's plane
INSIDE_TOLERANCE = 0.02    # barycentric slack at the Dreamcast triangle's edges
IMAGE_OFFSET_MARGIN = 0.15   # refine(): how much better an offset only the image found must correlate,
IMAGE_OFFSET_MIN_CC = 0.8    # and how well (a redrawn Dreamcast road correlates weakly anywhere: the votes stand)
N64_TEXEL_ORIGIN = 0.5     # N64 S/T (10.5) address texel corners half a texel before the Dreamcast u, v


def dc_triangles(blob, obj, txhd):
    """The object's textured triangles: positions (n, 3, 3), Dreamcast texel coordinates (n, 3, 2), TXHD index (n,)."""
    import dcobjs
    strips, _ = dcobjs.parse_stream(blob, obj['lods'][0]['off'])
    P, U, X = [], [], []
    for s in strips:
        if s.tex is None or s.tex >= len(txhd) or not txhd[s.tex]['w']:
            continue
        w, h = txhd[s.tex]['w'], txhd[s.tex]['h']
        for tri in dcobjs.strip_tris(s):
            P.append([v[0] for v in tri])
            U.append([[v[1][0] * w, v[1][1] * h] for v in tri])
            X.append(s.tex)
    return (np.array(P, np.float64).reshape(-1, 3, 3), np.array(U, np.float64).reshape(-1, 3, 2),
            np.array(X, np.int64))


def n64_objects(venue):
    """[(part, object name, origin (3,), scale, triangles)] of the venue: the track mesh by instance, the props by
    their placement, the sky (camera-anchored, in the Dreamcast SKYSKY's units) as one object."""
    out = []
    p = os.path.join(MESHES, venue + '_mesh.json')
    if os.path.exists(p):
        m = json.load(open(p))
        i = 0
        for inst in m['instances']:
            out.append(('mesh', inst['name'], np.array(inst['position']), 1.0, m['triangles'][i:i + inst['triangles']]))
            i += inst['triangles']
    p = os.path.join(MESHES, venue + '_props_mesh.json')
    if os.path.exists(p):
        m = json.load(open(p))
        i = 0
        for inst in m['instances']:
            out.append(('props', inst['name'], np.array(inst['position']), 1.0, m['triangles'][i:i + inst['triangles']]))
            i += inst['triangles']
    p = os.path.join(MESHES, venue + '_sky_mesh.json')
    if os.path.exists(p):
        m = json.load(open(p))
        for name in m.get('objects', []):
            out.append(('sky', name, np.zeros(3), 1.0, m['triangles']))
    return out


def texture_tables(venue):
    """{key: manifest row} over the venue's own, props and sky tables."""
    out = {}
    for part in ('', '_props', '_sky'):
        p = os.path.join(MESHES, '%s%s_textures.json' % (venue, part))
        if os.path.exists(p):
            for k, row in json.load(open(p)).items():
                out.setdefault(k, row)
    return out


def dc_object(objs, name):
    """The Dreamcast object for an N64 object name: the same name, else the one the 15-character OBHD name cuts it to."""
    if name in objs:
        return objs[name]
    for n in sorted(objs):
        if n and (name.startswith(n) or n.startswith(name)) and min(len(n), len(name)) >= 12:
            return objs[n]
    return None


def placements(worlds_blob):
    """{object name: [(3x3 rotation, position)]} from a Dreamcast <level>WORLDS file (tools/dc/dcworlds.py); world =
    local @ rotation + position."""
    import dcworlds
    out = {}
    if worlds_blob:
        for r in dcworlds.parse(worlds_blob)['objects']:
            out.setdefault(r['name'], []).append((np.array(r['rot'], np.float64).reshape(3, 3), np.array(r['pos'], np.float64)))
    return out


GRID_CELL = 64.0   # feet: the world surface's lookup grid (x, z)


class Surface:
    """Dreamcast triangles (positions, texel coordinates, TXHD index) with what the point-on-triangle test needs, and
    an x / z grid over their bounding boxes (world surfaces; an object's own triangles need no grid)."""

    def __init__(self, DP, DU, DX, grid=False, tolerance=PLANE_TOLERANCE):
        self.DP, self.DU, self.DX = DP, DU, DX
        self.tolerance = tolerance
        a, b, c = DP[:, 0], DP[:, 1], DP[:, 2]
        self.a, self.v0, self.v1 = a, b - a, c - a
        n = np.cross(self.v0, self.v1)
        nl = np.linalg.norm(n, axis=1)
        self.good = nl > 1e-6
        n[self.good] /= nl[self.good, None]
        self.n = n
        self.d00 = (self.v0 * self.v0).sum(1)
        self.d01 = (self.v0 * self.v1).sum(1)
        self.d11 = (self.v1 * self.v1).sum(1)
        self.den = self.d00 * self.d11 - self.d01 * self.d01
        self.good &= np.abs(self.den) > 1e-9
        self.cells = None
        if grid and len(DP):
            lo = np.floor(DP.min(1)[:, [0, 2]] / GRID_CELL).astype(int)
            hi = np.floor(DP.max(1)[:, [0, 2]] / GRID_CELL).astype(int)
            cells = collections.defaultdict(list)
            for i in range(len(DP)):
                for gx in range(lo[i, 0], hi[i, 0] + 1):
                    for gz in range(lo[i, 1], hi[i, 1] + 1):
                        cells[gx, gz].append(i)
            self.cells = {k: np.array(v, np.int64) for k, v in cells.items()}

    def locate(self, q):
        """The triangle q lies on (closest plane within PLANE_TOLERANCE, inside with INSIDE_TOLERANCE; ties: the first),
        or None."""
        if self.cells is None:
            idx = np.arange(len(self.DP))
        else:
            idx = self.cells.get((int(np.floor(q[0] / GRID_CELL)), int(np.floor(q[2] / GRID_CELL))))
            if idx is None:
                return None
        a, n = self.a[idx], self.n[idx]
        dist = np.abs(((q - a) * n).sum(1))
        v2 = q - a
        d20, d21 = (v2 * self.v0[idx]).sum(1), (v2 * self.v1[idx]).sum(1)
        with np.errstate(all='ignore'):
            bv = (self.d11[idx] * d20 - self.d01[idx] * d21) / self.den[idx]
            bw = (self.d00[idx] * d21 - self.d01[idx] * d20) / self.den[idx]
            inside = self.good[idx] & (dist < self.tolerance) & (bv >= -INSIDE_TOLERANCE) & \
                (bw >= -INSIDE_TOLERANCE) & (bv + bw <= 1 + INSIDE_TOLERANCE)
        if not inside.any():
            return None
        cand = np.where(inside)[0]
        return int(idx[cand[np.lexsort((idx[cand], dist[cand]))[0]]])

    def uv_at(self, j, p):
        """Dreamcast texel coordinates of points p (n, 3) through triangle j's plane."""
        V2 = p - self.a[j]
        e20, e21 = V2 @ self.v0[j], V2 @ self.v1[j]
        bb = (self.d11[j] * e20 - self.d01[j] * e21) / self.den[j]
        cc = (self.d00[j] * e21 - self.d01[j] * e20) / self.den[j]
        return (1 - bb - cc)[:, None] * self.DU[j, 0] + bb[:, None] * self.DU[j, 1] + cc[:, None] * self.DU[j, 2]


SKY_TOLERANCE = 0.02   # the sky on the unit sphere: an N64 direction's distance from a Dreamcast chord triangle's plane


def unit(P):
    """Positions (..., 3) as directions from the origin (the camera-anchored sky's centre)."""
    return P / np.maximum(np.linalg.norm(P, axis=-1, keepdims=True), 1e-9)


def world_surface(blob, objs, txhd, where):
    """Every placed Dreamcast object's triangles in world space (local @ rotation + position, at each placement)."""
    P, U, X = [], [], []
    for name in sorted(where):
        o = objs.get(name)
        if o is None or name == 'SKYSKY':
            continue
        DP, DU, DX = dc_triangles(blob, o, txhd)
        for M, pos in where[name]:
            P.append(DP @ M + pos); U.append(DU); X.append(DX)
    if not P:
        return None
    return Surface(np.concatenate(P), np.concatenate(U), np.concatenate(X), grid=True)


def votes_for(venue, blob, worlds_blob=None):
    """Per key: Counter{(TXHD index, linear map (8ths)) : area}, Counter{(that, offset): area}, area seen, area paired.
    With a WORLDS file the track and prop triangles are looked up in the whole placed Dreamcast level (names are not
    needed: some N64 instance names are another object's); without one, and for the sky, in the object of the same name."""
    import dcobjs
    txhd = dcobjs.textures(blob)
    where = placements(worlds_blob)
    objs = {}
    for o in dcobjs.objects(blob):
        if o['lods']:
            objs.setdefault(o['name'], o)
    world = world_surface(blob, objs, txhd, where)
    table = texture_tables(venue)
    linear = collections.defaultdict(collections.Counter)
    offsets = collections.defaultdict(collections.Counter)
    seen, paired = collections.Counter(), collections.Counter()
    unpaired_objects = collections.Counter()
    own = {}
    for part, name, origin, scale, tris in n64_objects(venue):
        if part != 'sky' and world is not None:
            surface, origin = world, np.zeros(3)
        else:
            o = dc_object(objs, name)
            if o is None:
                unpaired_objects[name] += sum(1 for t in tris if t['tex'] in table)
                continue
            if o['name'] not in own:
                DP, DU, DX = dc_triangles(blob, o, txhd)
                # the two skies are domes of slightly different shapes (radius, height): compared as directions
                own[o['name']] = Surface(unit(DP), DU, DX, tolerance=SKY_TOLERANCE) if part == 'sky' else Surface(DP, DU, DX)
            surface = own[o['name']]
        if not len(surface.DP):
            continue
        missed = 0
        for t in tris:
            k = t['tex']
            if k not in table:
                continue
            p = (np.array(t['p'], np.float64) - origin) * scale
            if part == 'sky':
                p = unit(p)
            area = 0.5 * float(np.linalg.norm(np.cross(p[1] - p[0], p[2] - p[0])))
            if area <= 0:
                continue
            if part == 'sky':
                area *= 1e6   # unit-sphere areas, on the scale of the rest (only the vote shares matter within a key)
            seen[k] += area
            j = surface.locate(p.mean(0))
            if j is None:
                missed += 1
                continue
            dc_uv = surface.uv_at(j, p)
            kw, kh = table[k]['w'], table[k]['h']
            n64_uv = np.array(t['uv'], np.float64) / 32 + N64_TEXEL_ORIGIN
            n64_uv -= np.floor(n64_uv.min(0) / [kw, kh]) * [kw, kh]   # the tile period the triangle starts in
            M = np.hstack([n64_uv, np.ones((3, 1))])
            if abs(np.linalg.det(M)) < 1e-3:
                continue
            X = np.linalg.solve(M, dc_uv)
            A, off = X[:2].T, X[2]
            if not np.isfinite(A).all():
                continue
            ti = int(surface.DX[j])
            tw, th = txhd[ti]['w'], txhd[ti]['h']
            lin = (ti,) + tuple(int(v) for v in np.round(A * 8).ravel())
            off_q = (int(np.round(off[0])) % tw, int(np.round(off[1])) % th)
            paired[k] += area
            linear[k][lin] += area
            offsets[k][lin + off_q] += area
        if missed == len(tris) and tris:
            unpaired_objects[name] += missed
    return txhd, linear, offsets, seen, paired, unpaired_objects


def best(counter):
    """The heaviest entry, ties broken by the smallest key (deterministic)."""
    return sorted(counter.items(), key=lambda kv: (-round(kv[1], 6), kv[0]))[0]


def match_venue(venue, blob, sid_of, n64_size, worlds_blob=None):
    """{key: candidate or None} for every key of the venue's tables. sid_of(TXHD index) -> source id or None;
    n64_size(key) -> (w, h) of the key's image; worlds_blob, the level's WORLDS file (placements), else the objects are
    compared in their own coordinates at the N64 instance origin."""
    txhd, linear, offsets, seen, paired, unpaired_objects = votes_for(venue, blob, worlds_blob)
    out = {}
    for k in sorted(texture_tables(venue)):
        if not linear.get(k):
            out[k] = None
            continue
        lin, area = best(linear[k])
        offs = collections.Counter({key[len(lin):]: v for key, v in offsets[k].items() if key[:len(lin)] == lin})
        off, off_area = best(offs)
        ti = lin[0]
        sid = sid_of(ti)
        if sid is None:
            out[k] = None
            continue
        A = np.array(lin[1:], np.float64).reshape(2, 2) / 8
        w, h = n64_size(k)
        sx, sy = float(np.hypot(A[0, 0], A[1, 0])), float(np.hypot(A[0, 1], A[1, 1]))
        if sx <= 0 or sy <= 0:
            out[k] = None
            continue
        ranked = [o for o, _ in sorted(offs.items(), key=lambda kv: (-round(kv[1], 6), kv[0]))]
        out[k] = dict(source=sid, kind='geometry', offsets_voted=[list(o) for o in ranked[:8]], affine=A.tolist(), offset=[float(off[0]), float(off[1])],
                      dc_size=[txhd[ti]['w'], txhd[ti]['h']], name=txhd[ti]['name'],
                      cw=max(1, int(round(w * sx))), ch=max(1, int(round(h * sy))), sx=round(sx, 4), sy=round(sy, 4),
                      orient='affine', x=int(off[0]), y=int(off[1]),
                      support=round(area / seen[k], 4), offset_support=round(off_area / area, 4),
                      paired=round(paired[k] / seen[k], 4))
    return out, unpaired_objects


def refine(c, key_rgba, source_rgba, offset_votes):
    """Settle the offset with the image: among the offsets the triangles voted for (heaviest first, at most 8) and the
    offset where the N64 image fits the Dreamcast texture best (luminance correlation over the whole texture, under the
    voted map), keep the one whose replacement correlates best with the N64 image; ties keep the vote order.
    An offset no triangle voted for must correlate IMAGE_OFFSET_MARGIN better, and at least IMAGE_OFFSET_MIN_CC. Sets 'offset', 'lum_cc' (None for a
    flat image) and 'mae'. A tile that repeats one part of a larger Dreamcast
    texture (a road strip of half its length) votes for each part it covers; the image picks the one it shows."""
    import matcher
    h, w = key_rgba.shape[:2]
    mask = key_rgba[..., 3] > 127
    if mask.sum() < 8:
        mask = np.ones_like(mask)
    k_lum = matcher.luminance(key_rgba[..., :3])

    def score(off):
        img = extract(source_rgba, dict(c, offset=list(off)), (w, h))
        small = cv2.resize(np.ascontiguousarray(img[..., :3]), (w, h), interpolation=cv2.INTER_AREA)
        a, b = k_lum[mask], matcher.luminance(small)[mask]
        cc = float(np.corrcoef(a, b)[0, 1]) if a.std() > 0.5 and b.std() > 0.5 else None
        return cc, matcher.masked_error(key_rgba[..., :3], small, mask)

    voted = [(tuple(o),) + score(tuple(o)) for o in offset_votes[:8]]
    rank = lambda r: -(round(r[1], 3) if r[1] is not None else -2)
    o, cc, mae = sorted(voted, key=rank)[0]          # stable: equal scores keep the vote order
    best_image = image_offset(c, k_lum, mask, source_rgba)
    if best_image is not None and best_image not in [v[0] for v in voted]:
        icc, imae = score(best_image)
        # an offset no triangle voted for only when the picture fits clearly better (a mis-rounded tile origin)
        if icc is not None and icc >= IMAGE_OFFSET_MIN_CC and (cc is None or icc >= cc + IMAGE_OFFSET_MARGIN):
            o, cc, mae = best_image, icc, imae
    c['offset'] = [float(o[0]), float(o[1])]
    c['x'], c['y'] = int(o[0]), int(o[1])
    c['lum_cc'] = round(cc, 4) if cc is not None else None
    c['mae'] = round(mae, 2)
    c['cc'] = c['lum_cc'] if c['lum_cc'] is not None else 0.0
    return c


def image_offset(c, k_lum, mask, source_rgba):
    """The offset (Dreamcast texels) at which the N64 image correlates best with the Dreamcast texture seen through the
    candidate's linear map, or None when the map is not axis-aligned."""
    A = np.array(c['affine'], np.float64)
    dw, dh = c['dc_size']
    h, w = k_lum.shape
    if abs(A[0, 1]) < 1e-6 and abs(A[1, 0]) < 1e-6:
        pw, ph = dw / abs(A[0, 0]), dh / abs(A[1, 1])
    elif abs(A[0, 0]) < 1e-6 and abs(A[1, 1]) < 1e-6:
        pw, ph = dh / abs(A[1, 0]), dw / abs(A[0, 1])
    else:
        return None
    if pw != int(pw) or ph != int(ph) or pw < 1 or ph < 1:
        return None
    pw, ph = int(pw), int(ph)
    # the Dreamcast texture in N64 texel space over one period, offset 0, then wrapped by the key's size
    canvas = extract(source_rgba, dict(c, offset=[0.0, 0.0], cw=max(1, int(round(pw * c['sx']))),
                                       ch=max(1, int(round(ph * c['sy'])))), (pw, ph))
    import matcher
    lum = matcher.luminance(cv2.resize(np.ascontiguousarray(canvas[..., :3]), (pw, ph), interpolation=cv2.INTER_AREA))
    reps = (-(-(ph + h - 1) // ph), -(-(pw + w - 1) // pw))
    big = np.ascontiguousarray(np.tile(lum, reps)[:ph + h - 1, :pw + w - 1])
    if k_lum[mask].std() < 0.5:
        return None
    tm_mask = mask.astype(np.float32) if not mask.all() else None
    cc_map = cv2.matchTemplate(big, np.ascontiguousarray(k_lum), cv2.TM_CCOEFF_NORMED, mask=tm_mask)
    cc_map[~np.isfinite(cc_map)] = -1
    _, _, _, (x, y) = cv2.minMaxLoc(cc_map)
    off = A @ np.array([x, y], np.float64)
    return (int(round(off[0])) % dw, int(round(off[1])) % dh)


def colour_transfer(c, key_rgba, source_rgba):
    """Per-channel mean of the replacement moved to the N64 image's (over its opaque texels), the Dreamcast contrast
    kept: the Dreamcast detail in the N64 colours (a brown Dreamcast road where the N64 one is grey). Sets
    'colour_gain' (1) and 'colour_shift'."""
    h, w = key_rgba.shape[:2]
    img = extract(source_rgba, c, (w, h))
    small = cv2.resize(np.ascontiguousarray(img[..., :3]), (w, h), interpolation=cv2.INTER_AREA).astype(np.float64)
    mask = key_rgba[..., 3] > 127
    if mask.sum() < 8:
        mask = np.ones_like(mask)
    k = key_rgba[..., :3].astype(np.float64)
    gain, shift = [], []
    for ch in range(3):
        a, b = small[..., ch][mask], k[..., ch][mask]
        g = 1.0
        gain.append(round(g, 4))
        shift.append(round(float(b.mean() - g * a.mean()), 2))
    c['colour_gain'], c['colour_shift'] = gain, shift
    return c


def extract(source_rgba, c, key_size):
    """The replacement image: the Dreamcast texture resampled through the candidate's map over the N64 tile
    (key_size = (w, h) of the key's image), at cw x ch, wrapping at the Dreamcast texture's edges."""
    w, h = key_size
    A = np.array(c['affine'], np.float64)
    off = np.array(c['offset'], np.float64)
    ys, xs = np.mgrid[0:c['ch'], 0:c['cw']].astype(np.float64)
    u = (xs + 0.5) * w / c['cw']          # N64 texel coordinates of each output texel's centre
    v = (ys + 0.5) * h / c['ch']
    map_x = (A[0, 0] * u + A[0, 1] * v + off[0] - 0.5).astype(np.float32)
    map_y = (A[1, 0] * u + A[1, 1] * v + off[1] - 0.5).astype(np.float32)
    integral = np.allclose(A, np.round(A)) and np.allclose(off, np.round(off))
    out = cv2.remap(np.ascontiguousarray(source_rgba), map_x, map_y,
                    cv2.INTER_NEAREST if integral else cv2.INTER_LINEAR, borderMode=cv2.BORDER_WRAP)
    if 'colour_gain' in c:
        out = out.copy()
        out[..., :3] = np.clip(out[..., :3].astype(np.float32) * np.array(c['colour_gain'], np.float32)
                               + np.array(c['colour_shift'], np.float32), 0, 255).round().astype(np.uint8)
    return out


def dc_txhd_files(blob, rows):
    """TXHD index -> file name in WORK/sources/dc/<set> (sources.py writes the decodable textures in TXHD order;
    the index rows are walked alongside the TXHD list, matching names and sizes)."""
    import dcobjs
    out, r = {}, 0
    for i, t in enumerate(dcobjs.textures(blob)):
        if r < len(rows) and rows[r]['name'] == t['name'] and (rows[r]['w'], rows[r]['h']) == (t['w'], t['h']):
            out[i] = rows[r]['file']
            r += 1
    return out
