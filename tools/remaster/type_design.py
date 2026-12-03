#!/usr/bin/env python3
"""The game's menu and HUD type as constructed glyphs: every glyph drawn from geometric parts, its proportions fitted to the
font's own glyphs (font_vectors.py), so the outlines are clean by construction (one stem width, one bar width, concentric
corner arcs, straight straights, sharp joins).

The fonts (Aero for the menus at 7, 10, 12 and 16 point, the Controller Pak's rounded face, the HUD's 7-24 point faces) are one
design: a square geometric sans of capitals and figures. Its traits, read from the Dreamcast glyphs at 8x:
  - bowls are rounded rectangles (O, D, 0, 8, the bowls of B P R); the outer corners have one radius, the inner corners the
    concentric ellipse (radius less the stroke), so a stroke keeps its width round a corner;
  - C, E, F, L, J, G, S and 2 3 5 6 9 are the same frames, open on a side, their ends cut square;
  - the left stem of B D E F H K L M N P R is square at both ends; A, V, W, X, Y, K, M, N, Z, 4, 7 have straight diagonals
    cut flat where they meet the cap height and the baseline;
  - vertical stems are a little heavier than horizontal bars (Metrics.stem, Metrics.bar).

Units are N64 texels with y down, relative to the glyph's box (as outline.py's contours). Metrics carries a font's measures:
cap top and baseline (its alignment heights), stem and bar widths, the corner radius (outline.FontShape and fit_radius on the
font's 'O'). Each glyph also takes its ink's left and right edges from the font's own glyph (Glyph.x0 / x1), and, for marks
and punctuation, its ink's top and bottom; the parts inside follow from those and the metrics.

build(code, metrics, ink) -> contours (outline.py's format), or None for a code this design does not draw.
"""
import math

import pathops

K = 0.5522847498   # cubic handle length of a quarter circle, per unit radius


# ------------------------------------------------------------------ parts (pathops paths)

class Pen:
    """Collects a pathops path's contours as outline.py segments."""

    def __init__(self):
        self.contours, self.cur = [], None

    def moveTo(self, p):
        self.cur = []
        self.start = p

    def lineTo(self, p):
        self.cur.append(('L', tuple(p)))

    def curveTo(self, *pts):
        # a cubic (pathops gives cubics for cubic input)
        c1, c2, p = pts
        self.cur.append(('C', tuple(c1), tuple(c2), tuple(p)))

    def qCurveTo(self, *pts):
        raise ValueError('quadratic segment in a constructed glyph')

    def closePath(self):
        if self.cur is not None:
            if not self.cur or self.cur[-1][-1] != self.start:
                self.cur.append(('L', tuple(self.start)))
            self.contours.append(self.cur)
        self.cur = None

    endPath = closePath

    def addComponent(self, *a):
        raise ValueError('component')


def path_from(points_and_curves):
    """A closed path from [('M', p), ('L', p), ('C', c1, c2, p), ...]."""
    p = pathops.Path()
    pen = p.getPen()
    for s in points_and_curves:
        if s[0] == 'M':
            pen.moveTo(s[1])
        elif s[0] == 'L':
            pen.lineTo(s[1])
        else:
            pen.curveTo(s[1], s[2], s[3])
    pen.closePath()
    return p


def rrect(x0, y0, x1, y1, tl=(0, 0), tr=(0, 0), br=(0, 0), bl=(0, 0)):
    """A rectangle with elliptical corners (rx, ry) each (0: square), clockwise on screen."""
    def r(c):
        c = c if isinstance(c, tuple) else (c, c)
        return (max(0.0, min(c[0], (x1 - x0) / 2)), max(0.0, min(c[1], (y1 - y0) / 2)))
    tl, tr, br, bl = r(tl), r(tr), r(br), r(bl)
    segs = [('M', (x0 + tl[0], y0)), ('L', (x1 - tr[0], y0))]
    if tr[0] and tr[1]:
        segs.append(('C', (x1 - tr[0] + K * tr[0], y0), (x1, y0 + tr[1] - K * tr[1]), (x1, y0 + tr[1])))
    segs.append(('L', (x1, y1 - br[1])))
    if br[0] and br[1]:
        segs.append(('C', (x1, y1 - br[1] + K * br[1]), (x1 - br[0] + K * br[0], y1), (x1 - br[0], y1)))
    segs.append(('L', (x0 + bl[0], y1)))
    if bl[0] and bl[1]:
        segs.append(('C', (x0 + bl[0] - K * bl[0], y1), (x0, y1 - bl[1] + K * bl[1]), (x0, y1 - bl[1])))
    segs.append(('L', (x0, y0 + tl[1])))
    if tl[0] and tl[1]:
        segs.append(('C', (x0, y0 + tl[1] - K * tl[1]), (x0 + tl[0] - K * tl[0], y0), (x0 + tl[0], y0)))
    return path_from(segs)


def rect(x0, y0, x1, y1):
    return rrect(min(x0, x1), min(y0, y1), max(x0, x1), max(y0, y1))


def poly(*pts):
    return path_from([('M', pts[0])] + [('L', p) for p in pts[1:]])


def union(*paths):
    paths = [p for p in paths if p is not None]
    out = pathops.Path()
    for p in paths:
        out = pathops.op(out, p, pathops.PathOp.UNION)
    return out


def diff(a, *bs):
    for b in bs:
        a = pathops.op(a, b, pathops.PathOp.DIFFERENCE)
    return a


def inter(a, b):
    return pathops.op(a, b, pathops.PathOp.INTERSECTION)


def transform(p, f):
    """p with every point mapped by f (x, y) -> (x, y); a mirroring f reverses the winding, which union() does not mind."""
    out = pathops.Path()
    pen = out.getPen()

    class T:
        def moveTo(self, a): pen.moveTo(f(*a))
        def lineTo(self, a): pen.lineTo(f(*a))
        def curveTo(self, a, b, c): pen.curveTo(f(*a), f(*b), f(*c))
        def qCurveTo(self, *a): pen.qCurveTo(*[f(*q) for q in a])
        def closePath(self): pen.closePath()
        def endPath(self): pen.endPath()
    p.draw(T())
    return union(out)


# ------------------------------------------------------------------ the design's parts

class Metrics:
    """A font's measures (N64 texels, y down, box-relative): cap top `top`, baseline `base`, vertical stem `stem`, horizontal
    bar `bar`, outer corner radius `radius`."""

    def __init__(self, top, base, stem, bar, radius):
        self.top, self.base, self.stem, self.bar, self.radius = top, base, stem, bar, radius

    @property
    def height(self):
        return self.base - self.top

    @property
    def mid(self):
        """The centre line of the middle bars (E F H B P R S 2 3 5 6 8 9 4's bar is its own)."""
        return self.top + self.height * 0.52


class Glyph:
    """What one glyph takes from the font's own: its ink's left / right edges and top / bottom (N64 texels, box-relative)."""

    def __init__(self, x0, x1, y0, y1, hstroke=None):
        self.x0, self.x1, self.y0, self.y1 = x0, x1, y0, y1
        self.hstroke = hstroke   # a diagonal's ink across, measured level at mid-height (the slashes), when known

    @property
    def width(self):
        return self.x1 - self.x0

    @property
    def cx(self):
        return (self.x0 + self.x1) / 2


def frame(m, x0, y0, x1, y1, closed='tlbr', corners='', radius=None, stem=None, bar=None):
    """A stroked rectangle: the sides in `closed` (t, l, b, r) drawn (stem wide for l / r, bar for t / b), the corners in
    `corners` (tl, tr, br, bl, space separated) rounded with `radius` outside and the concentric ellipse inside; an open side's
    neighbours end square at the rectangle's edge."""
    radius = m.radius if radius is None else radius
    stem = m.stem if stem is None else stem
    bar = m.bar if bar is None else bar
    cs = corners.split()

    def rc(name):
        return (radius, radius) if name in cs else (0, 0)

    def ri(name):
        if name not in cs:
            return (0, 0)
        return (max(radius - stem, radius * 0.25), max(radius - bar, radius * 0.25))
    outer = rrect(x0, y0, x1, y1, rc('tl'), rc('tr'), rc('br'), rc('bl'))
    big = 1000.0
    ix0 = x0 + stem if 'l' in closed else x0 - big
    ix1 = x1 - stem if 'r' in closed else x1 + big
    iy0 = y0 + bar if 't' in closed else y0 - big
    iy1 = y1 - bar if 'b' in closed else y1 + big
    if ix1 <= ix0 or iy1 <= iy0:
        return outer
    inner = rrect(ix0, iy0, ix1, iy1, ri('tl'), ri('tr'), ri('br'), ri('bl'))
    return inter(diff(outer, inner), rect(x0, y0, x1, y1))


def diag(xa, ya, xb, yb, width):
    """A straight stroke from the middle of its end at (xa, ya) to the middle of its end at (xb, yb), `width` across, both
    ends cut horizontal (where it meets the cap height or the baseline)."""
    dx, dy = xb - xa, yb - ya
    length = math.hypot(dx, dy)
    if abs(dy) < 1e-9:
        return rect(xa, ya - width / 2, xb, ya + width / 2)
    half = width / 2 * length / abs(dy)   # horizontal half-width of a stroke `width` across
    return poly((xa - half, ya), (xa + half, ya), (xb + half, yb), (xb - half, yb))


def diag_square(xa, ya, xb, yb, width):
    """A straight stroke `width` across with square ends (perpendicular to it)."""
    dx, dy = xb - xa, yb - ya
    n = math.hypot(dx, dy)
    ox, oy = -dy / n * width / 2, dx / n * width / 2
    return poly((xa + ox, ya + oy), (xb + ox, yb + oy), (xb - ox, yb - oy), (xa - ox, ya - oy))


def stem(m, x, y0=None, y1=None):
    return rect(x, m.top if y0 is None else y0, x + m.stem, m.base if y1 is None else y1)


def hbar(m, x0, x1, ycentre):
    return rect(x0, ycentre - m.bar / 2, x1, ycentre + m.bar / 2)


def dot(m, x, y1, size=None):
    """A square dot whose bottom-left is at (x, y1)."""
    s = size or max(m.stem, m.bar)
    return rect(x, y1 - s, x + s, y1)


# ------------------------------------------------------------------ the glyphs

def g_O(m, g):
    return frame(m, g.x0, m.top, g.x1, m.base, corners='tl tr br bl')


def g_D(m, g):
    return frame(m, g.x0, m.top, g.x1, m.base, corners='tr br')


def g_C(m, g):
    return frame(m, g.x0, m.top, g.x1, m.base, closed='tlb', corners='tl bl')


def g_E(m, g):
    return union(g_C(m, g), hbar(m, g.x0, g.x1 - g.width * 0.08, m.mid))


def g_F(m, g):
    return union(frame(m, g.x0, m.top, g.x1, m.base, closed='tl', corners='tl'),
                 hbar(m, g.x0, g.x1 - g.width * 0.12, m.mid))


def g_L(m, g):
    return frame(m, g.x0, m.top, g.x1, m.base, closed='lb', corners='bl')


def g_J(m, g):
    return frame(m, g.x0, m.top, g.x1, m.base, closed='rb', corners='br')


def g_U(m, g):
    return frame(m, g.x0, m.top, g.x1, m.base, closed='lbr', corners='bl br', radius=m.radius * 0.8)


def g_G(m, g):
    y = m.mid
    return union(diff(frame(m, g.x0, m.top, g.x1, m.base, corners='tl bl'),
                      rect(g.x1 - m.stem - 0.01, m.top + m.bar, g.x1 + 1, y - m.bar / 2)),
                 hbar(m, g.cx, g.x1, y))


def g_H(m, g):
    return union(stem(m, g.x0), stem(m, g.x1 - m.stem), hbar(m, g.x0, g.x1, m.mid))


def g_I(m, g):
    return stem(m, g.cx - m.stem / 2)


def g_T(m, g):
    return union(rect(g.x0, m.top, g.x1, m.top + m.bar), stem(m, g.cx - m.stem / 2))


def bowl_radius(m, y0, y1):
    return min(m.radius, (y1 - y0) * 0.45)


def g_P(m, g):
    y1 = m.mid + m.bar / 2
    return union(stem(m, g.x0), frame(m, g.x0, m.top, g.x1, y1, corners='tr br', radius=bowl_radius(m, m.top, y1)))


def g_B(m, g):
    y = m.mid
    up = frame(m, g.x0, m.top, g.x1 - g.width * 0.06, y + m.bar / 2, corners='tr br',
               radius=bowl_radius(m, m.top, y + m.bar / 2))
    low = frame(m, g.x0, y - m.bar / 2, g.x1, m.base, corners='tr br', radius=bowl_radius(m, y - m.bar / 2, m.base))
    return union(up, low)


def g_R(m, g):
    y1 = m.mid + m.bar / 2
    bowl = frame(m, g.x0, m.top, g.x1, y1, corners='tr br', radius=bowl_radius(m, m.top, y1))
    # the leg: from the bowl's bottom, a little right of the middle, down to the right edge
    leg = inter(diag(g.x0 + g.width * 0.52, y1 - m.bar / 2, g.x1 - m.stem * 0.62, m.base, m.stem),
                rect(g.x0, y1 - m.bar, g.x1, m.base))
    return union(stem(m, g.x0), bowl, leg)


def g_K(m, g):
    y = m.mid
    xs = g.x0 + m.stem
    upper = inter(diag(xs + m.stem * 0.2, y, g.x1 - m.stem * 0.6, m.top, m.stem), rect(xs, m.top, g.x1, y + m.bar))
    lower = inter(diag(xs + g.width * 0.18, y - m.bar * 0.3, g.x1 - m.stem * 0.6, m.base, m.stem),
                  rect(xs, y - m.bar, g.x1, m.base))
    return union(stem(m, g.x0), upper, lower)


def g_M(m, g):
    v = m.base   # the middle V's point reaches the baseline
    return union(stem(m, g.x0), stem(m, g.x1 - m.stem),
                 inter(diag(g.x0 + m.stem * 0.5, m.top, g.cx, v, m.stem * 0.92), rect(g.x0, m.top, g.cx + m.stem, v)),
                 inter(diag(g.x1 - m.stem * 0.5, m.top, g.cx, v, m.stem * 0.92), rect(g.cx - m.stem, m.top, g.x1, v)))


def g_N(m, g):
    return union(stem(m, g.x0), stem(m, g.x1 - m.stem),
                 inter(diag(g.x0 + m.stem * 0.5, m.top, g.x1 - m.stem * 0.5, m.base, m.stem * 0.95),
                       rect(g.x0, m.top, g.x1, m.base)))


def g_V(m, g):
    w = m.stem
    return inter(union(diag(g.x0 + w * 0.55, m.top, g.cx, m.base, w), diag(g.x1 - w * 0.55, m.top, g.cx, m.base, w)),
                 rect(g.x0, m.top, g.x1, m.base))


def g_A(m, g):
    w = m.stem
    flat = w * 0.75   # the flat top
    legs = union(diag(g.cx - flat / 2, m.top, g.x0 + w * 0.6, m.base, w),
                 diag(g.cx + flat / 2, m.top, g.x1 - w * 0.6, m.base, w),
                 rect(g.cx - flat / 2 - w * 0.3, m.top, g.cx + flat / 2 + w * 0.3, m.top + m.bar))
    legs = inter(legs, rect(g.x0, m.top, g.x1, m.base))
    yb = m.top + m.height * 0.66
    return union(legs, inter(hbar(m, g.x0, g.x1, yb), outline_hull_A(m, g, w, flat)))


def outline_hull_A(m, g, w, flat):
    """The A's outer triangle (its crossbar stays inside the legs)."""
    return union(poly((g.cx - flat / 2 - w * 0.6, m.top), (g.cx + flat / 2 + w * 0.6, m.top),
                      (g.x1, m.base), (g.x0, m.base)))


def g_W(m, g):
    w = m.stem * 0.92
    q = g.width * 0.27
    xs = [g.x0 + w * 0.5, g.x0 + q, g.cx, g.x1 - q, g.x1 - w * 0.5]
    top = m.top
    parts = [diag(xs[0], top, xs[1], m.base, w), diag(xs[2], top, xs[1], m.base, w),
             diag(xs[2], top, xs[3], m.base, w), diag(xs[4], top, xs[3], m.base, w)]
    return inter(union(*parts), rect(g.x0, m.top, g.x1, m.base))


def g_X(m, g):
    w = m.stem
    return inter(union(diag(g.x0 + w * 0.6, m.top, g.x1 - w * 0.6, m.base, w),
                       diag(g.x1 - w * 0.6, m.top, g.x0 + w * 0.6, m.base, w)), rect(g.x0, m.top, g.x1, m.base))


def g_Y(m, g):
    w = m.stem
    y = m.top + m.height * 0.5
    arms = inter(union(diag(g.x0 + w * 0.6, m.top, g.cx, y, w), diag(g.x1 - w * 0.6, m.top, g.cx, y, w)),
                 rect(g.x0, m.top, g.x1, y + w))
    return union(arms, stem(m, g.cx - w / 2, y))


def g_Z(m, g):
    return union(rect(g.x0, m.top, g.x1, m.top + m.bar), rect(g.x0, m.base - m.bar, g.x1, m.base),
                 inter(diag(g.x1 - m.stem * 0.7, m.top + m.bar, g.x0 + m.stem * 0.7, m.base - m.bar, m.stem),
                       rect(g.x0, m.top, g.x1, m.base)))


def g_Q(m, g):
    w = m.stem
    tail = inter(diag_square(g.cx + g.width * 0.18, m.base - m.height * 0.28, g.x1 - w * 0.3, m.base + m.height * 0.02, w),
                 rect(g.x0, m.top, g.x1, m.base + m.height * 0.2))
    return union(g_O(m, g), tail)


def s_frames(m, g, upper_closed, upper_corners, lower_closed, lower_corners, mid=0.52):
    """Two frames stacked on a shared middle bar at `mid` of the cap height (S, 2, 5). In the shared bar each frame keeps only
    what lies inside the other's outline too, so a square end never pokes past the other's rounded corner."""
    y = m.top + m.height * mid
    y_up, y_low = y + m.bar / 2, y - m.bar / 2
    r_up, r_low = min(m.radius, (y_up - m.top) * 0.5), min(m.radius, (m.base - y_low) * 0.5)
    up = frame(m, g.x0, m.top, g.x1, y_up, closed=upper_closed, corners=upper_corners, radius=r_up)
    low = frame(m, g.x0, y_low, g.x1, m.base, closed=lower_closed, corners=lower_corners, radius=r_low)
    band = rect(g.x0 - 1, y_low, g.x1 + 1, y_up)

    def outer(y0, y1, corners, r):
        c = corners.split()
        return rrect(g.x0, y0, g.x1, y1, *[(r, r) if k in c else (0, 0) for k in ('tl', 'tr', 'br', 'bl')])
    up_outer, low_outer = outer(m.top, y_up, upper_corners, r_up), outer(y_low, m.base, lower_corners, r_low)
    up = union(diff(up, band), inter(inter(up, band), low_outer))
    low = union(diff(low, band), inter(inter(low, band), up_outer))
    return union(up, low)


def g_S(m, g):
    return s_frames(m, g, 'tlb', 'tl bl', 'trb', 'tr br', mid=0.47)


def g_2(m, g):
    return s_frames(m, g, 'trb', 'tr br', 'tlb', 'tl', mid=0.47)


def g_5(m, g):
    return s_frames(m, g, 'tlb', '', 'trb', 'tr br', mid=0.47)


def g_3(m, g):
    """Two bowls open on the left, stacked as the B's (the upper a little narrower), the middle bar from a fifth in."""
    y = m.mid
    up = frame(m, g.x0, m.top, g.x1 - g.width * 0.05, y + m.bar / 2, closed='trb', corners='tr br',
               radius=bowl_radius(m, m.top, y + m.bar / 2))
    low = frame(m, g.x0, y - m.bar / 2, g.x1, m.base, closed='trb', corners='tr br', radius=bowl_radius(m, y - m.bar / 2, m.base))
    return diff(union(up, low), rect(g.x0 - 1, y - m.bar / 2 - 0.01, g.x0 + g.width * 0.2, y + m.bar / 2 + 0.01))


def g_6(m, g):
    y = m.mid
    return union(frame(m, g.x0, m.top, g.x1 - g.width * 0.1, m.base, closed='tlb', corners='tl bl'),
                 frame(m, g.x0, y - m.bar / 2, g.x1, m.base, corners='tr br bl',
                       radius=min(m.radius, (m.base - y) * 0.5)))


def g_9(m, g):
    c = (g.x0 + g.x1, m.top + m.base)
    flipped = Glyph(g.x0, g.x1, g.y0, g.y1)
    return transform(g_6(m, flipped), lambda x, y: (c[0] - x, c[1] - y))


def g_8(m, g):
    y = m.mid
    inset = g.width * 0.03
    return union(frame(m, g.x0 + inset, m.top, g.x1 - inset, y + m.bar / 2, corners='tl tr br bl',
                       radius=min(m.radius, (y - m.top) * 0.5)),
                 frame(m, g.x0, y - m.bar / 2, g.x1, m.base, corners='tl tr br bl', radius=min(m.radius, (m.base - y) * 0.5)))


def g_0(m, g):
    return g_O(m, g)


def g_4(m, g):
    yb = m.top + m.height * 0.70
    xs = g.x1 - m.stem - g.width * 0.14
    return union(stem(m, xs), hbar(m, g.x0, g.x1, yb),
                 inter(diag(xs + m.stem * 0.5, m.top, g.x0 + m.stem * 0.5, yb, m.stem), rect(g.x0, m.top, xs + m.stem, yb)))


def g_7(m, g):
    return union(rect(g.x0, m.top, g.x1, m.top + m.bar),
                 inter(diag(g.x1 - m.stem * 0.55, m.top + m.bar, g.x0 + g.width * 0.22, m.base, m.stem),
                       rect(g.x0, m.top, g.x1, m.base)))


def g_1(m, g):
    x = g.x1 - m.stem * 0.9
    return union(rect(x, m.top, g.x1, m.base), rect(g.x0, m.top, x, m.top + m.bar))


# punctuation and marks: their ink box is the font's own glyph's

def g_period(m, g):
    return rect(g.x0, g.y1 - min(g.width, m.stem * 1.1), g.x1, g.y1)


def g_comma(m, g):
    s = g.width
    return union(rect(g.x0, g.y0, g.x1, g.y0 + s), inter(diag(g.x1 - s / 2, g.y0 + s * 0.5, g.x0 + s * 0.3, g.y1, s * 0.9),
                                                          rect(g.x0, g.y0, g.x1, g.y1)))


def g_colon(m, g):
    s = g.width
    return union(rect(g.x0, g.y0, g.x1, g.y0 + s), rect(g.x0, g.y1 - s, g.x1, g.y1))


def g_semicolon(m, g):
    s = min(g.width, m.stem * 1.1)
    top = rect(g.x1 - s, g.y0, g.x1, g.y0 + s)
    low_y = m.base - s
    low = union(rect(g.x1 - s, low_y, g.x1, m.base),
                inter(diag(g.x1 - s / 2, m.base - s / 2, g.x0 + s * 0.3, g.y1, s * 0.9), rect(g.x0, low_y, g.x1, g.y1)))
    return union(top, low)


def g_exclam(m, g):
    s = g.width
    return union(rect(g.x0, g.y0, g.x1, g.y1 - s * 1.7), rect(g.x0, g.y1 - s, g.x1, g.y1))


def g_hyphen(m, g):
    return rect(g.x0, g.y0, g.x1, g.y1)


def g_underscore(m, g):
    return rect(g.x0, g.y0, g.x1, g.y1)


def g_bar(m, g):
    return rect(g.x0, g.y0, g.x1, g.y1)


def g_plus(m, g):
    cy = (g.y0 + g.y1) / 2
    return union(rect(g.cx - m.stem / 2, g.y0, g.cx + m.stem / 2, g.y1), hbar(m, g.x0, g.x1, cy))


def g_equal(m, g):
    return union(rect(g.x0, g.y0, g.x1, g.y0 + m.bar), rect(g.x0, g.y1 - m.bar, g.x1, g.y1))


def slash(m, g, rising):
    """A straight stroke across the ink box, its level width the font's own glyph's (hstroke) or 0.9 stem."""
    h = g.hstroke or m.stem * 0.9
    top, bottom = (g.x1 - h, g.x0) if rising else (g.x0, g.x1 - h)
    return poly((top, g.y0), (top + h, g.y0), (bottom + h, g.y1), (bottom, g.y1))


def g_slash(m, g):
    return slash(m, g, True)


def g_backslash(m, g):
    return slash(m, g, False)


def chevron(m, g, pointing):
    w = m.stem * 0.9
    cy = (g.y0 + g.y1) / 2
    tip, back = (g.x0, g.x1) if pointing == 'left' else (g.x1, g.x0)
    a = diag_square(back, g.y0 + w * 0.5, tip, cy, w)
    b = diag_square(tip, cy, back, g.y1 - w * 0.5, w)
    return inter(union(a, b), rect(g.x0, g.y0, g.x1, g.y1))


def g_less(m, g):
    return chevron(m, g, 'left')


def g_greater(m, g):
    return chevron(m, g, 'right')


def g_caret(m, g):
    w = m.stem * 0.85
    return inter(union(diag(g.x0 + w * 0.6, g.y1, g.cx, g.y0, w), diag(g.x1 - w * 0.6, g.y1, g.cx, g.y0, w)),
                 rect(g.x0, g.y0, g.x1, g.y1))


def g_paren(m, g, side):
    r = min(g.width, (g.y1 - g.y0) / 2)
    f = frame(m, g.x0 if side == 'l' else g.x0 - r, g.y0, g.x1 if side == 'r' else g.x1 + r, g.y1, closed='tb' + side,
              corners='tl bl' if side == 'l' else 'tr br', radius=r * 0.95, stem=min(m.stem, g.width * 0.6),
              bar=min(m.bar, g.width * 0.5))
    return inter(f, rect(g.x0, g.y0, g.x1, g.y1))


def g_bracket(m, g, side):
    f = frame(m, g.x0 if side == 'l' else g.x0 - 10, g.y0, g.x1 if side == 'r' else g.x1 + 10, g.y1, closed='tb' + side,
              stem=min(m.stem, g.width * 0.6), bar=min(m.bar, g.width * 0.45))
    return inter(f, rect(g.x0, g.y0, g.x1, g.y1))


def g_brace(m, g, side):
    w = min(m.stem * 0.9, g.width * 0.45)
    cy = (g.y0 + g.y1) / 2
    xs = g.cx - w / 2
    body = rect(xs, g.y0 + m.bar * 0.5, xs + w, g.y1 - m.bar * 0.5)
    if side == 'l':
        arms = union(rect(xs, g.y0, g.x1, g.y0 + m.bar), rect(xs, g.y1 - m.bar, g.x1, g.y1),
                     rect(g.x0, cy - m.bar / 2, xs + w, cy + m.bar / 2))
    else:
        arms = union(rect(g.x0, g.y0, xs + w, g.y0 + m.bar), rect(g.x0, g.y1 - m.bar, xs + w, g.y1),
                     rect(xs, cy - m.bar / 2, g.x1, cy + m.bar / 2))
    return union(body, arms)


def g_quote(m, g):
    w = min(m.stem * 0.8, g.width * 0.38)
    return union(rect(g.x0, g.y0, g.x0 + w, g.y1), rect(g.x1 - w, g.y0, g.x1, g.y1))


def g_apostrophe(m, g):
    return inter(diag(g.x1 - g.width * 0.35, g.y0, g.x0 + g.width * 0.35, g.y1, g.width * 0.62), rect(g.x0, g.y0, g.x1, g.y1))


def g_grave(m, g):
    return inter(diag_square(g.x0 + g.width * 0.2, g.y0 + (g.y1 - g.y0) * 0.25, g.x1 - g.width * 0.2,
                             g.y1 - (g.y1 - g.y0) * 0.25, min(m.bar, (g.y1 - g.y0) * 0.8)), rect(g.x0, g.y0, g.x1, g.y1))


def g_acute(m, g):
    return inter(diag_square(g.x1 - g.width * 0.2, g.y0 + (g.y1 - g.y0) * 0.25, g.x0 + g.width * 0.2,
                             g.y1 - (g.y1 - g.y0) * 0.25, min(m.bar, (g.y1 - g.y0) * 0.8)), rect(g.x0, g.y0, g.x1, g.y1))


def g_hash(m, g):
    w = min(m.stem, g.width * 0.22)
    s = g.width * 0.12   # the slant of the uprights
    xa, xb = g.x0 + g.width * 0.28, g.x0 + g.width * 0.66
    ups = union(diag(xa + s, g.y0, xa - s, g.y1, w), diag(xb + s, g.y0, xb - s, g.y1, w))
    h = (g.y1 - g.y0)
    return union(ups, hbar(m, g.x0 + s, g.x1, g.y0 + h * 0.33), hbar(m, g.x0, g.x1 - s, g.y0 + h * 0.68))


def g_dollar(m, g):
    s = g_S(m, Glyph(g.x0, g.x1, m.top, m.base))
    w = min(m.stem * 0.8, g.width * 0.18)
    return union(s, rect(g.cx - w / 2, g.y0, g.cx + w / 2, g.y1))


def g_percent(m, g):
    h = g.y1 - g.y0
    rw, rh = g.width * 0.36, h * 0.42
    st, br = max(m.stem * 0.6, 0.5), max(m.bar * 0.6, 0.4)
    r = min(rw, rh) * 0.45
    a = frame(m, g.x0, g.y0, g.x0 + rw, g.y0 + rh, corners='tl tr br bl', radius=r, stem=st, bar=br)
    b = frame(m, g.x1 - rw, g.y1 - rh, g.x1, g.y1, corners='tl tr br bl', radius=r, stem=st, bar=br)
    sl = inter(diag(g.x1 - m.stem * 0.5, g.y0, g.x0 + m.stem * 0.5, g.y1, m.stem * 0.8), rect(g.x0, g.y0, g.x1, g.y1))
    return union(a, b, sl)


def g_ampersand(m, g):
    e = g_E(m, Glyph(g.x0, g.x1 - g.width * 0.22, m.top, m.base))
    leg = hbar(m, g.x0 + g.width * 0.5, g.x1, m.top + m.height * 0.62)
    up = rect(g.x1 - g.width * 0.2 - m.stem, m.top + m.height * 0.62 - m.bar / 2, g.x1 - g.width * 0.2, m.base)
    return union(e, leg, inter(up, rect(g.x0, m.top, g.x1, m.base)))


def g_asterisk(m, g):
    cx, cy = g.cx, (g.y0 + g.y1) / 2
    r = min(g.width, g.y1 - g.y0) / 2
    w = min(m.bar, r * 0.55)
    arms = [diag_square(cx - r * math.sin(a), cy - r * math.cos(a), cx + r * math.sin(a), cy + r * math.cos(a), w)
            for a in (0, math.pi / 3, -math.pi / 3)]
    return inter(union(*arms), rect(g.x0, g.y0, g.x1, g.y1))


def g_question(m, g):
    """The top of a '2' (bar, right side, middle bar back to the left) on a short stem at the left, a dot under it."""
    w = m.stem
    y = m.top + m.height * 0.62
    hook = frame(m, g.x0, m.top, g.x1, y, closed='trb', corners='tr br', radius=min(m.radius, (y - m.top) * 0.5))
    return union(hook, rect(g.x0, y - m.bar, g.x0 + w, m.base - w * 1.7), rect(g.x0, m.base - w, g.x0 + w, m.base))


def g_at(m, g):
    h = g.y1 - g.y0
    outer = frame(m, g.x0, g.y0, g.x1, g.y1 - h * 0.05, corners='tl tr br bl', radius=min(m.radius * 1.3, h * 0.4),
                  stem=m.stem * 0.8, bar=m.bar * 0.8)
    outer = diff(outer, rect(g.x0 + g.width * 0.55, g.y0 + h * 0.62, g.x1 + 1, g.y1 - h * 0.05 - m.bar * 0.8 - 0.001))
    ix0, ix1 = g.x0 + g.width * 0.28, g.x1 - g.width * 0.22
    iy0, iy1 = g.y0 + h * 0.28, g.y0 + h * 0.68
    inner = frame(m, ix0, iy0, ix1, iy1, closed='tlb', corners='tl bl', radius=min(m.radius, (iy1 - iy0) * 0.45),
                  stem=m.stem * 0.8, bar=m.bar * 0.8)
    st = rect(ix1 - m.stem * 0.8, iy0, ix1, g.y0 + h * 0.66)
    return union(outer, inner, st)


def g_tilde(m, g):
    h = g.y1 - g.y0
    w = min(m.bar, h * 0.45)
    third = g.width / 3
    return union(rect(g.x0, g.y0 + h * 0.35, g.x0 + w, g.y1), rect(g.x0, g.y0, g.x0 + third * 1.6, g.y0 + w),
                 rect(g.x0 + third * 1.4, g.y1 - w, g.x1, g.y1), rect(g.x1 - w, g.y0, g.x1, g.y1 - h * 0.35),
                 rect(g.x0 + third * 1.4, g.y0, g.x0 + third * 1.4 + w, g.y1))


def g_degree(m, g):
    r = min(g.width, g.y1 - g.y0) * 0.4
    return frame(m, g.x0, g.y0, g.x1, g.y1, corners='tl tr br bl', radius=r, stem=min(m.stem * 0.7, g.width * 0.3),
                 bar=min(m.bar * 0.7, (g.y1 - g.y0) * 0.3))


def g_backquote(m, g):
    return g_grave(m, g)


def g_circled(m, g, letter):
    h = g.y1 - g.y0
    st, br = max(m.stem * 0.55, 0.45), max(m.bar * 0.55, 0.4)
    ring = frame(m, g.x0, g.y0, g.x1, g.y1, corners='tl tr br bl', radius=min(g.width, h) * 0.42, stem=st, bar=br)
    sub = Metrics(g.y0 + h * 0.27, g.y1 - h * 0.27, st, br, m.radius * 0.35)
    inner = Glyph(g.x0 + g.width * 0.33, g.x1 - g.width * 0.33, sub.top, sub.base)
    return union(ring, (g_R if letter == 'R' else g_C)(sub, inner))


def g_tm(m, g):
    h = g.y1 - g.y0
    st, br = max(m.stem * 0.55, 0.45), max(m.bar * 0.55, 0.4)
    sub = Metrics(g.y0, g.y1, st, br, 0)
    t = g_T(sub, Glyph(g.x0, g.x0 + g.width * 0.42, g.y0, g.y1))
    mm = g_M(sub, Glyph(g.x0 + g.width * 0.48, g.x1, g.y0, g.y1))
    return union(t, mm)


def g_ordm(m, g):   # Geneva's masculine ordinal: a small O over a bar
    h = g.y1 - g.y0
    return union(frame(m, g.x0, g.y0, g.x1, g.y0 + h * 0.62, corners='tl tr br bl', radius=min(g.width, h) * 0.3,
                       stem=min(m.stem * 0.7, g.width * 0.3), bar=min(m.bar * 0.7, h * 0.2)),
                 rect(g.x0, g.y1 - min(m.bar * 0.7, h * 0.2), g.x1, g.y1))


def flipped(fn):
    """A glyph turned upside down about its box (the Spanish inverted ! and ?)."""
    def build(m, g):
        mm = Metrics(m.top, m.base, m.stem, m.bar, m.radius)
        # draw upright in the same ink box, then turn about the box's centre
        up = Glyph(g.x0, g.x1, g.y0, g.y1)
        cy = g.y0 + g.y1
        mm.top, mm.base = g.y0, g.y1
        return transform(fn(mm, up), lambda x, y: (g.x0 + g.x1 - x, cy - y))
    return build


SHAPES = {
    'A': g_A, 'B': g_B, 'C': g_C, 'D': g_D, 'E': g_E, 'F': g_F, 'G': g_G, 'H': g_H, 'I': g_I, 'J': g_J, 'K': g_K,
    'L': g_L, 'M': g_M, 'N': g_N, 'O': g_O, 'P': g_P, 'Q': g_Q, 'R': g_R, 'S': g_S, 'T': g_T, 'U': g_U, 'V': g_V,
    'W': g_W, 'X': g_X, 'Y': g_Y, 'Z': g_Z,
    '0': g_0, '1': g_1, '2': g_2, '3': g_3, '4': g_4, '5': g_5, '6': g_6, '7': g_7, '8': g_8, '9': g_9,
    '.': g_period, ',': g_comma, ':': g_colon, ';': g_semicolon, '!': g_exclam, '-': g_hyphen, '_': g_underscore,
    '|': g_bar, '+': g_plus, '=': g_equal, '/': g_slash, '\\': g_backslash, '<': g_less, '>': g_greater, '^': g_caret,
    '(': lambda m, g: g_paren(m, g, 'l'), ')': lambda m, g: g_paren(m, g, 'r'),
    '[': lambda m, g: g_bracket(m, g, 'l'), ']': lambda m, g: g_bracket(m, g, 'r'),
    '{': lambda m, g: g_brace(m, g, 'l'), '}': lambda m, g: g_brace(m, g, 'r'),
    '"': g_quote, "'": g_apostrophe, '`': g_backquote, '#': g_hash, '$': g_dollar, '%': g_percent, '&': g_ampersand,
    '*': g_asterisk, '?': g_question, '@': g_at, '~': g_tilde, '°': g_degree,
    '®': lambda m, g: g_circled(m, g, 'R'), '©': lambda m, g: g_circled(m, g, 'C'), '™': g_tm, 'º': g_ordm,
    '¿': flipped(g_question), '¡': flipped(g_exclam),
}
# glyphs whose shape is drawn at the cap height (the rest fill their own ink box)
CAPS = set('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789&$?')

# accented capitals: base letter and mark
ACCENTED = {'Ä': ('A', 'diaeresis'), 'Ö': ('O', 'diaeresis'), 'Ü': ('U', 'diaeresis'), 'Ë': ('E', 'diaeresis'),
            'É': ('E', 'acute'), 'Á': ('A', 'acute'), 'Ó': ('O', 'acute'), 'Ú': ('U', 'acute'), 'È': ('E', 'grave'),
            'Ê': ('E', 'circumflex'), 'Ô': ('O', 'circumflex'), 'Û': ('U', 'circumflex'), 'Ñ': ('N', 'tilde'),
            'Ç': ('C', 'cedilla')}


def mark(m, kind, g):
    """An accent in its ink box g."""
    h = g.y1 - g.y0
    if kind == 'diaeresis':
        s = min(h, m.stem * 1.1, g.width * 0.4)
        return union(rect(g.x0, g.y1 - s, g.x0 + s, g.y1), rect(g.x1 - s, g.y1 - s, g.x1, g.y1))
    if kind == 'acute':
        return g_acute(m, g)
    if kind == 'grave':
        return g_grave(m, g)
    if kind == 'circumflex':
        return g_caret(Metrics(m.top, m.base, min(m.stem * 0.8, h * 0.6), m.bar, m.radius), g)
    if kind == 'tilde':
        return g_tilde(Metrics(m.top, m.base, m.stem, min(m.bar, h * 0.45), m.radius), g)
    if kind == 'cedilla':
        w = min(m.stem * 0.8, g.width * 0.45)
        return union(rect(g.x0 + g.width * 0.3, g.y0, g.x0 + g.width * 0.3 + w, g.y0 + h * 0.6),
                     rect(g.x0, g.y1 - min(m.bar, h * 0.35), g.x1, g.y1),
                     rect(g.x1 - w, g.y0 + h * 0.35, g.x1, g.y1))
    raise ValueError(kind)


def build(char, m, g, parts=None):
    """The contours of `char` (outline.py format) drawn with metrics m in ink box g; for an accented capital, `parts` gives the
    base letter's ink box and the mark's ([Glyph, Glyph]). None when the design has no such glyph."""
    if char in ACCENTED and parts:
        base, kind = ACCENTED[char]
        path = union(SHAPES[base](m, parts[0]), mark(m, kind, parts[1]))
    elif char in SHAPES:
        path = SHAPES[char](m, g)
    else:
        return None
    path = union(path)   # resolve overlaps; outer contours one way, holes the other
    pen = Pen()
    path.draw(pen)
    return pen.contours
