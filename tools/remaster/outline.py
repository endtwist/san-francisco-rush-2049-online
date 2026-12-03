#!/usr/bin/env python3
"""Glyph outlines: closed contours of straight lines and cubic Bezier curves, traced from a coverage image and redrawn clean.

A contour is a list of segments; a segment is ('L', end) or ('C', control1, control2, end), its start the end of the segment
before it (the last segment's end is the first one's start). Points are (x, y) float tuples in the caller's units, y down.

trace(coverage, scale)   the 0.5 level of the coverage as contours, in units of `scale` texels: potrace (the potracer package,
                         a pure-Python port of it) on the coverage upsampled once more, which gives the topology (outer contours
                         and holes) and a smooth path through the pixel steps
redraw(contour)          the traced path redrawn the way a type designer draws it: its straight runs as lines (a least-squares
                         fit of their middle, made exactly vertical or horizontal within AXIS), a short stretch between two
                         lines that turn by CORNER_TURN or more as the sharp corner where the lines meet (the 0.5 level of a soft
                         image rounds every corner), and everything else as cubic curves that leave and join the lines along
                         them (G1), cut at their horizontal and vertical extremes with the tangent flat there, each piece
                         split again until it is within CURVE_TOLERANCE of the trace
clean(contours)          redraw() of every contour, outer contours clockwise on screen and holes the other way
refine(contours, shape)  the font's measures applied (FontShape): horizontal edges near an alignment height put on it, stems and
                         bars near the font's median width given that width
flatten(contour, step)   the contour as a polygon (curves cut into pieces at most `step` units long)
coverage(contours, ...)  nonzero-winding coverage of the contours on a pixel grid (supersampled), for review sheets and tests
"""
import math

import numpy as np

UPSAMPLE = 2            # the coverage is resampled by this (bicubic) before its 0.5 contour is traced: finer pixel edges
TURDSIZE = 4            # potrace: specks of at most this many (upsampled) pixels are dropped
OPTTOLERANCE = 0.2      # potrace: curve joining tolerance (pixels)

STEP = 0.02             # units: the traced path is read as points this far apart
RDP_TOLERANCE = 0.06    # units: the polygon whose long sides are the straight-run candidates (Ramer-Douglas-Peucker)
MIN_LINE = 0.62         # units: a shorter vertical or horizontal run is not a line (it is part of a corner or a curve)
SHORT_LINE = 1.5        # units: a shorter run is a line only where it meets a corner (else it is the flat of a curve)
MIN_SLANTED = 1.2       # units: a shorter slanted run is not a line (a curve's chords are slanted and short)
LINE_TOLERANCE = 0.07   # units: a run whose middle stays this close to its least-squares line is that line ...
MAX_SAG = 0.025         # units: ... when a parabola through it sags less than this over the run (a bowl sags more)
TRIM = 0.18             # units: the ends of a run left out of its line fit (they are in the corners' rounding)
COLLINEAR = math.radians(6)     # neighbouring lines that turn by less than this are one line
AXIS = math.radians(10)  # a line this close to vertical or horizontal is made exactly so
CORNER_GAP = 0.6        # units: a short run's neighbourhood looked at for a corner (straight_runs)
CORNER_TURN = math.radians(25)  # two lines that turn by at least this, with the trace between them
CORNER_ROUND = 0.3      # units: within this of their corner (corner_fits), meet at a sharp corner
CURVE_TOLERANCE = 0.06  # units: a curve stays this close to the trace
EXTREME_MIN = 0.3       # units: a curve piece is cut at an extreme only this far from its ends
ZONE = 0.22             # units: a horizontal edge this close to an alignment height is put on it
STEM_TOLERANCE = 0.22   # a stem (bar) within this fraction of the font's stem (bar) width is given that width
MIN_EDGE = 0.6          # units: shorter vertical / horizontal lines are not stem or bar edges


# ------------------------------------------------------------------ tracing

def trace(cov, scale):
    """Contours of the 0.5 level of coverage `cov` (h, w, 0..1; texel (i, j) covers [j, j+1) x [i, i+1)), in units of
    `scale` texels, as potrace draws them."""
    import cv2
    import potrace
    h, w = cov.shape
    pad = 2
    a = np.pad(cov.astype(np.float32), pad)
    big = cv2.resize(a, ((w + 2 * pad) * UPSAMPLE, (h + 2 * pad) * UPSAMPLE), interpolation=cv2.INTER_CUBIC)
    ink = big >= 0.5
    if not ink.any():
        return []
    # potracer traces the False texels of a boolean array (it inverts it); alphamax 1.0: smooth everywhere, redraw() finds
    # the corners
    path = potrace.Bitmap(~ink).trace(turdsize=TURDSIZE, alphamax=1.0, opticurve=True, opttolerance=OPTTOLERANCE)
    k = 1.0 / (UPSAMPLE * scale)
    off = -pad / scale

    def pt(p):
        return (p.x * k + off, p.y * k + off)
    contours = []
    for curve in path:
        segs = []
        for s in curve:
            if s.is_corner:
                segs.append(('L', pt(s.c)))
                segs.append(('L', pt(s.end_point)))
            else:
                segs.append(('C', pt(s.c1), pt(s.c2), pt(s.end_point)))
        if len(segs) >= 2:
            contours.append(segs)
    return contours


# ------------------------------------------------------------------ geometry helpers

def sub(a, b):
    return (a[0] - b[0], a[1] - b[1])


def add(a, b):
    return (a[0] + b[0], a[1] + b[1])


def length(v):
    return math.hypot(v[0], v[1])


def cross(a, b):
    return a[0] * b[1] - a[1] * b[0]


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1]


def unit(v):
    n = length(v)
    return (v[0] / n, v[1] / n) if n > 1e-12 else (0.0, 0.0)


def start_of(c, i):
    return c[i - 1][-1]


def turn(d0, d1):
    """The angle (radians, 0..pi) between directions d0 and d1."""
    n0, n1 = length(d0), length(d1)
    if n0 == 0 or n1 == 0:
        return 0.0
    return math.acos(max(-1.0, min(1.0, dot(d0, d1) / (n0 * n1))))


def intersect(p, d, q, e):
    """The point where line p + t d meets line q + u e, or None when they are parallel. A vertical or horizontal line's
    coordinate is kept exactly."""
    den = cross(d, e)
    if abs(den) < 1e-12:
        return None
    t = cross(sub(q, p), e) / den
    x, y = add(p, (d[0] * t, d[1] * t))
    for (px, py), (dx, dy) in ((p, d), (q, e)):
        if dx == 0:
            x = px
        if dy == 0:
            y = py
    return (x, y)


def cubic_points(p0, c1, c2, p1, n):
    t = np.linspace(0, 1, n + 1)[:, None]
    p0, c1, c2, p1 = (np.array(q, float) for q in (p0, c1, c2, p1))
    return (1 - t) ** 3 * p0 + 3 * (1 - t) ** 2 * t * c1 + 3 * (1 - t) * t ** 2 * c2 + t ** 3 * p1


def seg_length(c, i):
    s, p0 = c[i], start_of(c, i)
    if s[0] == 'L':
        return length(sub(s[1], p0))
    pts = cubic_points(p0, s[1], s[2], s[3], 16)
    return float(np.sum(np.hypot(*np.diff(pts, axis=0).T)))


def flatten(c, step=0.05):
    """The contour as a closed polygon (n, 2), its first point the start of segment 0 (not repeated at the end)."""
    out = []
    for i, s in enumerate(c):
        p0 = start_of(c, i)
        if s[0] == 'L':
            out.append(p0)
        else:
            n = max(2, int(math.ceil(seg_length(c, i) / step)))
            out.extend(map(tuple, cubic_points(p0, s[1], s[2], s[3], n)[:-1]))
    return np.array(out, float)


def resample(poly, step):
    """A closed polygon as points `step` apart along it."""
    closed = np.vstack([poly, poly[:1]])
    seg = np.hypot(*np.diff(closed, axis=0).T)
    s = np.concatenate([[0], np.cumsum(seg)])
    total = s[-1]
    n = max(8, int(round(total / step)))
    t = np.arange(n) * total / n
    return np.stack([np.interp(t, s, closed[:, 0]), np.interp(t, s, closed[:, 1])], 1)


def signed_area(c):
    pts = flatten(c, 0.1)
    x, y = pts[:, 0], pts[:, 1]
    return 0.5 * float(np.sum(x * np.roll(y, -1) - np.roll(x, -1) * y))


def move_point(c, i, new):
    """Move the end of segment i (the start of segment i + 1) to `new`; the curve controls beside it move with it."""
    n = len(c)
    i %= n
    old = c[i][-1]
    d = sub(new, old)
    s = c[i]
    c[i] = ('L', new) if s[0] == 'L' else ('C', s[1], add(s[2], d), new)
    j = (i + 1) % n
    s = c[j]
    if s[0] == 'C':
        c[j] = ('C', add(s[1], d), s[2], s[3])


def drop_empty(c):
    """c without zero-length lines."""
    out = list(c)
    i = 0
    while len(out) > 2 and i < len(out):
        if out[i][0] == 'L' and length(sub(out[i][1], start_of(out, i))) < 1e-6:
            del out[i]
        else:
            i += 1
    return out


def reverse(c):
    """The contour run the other way: its segment k is segment n-1-k backwards (it ends where that one starts)."""
    out = []
    for i in reversed(range(len(c))):
        s, p0 = c[i], start_of(c, i)
        out.append(('L', p0) if s[0] == 'L' else ('C', s[2], s[1], p0))
    return out


def inside(contours, p):
    """Nonzero winding of point p."""
    w = 0
    for c in contours:
        poly = flatten(c, 0.1)
        x0, y0 = poly[:, 0], poly[:, 1]
        x1, y1 = np.roll(x0, -1), np.roll(y0, -1)
        up = (y0 <= p[1]) & (y1 > p[1])
        down = (y0 > p[1]) & (y1 <= p[1])
        side = (x1 - x0) * (p[1] - y0) - (p[0] - x0) * (y1 - y0)
        w += int(np.sum(up & (side > 0))) - int(np.sum(down & (side < 0)))
    return w != 0


def orient(contours):
    """Outer contours clockwise on screen (y down: positive signed area), holes the other way, by nesting depth."""
    out = []
    for c in contours:
        poly = flatten(c, 0.05)
        area = signed_area(c)
        p0, p1 = poly[0], poly[1]
        d = p1 - p0
        nrm = np.array([-d[1], d[0]]) / (np.hypot(*d) or 1)
        # a point just inside this contour, beside its first edge (the inside is to the left of the path when area < 0
        # on screen coordinates, to the right when > 0)
        probe = (p0 + p1) / 2 - nrm * 1e-3 * (1 if area > 0 else -1)
        depth = sum(1 for o in contours if o is not c and inside([o], tuple(probe)))
        want_positive = depth % 2 == 0
        out.append(c if (area > 0) == want_positive else reverse(c))
    return out


# ------------------------------------------------------------------ redrawing a traced contour

def rdp_closed(pts, tol):
    """Indices of the vertices of a Ramer-Douglas-Peucker simplification of a closed polyline (sorted)."""
    n = len(pts)
    # start from the two points farthest apart
    a = 0
    b = int(np.argmax(np.hypot(*(pts - pts[0]).T)))
    a = int(np.argmax(np.hypot(*(pts - pts[b]).T)))
    keep = {a, b}

    def rec(i, j):   # i -> j going forward (cyclic)
        idx = np.arange(i, i + ((j - i) % n) + 1) % n
        if len(idx) < 3:
            return
        p, q = pts[i], pts[j]
        d = q - p
        nd = np.hypot(*d)
        rel = pts[idx] - p
        dist = (np.abs(rel[:, 0] * d[1] - rel[:, 1] * d[0]) / nd) if nd > 1e-12 else np.hypot(*rel.T)
        k = int(np.argmax(dist))
        if dist[k] > tol:
            m = int(idx[k])
            keep.add(m)
            rec(i, m)
            rec(m, j)
    rec(a, b)
    rec(b, a)
    return sorted(keep)


def arc_index(n, i, j):
    """Indices i .. j going forward around a closed polyline of n points."""
    return np.arange(i, i + ((j - i) % n) + 1) % n


def fit_line(pts):
    """Least-squares line through pts: (centre, unit direction), its largest distance from them."""
    c = pts.mean(axis=0)
    u, s, vt = np.linalg.svd(pts - c)
    d = vt[0]
    off = np.abs((pts - c) @ np.array([-d[1], d[0]]))
    return c, d, float(off.max())


def is_straight(pts):
    """Whether a run of trace points (STEP apart) is a straight line: its middle within LINE_TOLERANCE of a line, long
    enough (MIN_LINE when within AXIS of vertical or horizontal, MIN_SLANTED otherwise) and not bending (the flat-looking
    top of a round bowl is not a line)."""
    n = len(pts)
    if n * STEP < MIN_LINE:
        return False
    trim = min(int(TRIM / STEP), n // 4)
    mid = pts[trim:n - trim]
    c, d, err = fit_line(mid)
    if err > LINE_TOLERANCE:
        return False
    ang = math.atan2(abs(d[1]), abs(d[0]))
    if not (ang <= AXIS or ang >= math.pi / 2 - AXIS) and n * STEP < MIN_SLANTED:
        return False
    rel = mid - c
    x, y = rel @ d, rel @ np.array([-d[1], d[0]])
    a = np.polyfit(x, y, 2)[0]
    return abs(a) * (len(mid) * STEP) ** 2 / 4 <= MAX_SAG


def straight_runs(pts):
    """[(i, j)] index spans of the straight runs of a closed polyline of points STEP apart, in order around it: from each
    vertex of its Ramer-Douglas-Peucker polygon (starting at the sharpest), the longest span of sides that is_straight()."""
    n = len(pts)
    verts = rdp_closed(pts, RDP_TOLERANCE)
    m = len(verts)
    if m < 3:
        return []

    def bend_at(k):
        a, b, c = pts[verts[k - 1]], pts[verts[k]], pts[verts[(k + 1) % m]]
        return turn(tuple(b - a), tuple(c - b))
    first = max(range(m), key=bend_at)
    verts = verts[first:] + verts[:first]
    runs, k = [], 0
    while k < m:
        best = None
        for j in range(k + 1, m + 1):
            span = arc_index(n, verts[k], verts[j % m])
            if is_straight(pts[span]):
                best = j
            elif best is not None and (j - best) >= 2:
                break
        if best is None:
            k += 1
            continue
        runs.append((verts[k], verts[best % m]))
        k = best
    # neighbouring runs along one line are one run
    merged = True
    while merged and len(runs) >= 2:
        merged = False
        for k in range(len(runs)):
            (i0, j0), (i1, j1) = runs[k], runs[(k + 1) % len(runs)]
            if j0 != i1 or (i0, j0) == (i1, j1):
                continue
            d0, d1 = pts[j0] - pts[i0], pts[j1] - pts[i1]
            if turn(tuple(d0), tuple(d1)) < COLLINEAR * 2 and is_straight(pts[arc_index(n, i0, j1)]):
                runs[k] = (i0, j1)
                del runs[(k + 1) % len(runs)]
                merged = True
                break
    # a short run between two smooth bends is the flattest part of a curve, not a line; one that runs on from a long
    # neighbouring run at a slight angle is the start of a corner's rounding
    reach = int(CORNER_GAP / STEP)
    kept = []
    for k, (i, j) in enumerate(runs):
        span = arc_index(n, i, j)
        if len(span) * STEP < SHORT_LINE:
            d = pts[j] - pts[i]
            before = pts[i] - pts[(i - reach) % n]
            after = pts[(j + reach) % n] - pts[j]
            if turn(tuple(before), tuple(d)) < CORNER_TURN and turn(tuple(d), tuple(after)) < CORNER_TURN:
                continue
            tail = False
            for (a, b) in (runs[k - 1], runs[(k + 1) % len(runs)]):
                if (a, b) != (i, j) and (b == i or a == j) and len(arc_index(n, a, b)) > len(span) \
                        and turn(tuple(pts[b] - pts[a]), tuple(d)) < CORNER_TURN:
                    tail = True
            if tail:
                continue
        kept.append((i, j))
    return sorted(kept, key=lambda r: r[0])


class Line:
    """A straight run's line: a point on it and its direction along the contour (exactly vertical or horizontal when it is
    within AXIS of that)."""

    def __init__(self, pts):
        n = len(pts)
        trim = min(int(TRIM / STEP), n // 4)
        mid = pts[trim:n - trim] if n - 2 * trim >= 2 else pts
        c, d, _ = fit_line(mid)
        if np.dot(d, pts[-1] - pts[0]) < 0:
            d = -d
        ang = math.atan2(abs(d[1]), abs(d[0]))
        if ang <= AXIS:
            d = np.array([math.copysign(1.0, d[0]), 0.0])
            c = np.array([c[0], float(np.mean(mid[:, 1]))])
        elif ang >= math.pi / 2 - AXIS:
            d = np.array([0.0, math.copysign(1.0, d[1])])
            c = np.array([float(np.mean(mid[:, 0])), c[1]])
        self.c, self.d = c, d
        self.first, self.last = self.project(pts[0]), self.project(pts[-1])

    def project(self, p):
        return self.c + self.d * float(np.dot(p - self.c, self.d))


def fit_cubic(pts, t0, t1):
    """The cubic from pts[0] to pts[-1] leaving along unit t0 and arriving along unit t1 that fits pts best (least squares
    on the two handle lengths, chord-length parameters refined by projection): ((c1, c2), largest distance either way)."""
    p0, p3 = pts[0], pts[-1]
    seg = np.hypot(*np.diff(pts, axis=0).T)
    u = np.concatenate([[0], np.cumsum(seg)])
    chord = float(np.hypot(*(p3 - p0)))
    if u[-1] <= 0 or chord < 1e-9:
        return None, float('inf')
    u /= u[-1]
    t0, t1 = np.asarray(t0, float), np.asarray(t1, float)
    best = (None, float('inf'))
    for _ in range(4):
        b0, b1, b2, b3 = (1 - u) ** 3, 3 * (1 - u) ** 2 * u, 3 * (1 - u) * u ** 2, u ** 3
        A1 = b1[:, None] * t0
        A2 = -b2[:, None] * t1
        rhs = pts - (b0 + b1)[:, None] * p0 - (b2 + b3)[:, None] * p3
        M = np.array([[np.sum(A1 * A1), np.sum(A1 * A2)], [np.sum(A1 * A2), np.sum(A2 * A2)]])
        v = np.array([np.sum(A1 * rhs), np.sum(A2 * rhs)])
        try:
            a, b = np.linalg.solve(M, v)
        except np.linalg.LinAlgError:
            a = b = chord / 3
        if not (1e-3 * chord < a < 2 * chord) or not (1e-3 * chord < b < 2 * chord):
            a = b = chord / 3
        c1, c2 = p0 + a * t0, p3 - b * t1
        dense = cubic_points(p0, c1, c2, p3, 160)
        d = np.hypot(pts[:, None, 0] - dense[None, :, 0], pts[:, None, 1] - dense[None, :, 1])
        err = max(float(d.min(axis=1).max()), float(d.min(axis=0).max()))
        if err < best[1]:
            best = ((tuple(c1), tuple(c2)), err)
        u = np.linspace(0, 1, 161)[d.argmin(axis=1)]
        u[0], u[-1] = 0.0, 1.0
        u = np.maximum.accumulate(u)
    return best


def tangent_at(pts, k, reach=6):
    """The direction of a polyline (open) at point k, from its neighbours."""
    a, b = max(0, k - reach), min(len(pts) - 1, k + reach)
    return unit(tuple(pts[b] - pts[a]))


def extremes(pts):
    """Interior indices of pts where x or y is extreme (the tangent is vertical or horizontal there), at least EXTREME_MIN
    along the path from the ends and from each other: (index, flat tangent)."""
    n = len(pts)
    edge = int(EXTREME_MIN / STEP)
    out = []
    for axis in (0, 1):
        v = pts[:, axis]
        for k in range(edge, n - edge):
            w = v[max(0, k - 3):k + 4]
            if (v[k] >= w.max() or v[k] <= w.min()) and np.ptp(v[max(0, k - edge):k + edge + 1]) > 0.02:
                t = tangent_at(pts, k)
                flat = (math.copysign(1.0, t[0]), 0.0) if axis == 1 else (0.0, math.copysign(1.0, t[1]))
                out.append((k, flat))
    out.sort()
    kept = []
    for k, t in out:
        if not kept or k - kept[-1][0] >= edge:
            kept.append((k, t))
    return kept


def curve_pieces(pts, t0, t1, depth=0):
    """Cubics through an open run of trace points from pts[0] to pts[-1], leaving along t0 and arriving along t1: cut at the
    extremes first, then split at the worst point until each is within CURVE_TOLERANCE. [('C', c1, c2, end)]"""
    if depth == 0:
        cuts = extremes(pts)
        if cuts:
            out, start, ts = [], 0, t0
            for k, t in cuts:
                out += curve_pieces(pts[start:k + 1], ts, t, 1)
                start, ts = k, t
            out += curve_pieces(pts[start:], ts, t1, 1)
            return out
    ctl, err = fit_cubic(pts, t0, t1)
    if ctl is not None and (err <= CURVE_TOLERANCE or len(pts) < 8 or depth >= 3):
        return [('C', ctl[0], ctl[1], tuple(pts[-1]))]
    k = len(pts) // 2
    t = tangent_at(pts, k)
    return curve_pieces(pts[:k + 1], t0, t, depth + 1) + curve_pieces(pts[k:], t, t1, depth + 1)


def corner_fits(gap, a, x, b):
    """Whether the trace's stretch `gap` between lines a and b is the rounding of their corner x: every point of it within
    CORNER_ROUND of the two lines' path through x (a's end to x to b's start), and the trace passing within CORNER_ROUND of
    x (a blurred corner is cut off by about 0.4 x its blur radius; a designed round corner by more)."""
    if len(gap) == 0 or np.hypot(*(gap - x).T).min() > CORNER_ROUND:
        return False
    for p in gap:
        da = segment_distance(p, a.project(gap[0]), x)
        db = segment_distance(p, x, b.project(gap[-1]))
        if min(da, db) > CORNER_ROUND:
            return False
    return True


def segment_distance(p, a, b):
    d = b - a
    L2 = float(np.dot(d, d))
    t = 0.0 if L2 < 1e-18 else min(1.0, max(0.0, float(np.dot(p - a, d)) / L2))
    return float(np.hypot(*(p - (a + t * d))))


def redraw(c):
    """A traced contour redrawn as lines, sharp corners and G1 curves (module docstring)."""
    pts = resample(flatten(c, STEP / 2), STEP)
    n = len(pts)
    runs = straight_runs(pts)
    if not runs:
        # a smooth contour: cut at its first extreme and drawn round from there
        k0 = int(np.argmin(pts[:, 1]))
        ring = np.vstack([pts[k0:], pts[:k0], pts[k0:k0 + 1]])
        t = tangent_at(ring, 0)
        flat = (math.copysign(1.0, t[0]), 0.0)
        return curve_pieces(ring, flat, flat)
    lines = [Line(pts[arc_index(n, i, j)]) for i, j in runs]
    # the point where each line starts and ends: a corner with its neighbour, or where a curve joins it
    starts, ends, joins = [None] * len(runs), [None] * len(runs), []
    for k in range(len(runs)):
        a, b = lines[k], lines[(k + 1) % len(runs)]
        gap = arc_index(n, runs[k][1], runs[(k + 1) % len(runs)][0])
        sharp = None
        if turn(tuple(a.d), tuple(b.d)) >= CORNER_TURN:
            x = intersect(tuple(a.c), tuple(a.d), tuple(b.c), tuple(b.d))
            if x is not None:
                x = np.array(x)
                if (np.dot(x - a.first, a.d) > 0 and np.dot(b.last - x, b.d) > 0
                        and corner_fits(pts[gap], a, x, b)):
                    sharp = x
        if sharp is not None:
            ends[k] = starts[(k + 1) % len(runs)] = sharp
            joins.append(None)
        else:
            ends[k] = a.project(pts[gap[0]])
            starts[(k + 1) % len(runs)] = b.project(pts[gap[-1]])
            joins.append(gap)
    out = []
    for k in range(len(runs)):
        a, b = lines[k], lines[(k + 1) % len(runs)]
        out.append(('L', tuple(ends[k])))
        gap = joins[k]
        if gap is not None:
            run = pts[gap].copy()
            run[0], run[-1] = ends[k], starts[(k + 1) % len(runs)]
            if np.hypot(*(run[-1] - run[0])) < 1e-6:
                continue
            step = tuple(run[-1] - run[0])
            collinear = turn(tuple(a.d), tuple(b.d)) < 1e-3 and abs(cross(tuple(a.d), step)) < 1e-3 and dot(tuple(a.d), step) > 0
            if len(run) < 4 or collinear:
                out.append(('L', tuple(run[-1])))
            else:
                out += curve_pieces(run, tuple(a.d), tuple(b.d))
    return drop_empty(out)


# ------------------------------------------------------------------ whole-font measures

def axis_lines(contours, vertical):
    """(contour, segment, position, lo, hi, direction) of every vertical (horizontal) line at least MIN_EDGE long."""
    out = []
    k = 0 if vertical else 1
    for ci, c in enumerate(contours):
        for i, s in enumerate(c):
            if s[0] != 'L':
                continue
            p0, p1 = start_of(c, i), s[1]
            if abs(p0[k] - p1[k]) < 1e-9 and abs(p1[1 - k] - p0[1 - k]) >= MIN_EDGE:
                lo, hi = sorted((p0[1 - k], p1[1 - k]))
                out.append((ci, i, p0[k], lo, hi, 1 if p1[1 - k] > p0[1 - k] else -1))
    return out


def stems(contours, vertical, max_width):
    """Pairs of facing vertical (horizontal) edges with ink between them, each edge in its narrowest pair:
    [(edge a, edge b, width)], a before b."""
    lines = axis_lines(contours, vertical)
    pairs = []
    for a in lines:
        for b in lines:
            if b[2] <= a[2] or b[2] - a[2] > max_width or a[5] == b[5]:
                continue
            overlap = min(a[4], b[4]) - max(a[3], b[3])
            if overlap < 0.5 * min(a[4] - a[3], b[4] - b[3]):
                continue
            along = (max(a[3], b[3]) + min(a[4], b[4])) / 2
            mid = ((a[2] + b[2]) / 2, along) if vertical else (along, (a[2] + b[2]) / 2)
            if inside(contours, mid):
                pairs.append((a, b, b[2] - a[2]))
    best = {}
    for a, b, w in pairs:
        for e in (a, b):
            if e[:2] not in best or w < best[e[:2]][2]:
                best[e[:2]] = (a, b, w)
    return sorted(set(best.values()), key=lambda p: (p[0][:2], p[1][:2]))


def set_line_position(contours, ci, i, vertical, pos):
    """Move line i of contour ci (vertical or horizontal) to x (y) = pos, its neighbours' ends with it."""
    c = contours[ci]
    k = 0 if vertical else 1
    q0, q1 = list(start_of(c, i)), list(c[i][1])
    q0[k] = q1[k] = pos
    move_point(c, i - 1, tuple(q0))
    move_point(c, i, tuple(q1))


class FontShape:
    """What refine() makes consistent across a font: the alignment heights (the median flat bottom and flat top of the
    reference glyphs: baseline and cap height) and the median widths of its vertical stems and horizontal bars."""

    def __init__(self, zones=(), stem=None, bar=None):
        self.zones, self.stem, self.bar = list(zones), stem, bar

    @staticmethod
    def measure(glyph_contours, reference_codes, em):
        bottoms, tops, stem_w, bar_w = [], [], [], []
        for code, contours in glyph_contours.items():
            if not contours:
                continue
            if code in reference_codes:
                hs = axis_lines(contours, False)
                if hs:
                    bottoms.append(max(h[2] for h in hs))
                    tops.append(min(h[2] for h in hs))
            stem_w += [w for _, _, w in stems(contours, True, 0.35 * em)]
            bar_w += [w for _, _, w in stems(contours, False, 0.35 * em)]
        zones = [float(np.median(v)) for v in (bottoms, tops) if len(v) >= 3]
        return FontShape(zones, float(np.median(stem_w)) if len(stem_w) >= 5 else None,
                         float(np.median(bar_w)) if len(bar_w) >= 5 else None)


def clean(contours):
    """Every traced contour redrawn (redraw), outer contours clockwise on screen, holes the other way."""
    out = []
    for c in contours:
        c = redraw(c)
        if len(c) >= 2 and abs(signed_area(c)) > 1e-3:
            out.append(c)
    return orient(out)


def refine(contours, shape, em):
    """clean() contours with the font's measures applied: horizontal edges near an alignment height on it, stems and bars
    near the font's widths given them (about their middle; a bar with one edge on an alignment height keeps that edge)."""
    contours = [list(c) for c in contours]
    if shape.zones:
        for ci, i, pos, lo, hi, _ in axis_lines(contours, False):
            z = min(shape.zones, key=lambda z: abs(z - pos))
            if 0 < abs(z - pos) <= ZONE:
                set_line_position(contours, ci, i, False, z)
    for vertical, width in ((True, shape.stem), (False, shape.bar)):
        if not width:
            continue
        for a, b, w in stems(contours, vertical, 0.35 * em):
            if 1e-6 < abs(w - width) <= STEM_TOLERANCE * width:
                mid = (a[2] + b[2]) / 2
                if not vertical:
                    za = any(abs(a[2] - z) < 1e-6 for z in shape.zones)
                    zb = any(abs(b[2] - z) < 1e-6 for z in shape.zones)
                    if za and not zb:
                        mid = a[2] + width / 2
                    elif zb and not za:
                        mid = b[2] - width / 2
                set_line_position(contours, a[0], a[1], vertical, mid - width / 2)
                set_line_position(contours, b[0], b[1], vertical, mid + width / 2)
    return [drop_empty(c) for c in contours]


# ------------------------------------------------------------------ rasterizing (review sheets, tests)

def coverage(contours, width, height, scale, origin=(0.0, 0.0), ss=4):
    """Nonzero-winding coverage (height, width) of contours on a grid of `scale` pixels per unit whose pixel (0, 0) has its
    top-left corner at `origin` (units), ss x ss samples per pixel."""
    n = width * ss, height * ss
    xs = origin[0] + (np.arange(n[0]) + 0.5) / (scale * ss)
    ys = origin[1] + (np.arange(n[1]) + 0.5) / (scale * ss)
    wind = np.zeros((n[1], n[0]), np.int32)
    for c in contours:
        poly = flatten(c, 0.5 / scale)
        x0, y0 = poly[:, 0], poly[:, 1]
        x1, y1 = np.roll(x0, -1), np.roll(y0, -1)
        for ax, ay, bx, by in zip(x0, y0, x1, y1):
            if ay == by:
                continue
            lo, hi = (ay, by) if ay < by else (by, ay)
            rows = np.nonzero((ys >= lo) & (ys < hi))[0]
            if not len(rows):
                continue
            xcross = ax + (ys[rows] - ay) * (bx - ax) / (by - ay)
            s = 1 if by > ay else -1
            for r, xc in zip(rows, xcross):
                wind[r, xs > xc] += s
    cov = (wind != 0).astype(np.float64)
    return cov.reshape(height, ss, width, ss).mean(axis=(1, 3))
