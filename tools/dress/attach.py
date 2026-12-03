"""tools/dress/attach.py -- keep the dressing on the scenery: distances from points to the track's triangles, clipping tubes to the
parts that run along a surface, and the placement check (every anchor point within ATTACH_TOLERANCE of the scenery, nothing over
the road)."""
import numpy as np

ATTACH_TOLERANCE = 0.5   # feet (0.15 m)


def point_triangle_distance(p, tris):
    """distance from point p (3,) to each triangle (n, 3, 3) (Ericson, Real-Time Collision Detection 5.1.5), vectorised"""
    a, b, c = tris[:, 0], tris[:, 1], tris[:, 2]
    ab, ac, ap = b - a, c - a, p - a
    d1, d2 = (ab * ap).sum(1), (ac * ap).sum(1)
    bp = p - b
    d3, d4 = (ab * bp).sum(1), (ac * bp).sum(1)
    cp = p - c
    d5, d6 = (ab * cp).sum(1), (ac * cp).sum(1)
    va = d3 * d6 - d5 * d4
    vb = d5 * d2 - d1 * d6
    vc = d1 * d4 - d3 * d2
    denom = va + vb + vc
    denom = np.where(np.abs(denom) < 1e-12, 1e-12, denom)
    v = vb / denom
    w = vc / denom
    q = a + ab * v[:, None] + ac * w[:, None]   # inside the face
    # regions (vertex / edge) override
    def sel(mask, val):
        nonlocal q
        q = np.where(mask[:, None], val, q)
    with np.errstate(divide='ignore', invalid='ignore'):
        t_ab = np.clip(d1 / (d1 - d3), 0, 1)
        t_ac = np.clip(d2 / (d2 - d6), 0, 1)
        t_bc = np.clip((d4 - d3) / ((d4 - d3) + (d5 - d6)), 0, 1)
    sel((vc <= 0) & (d1 >= 0) & (d3 <= 0), a + ab * np.nan_to_num(t_ab)[:, None])
    sel((vb <= 0) & (d2 >= 0) & (d6 <= 0), a + ac * np.nan_to_num(t_ac)[:, None])
    sel((va <= 0) & ((d4 - d3) >= 0) & ((d5 - d6) >= 0), b + (c - b) * np.nan_to_num(t_bc)[:, None])
    sel((d1 <= 0) & (d2 <= 0), a)
    sel((d3 >= 0) & (d4 <= d3), b)
    sel((d6 >= 0) & (d5 <= d6), c)
    return np.linalg.norm(p - q, axis=1)


class Scenery:
    def __init__(self, tris, cams, road_width):
        self.tris = tris
        self.lo = tris.min(1)
        self.hi = tris.max(1)
        n = np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0])
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
        cen = tris.mean(1)
        dpath = np.sqrt(((cen[:, None, [0, 2]] - cams[None, :, [0, 2]]) ** 2).sum(2)).min(1)
        self.road = tris[(np.abs(n[:, 1]) > 0.8) & (dpath < road_width / 2)]   # the street's surface along the path

    def distance(self, p, reach=3.0):
        m = np.all((self.lo - reach <= p) & (p <= self.hi + reach), axis=1)
        if not m.any():
            return np.inf
        return float(point_triangle_distance(np.asarray(p, float), self.tris[m]).min())

    def over_road(self, p, clearance=16.0):
        """p above the street's surface (within clearance of it) inside its footprint"""
        r = self.road
        if not len(r):
            return False
        x, z = p[0], p[2]
        a, b, c = r[:, 0], r[:, 1], r[:, 2]
        def side(u, v):
            return (v[:, 0] - u[:, 0]) * (z - u[:, 2]) - (v[:, 2] - u[:, 2]) * (x - u[:, 0])
        s1, s2, s3 = side(a, b), side(b, c), side(c, a)
        inside = ((s1 >= 0) & (s2 >= 0) & (s3 >= 0)) | ((s1 <= 0) & (s2 <= 0) & (s3 <= 0))
        if not inside.any():
            return False
        y = r[inside][:, :, 1].mean(1)
        return bool(np.any((p[1] > y - 1) & (p[1] < y + clearance)))


def clip_tube(scn, pts, step=2.0, tol=ATTACH_TOLERANCE, out=0.0):
    """the runs of polyline pts whose every sample (every `step` feet) is within tol (+ out, the tube's offset) of the scenery"""
    runs, cur = [], []
    for p0, p1 in zip(pts[:-1], pts[1:]):
        p0, p1 = np.asarray(p0, float), np.asarray(p1, float)
        n = max(1, int(np.linalg.norm(p1 - p0) / step))
        for k in range(n + (1 if p1 is pts[-1] else 0)):
            q = p0 + (p1 - p0) * k / n
            if scn.distance(q) <= tol + out and not scn.over_road(q):
                cur.append(q)
            else:
                if len(cur) > 1:
                    runs.append(cur)
                cur = []
    if len(cur) > 1:
        runs.append(cur)
    return [[r[0], r[-1]] if is_straight(r) else r for r in runs if np.linalg.norm(r[-1] - r[0]) >= 4.0]


def is_straight(r):
    a, b = r[0], r[-1]
    d = b - a
    L = np.linalg.norm(d)
    if L < 1e-6:
        return True
    return max(np.linalg.norm(np.cross(d / L, p - a)) for p in r) < 0.05


MAX_TUBE_RUN = 24.0   # feet: a tube longer than a storefront's width must belong to a sign (tagged 'sign')


def check(scn, neon, signs):
    """every tube's points (and samples between them) and every sign's mounting points within tolerance of the scenery, none over the
    road; returns the list of violations"""
    bad = []
    for i, t in enumerate(neon):
        pts = [np.asarray(p, float) for p in t['points']]
        out = t.get('offset', 0.0)
        if not t.get('sign'):
            bad.append(f'neon {i} ({t.get("why")}): a tube that is not part of a sign')
        span = max(np.linalg.norm(a - b) for a in pts for b in pts)
        if span > MAX_TUBE_RUN:
            bad.append(f'neon {i} ({t.get("why")}): spans {span:.1f} ft, wider than a storefront ({MAX_TUBE_RUN} ft)')
        for p0, p1 in zip(pts[:-1], pts[1:]):
            n = max(1, int(np.linalg.norm(p1 - p0) / 2.0))
            for k in range(n + 1):
                q = p0 + (p1 - p0) * k / n
                d = scn.distance(q)
                if d > ATTACH_TOLERANCE + out:
                    bad.append(f'neon {i}: point {np.round(q, 1).tolist()} is {d:.2f} ft from the scenery')
                    break
                if scn.over_road(q):
                    bad.append(f'neon {i}: point {np.round(q, 1).tolist()} is over the road')
                    break
    for i, s in enumerate(signs):
        for q in s.get('mount', []):
            q = np.asarray(q, float)
            d = scn.distance(q)
            if d > ATTACH_TOLERANCE + s.get('offset', 0.0):
                bad.append(f'sign {i} ({s.get("art")}): mount {np.round(q, 1).tolist()} is {d:.2f} ft from the scenery')
            if scn.over_road(q):
                bad.append(f'sign {i} ({s.get("art")}): mount {np.round(q, 1).tolist()} is over the road')
    return bad


def ray_hits(orig, d, tris):
    """Möller-Trumbore: distance along unit d from orig to each triangle (inf where missed)"""
    e1, e2 = tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0]
    p = np.cross(d, e2)
    det = (e1 * p).sum(1)
    ok = np.abs(det) > 1e-9
    inv = np.where(ok, 1.0 / np.where(ok, det, 1), 0)
    s = orig - tris[:, 0]
    u = (s * p).sum(1) * inv
    q = np.cross(s, e1)
    v = (q * d).sum(1) * inv
    t = (e2 * q).sum(1) * inv
    hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > 0)
    return np.where(hit, t, np.inf)


def onto_facade(scn, q, normal, out, reach=3.0):
    """q moved onto the facade: a ray from reach in front of q back along -normal; the hit plus out along the normal, or None"""
    n = np.asarray(normal, float)
    o = np.asarray(q, float) + n * reach
    m = np.all((scn.lo - 2 * reach <= o) & (o <= scn.hi + 2 * reach), axis=1)
    if not m.any():
        return None
    t = ray_hits(o, -n, scn.tris[m])
    k = int(np.argmin(t))
    if not np.isfinite(t[k]) or t[k] > 2 * reach:
        return None
    return o - n * t[k] + n * out


def facade_tube(scn, pts, normal, out, step=2.0):
    """a tube along polyline pts laid onto the facade (every `step` feet), cut where there is no facade or where it would jump
    (a recess or a corner: the surface more than 1 ft from the last sample's depth); runs as point lists"""
    runs, cur, last = [], [], None
    for p0, p1 in zip(pts[:-1], pts[1:]):
        p0, p1 = np.asarray(p0, float), np.asarray(p1, float)
        n = max(1, int(np.linalg.norm(p1 - p0) / step))
        for k in range(n + 1):
            q = onto_facade(scn, p0 + (p1 - p0) * k / n, normal, out)
            jump = q is not None and last is not None and abs(np.dot(q - last, normal)) > 1.0
            if q is None or jump or scn.over_road(q):
                if len(cur) > 1:
                    runs.append(cur)
                cur = [q] if q is not None and not scn.over_road(q) else []
            else:
                cur.append(q)
            last = q
    if len(cur) > 1:
        runs.append(cur)
    out_runs = []
    for r in runs:
        if np.linalg.norm(r[-1] - r[0]) < 4.0:
            continue
        # keep the corners only: drop samples on the straight line between their neighbours
        keep = [r[0]]
        for i in range(1, len(r) - 1):
            a, b = keep[-1], r[i + 1]
            d = b - a
            L = np.linalg.norm(d)
            if L > 1e-6 and np.linalg.norm(np.cross(d / L, r[i] - a)) > 0.05:
                keep.append(r[i])
        keep.append(r[-1])
        out_runs.append(keep)
    return out_runs
