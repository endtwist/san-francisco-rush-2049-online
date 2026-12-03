#!/usr/bin/env python3
"""Multi-channel signed distance fields of glyph outlines (outline.py contours), after Chlumsky's msdfgen: the edges are
coloured so that at every corner the two edges share only one of the red, green and blue channels, each channel holds the
signed pseudo-distance to the nearest edge of its colours, and the median of the three, sampled with a bilinear filter, keeps
the corners sharp at any magnification. Alpha holds the true signed distance (an MTSDF).

  field(contours, width, height, scale, origin, distance_range) -> (height, width, 4) float, 0.5 on the outline, more inside

Distances are in outline units; a texel's value is 0.5 + distance / distance_range (clamped to 0..1). Inside and outside are
the nonzero winding of the contours (outline.orient gives outer contours one direction and holes the other); a texel whose
median disagrees with that is given the true distance in all three channels (msdfgen's error correction, simplified), so a
clash between colours never shows as a hole or a speck.
"""
import math

import numpy as np

import outline

RED, GREEN, BLUE = 1, 2, 4
WHITE, CYAN, MAGENTA, YELLOW = 7, 6, 5, 3
CORNER_CROSS = math.sin(3.0)     # msdfgen's default angle threshold (3 rad): any turn of more than about 8 degrees is a corner
CUBIC_PIECES = 24                # a cubic edge is measured as this many chords


class Edge:
    """One segment of a contour: its points along it (a line: two; a cubic: CUBIC_PIECES + 1), its start and end
    directions, its colour."""

    def __init__(self, p0, seg):
        if seg[0] == 'L':
            self.pts = np.array([p0, seg[1]], float)
            self.d0 = self.d1 = np.array(outline.unit(outline.sub(seg[1], p0)))
        else:
            self.pts = outline.cubic_points(p0, seg[1], seg[2], seg[3], CUBIC_PIECES)
            self.d0 = np.array(outline.unit(first_direction(p0, seg[1], seg[2], seg[3])))
            self.d1 = -np.array(outline.unit(first_direction(seg[3], seg[2], seg[1], p0)))
        self.color = WHITE


def first_direction(p, a, b, c):
    for q in (a, b, c):
        if outline.length(outline.sub(q, p)) > 1e-9:
            return outline.sub(q, p)
    return (1.0, 0.0)


def split_edges(edges):
    """A contour of fewer than three edges, its edges cut in thirds (a one-corner contour needs three colours)."""
    out = []
    for e in edges:
        k = len(e.pts) - 1
        if k == 1:
            a, b = e.pts
            for t in range(3):
                f = Edge.__new__(Edge)
                f.pts = np.array([a + (b - a) * t / 3, a + (b - a) * (t + 1) / 3])
                f.d0 = f.d1 = e.d0
                f.color = WHITE
                out.append(f)
        else:
            third = k // 3
            for t in range(3):
                f = Edge.__new__(Edge)
                f.pts = e.pts[t * third:(t + 1) * third + 1] if t < 2 else e.pts[2 * third:]
                d = f.pts[1] - f.pts[0]
                f.d0 = d / (np.hypot(*d) or 1)
                d = f.pts[-1] - f.pts[-2]
                f.d1 = d / (np.hypot(*d) or 1)
                f.color = WHITE
                out.append(f)
    return out


def is_corner(a, b):
    return float(np.dot(a, b)) <= 0 or abs(float(a[0] * b[1] - a[1] * b[0])) > CORNER_CROSS


class Seed:
    def __init__(self):
        self.v = 0


def switch_color(color, seed, banned=0):
    combined = color & banned
    if combined in (RED, GREEN, BLUE):
        return combined ^ WHITE
    if color in (0, WHITE):
        start = (CYAN, MAGENTA, YELLOW)
        c = start[seed.v % 3]
        seed.v //= 3
        return c
    shifted = color << (1 + (seed.v & 1))
    seed.v >>= 1
    return (shifted | shifted >> 3) & WHITE


def symmetrical_trichotomy(position, n):
    return int(3 + 2.875 * position / (n - 1) - 1.4375 + 0.5) - 3


def color_edges(contour_edges):
    """msdfgen's edgeColoringSimple (seed 0) on each contour's edges, in place."""
    seed = Seed()
    for edges in contour_edges:
        corners = [i for i in range(len(edges)) if is_corner(edges[i - 1].d1, edges[i].d0)]
        color = WHITE
        if not corners:
            color = switch_color(color, seed)
            for e in edges:
                e.color = color
        elif len(corners) == 1:
            color = switch_color(color, seed)
            c0 = color
            color = switch_color(color, seed)
            colors = (c0, WHITE, color)
            m = len(edges)
            corner = corners[0]
            for i in range(m):
                edges[(corner + i) % m].color = colors[1 + symmetrical_trichotomy(i, m)]
        else:
            spline, start, m = 0, corners[0], len(edges)
            color = switch_color(color, seed)
            initial = color
            for i in range(m):
                index = (start + i) % m
                if spline + 1 < len(corners) and corners[spline + 1] == index:
                    spline += 1
                    color = switch_color(color, seed, initial if spline == len(corners) - 1 else 0)
                edges[index].color = color


def edge_distance(e, P):
    """For points P (N, 2): the signed true distance to edge e (positive on the right of its direction, which is the inside
    of a clockwise-on-screen contour), the orthogonality of the nearest point (|cos| of the angle between the edge and the
    way to the point; the tie-break at shared corners) and the signed pseudo-distance (beyond an end, the distance to the
    line the edge leaves or arrives along)."""
    A, B = e.pts[:-1], e.pts[1:]
    D = B - A
    L2 = np.maximum((D ** 2).sum(1), 1e-18)
    rel = P[:, None, :] - A[None, :, :]
    t = (rel * D[None]).sum(2) / L2[None]
    tc = np.clip(t, 0, 1)
    Q = A[None] + tc[..., None] * D[None]
    dist = np.hypot(P[:, None, 0] - Q[..., 0], P[:, None, 1] - Q[..., 1])
    k = dist.argmin(1)
    rows = np.arange(len(P))
    dmin = dist[rows, k]
    Dk = D[k]
    rk = rel[rows, k]
    cr = Dk[:, 0] * rk[:, 1] - Dk[:, 1] * rk[:, 0]
    # y down: a point on the right of the direction has cross > 0
    sign = np.where(cr >= 0, 1.0, -1.0)
    # at a chord joint the cross of either chord may be ~0; use the way to the point against the joint normal
    true_d = sign * dmin
    dirk = Dk / np.sqrt(L2[k])[:, None]
    to_p = P - Q[rows, k]
    n = np.hypot(*to_p.T)
    ortho = np.where(n > 1e-12, np.abs((dirk * to_p).sum(1)) / np.maximum(n, 1e-12), 0.0)
    pseudo = true_d.copy()
    first, last = (k == 0) & (t[rows, k] < 0), (k == len(D) - 1) & (t[rows, k] > 1)
    for mask, origin, d, before in ((first, e.pts[0], e.d0, True), (last, e.pts[-1], e.d1, False)):
        if mask.any():
            aq = P[mask] - origin
            along = aq @ d
            ok = (along < 0) if before else (along > 0)
            perp = d[0] * aq[:, 1] - d[1] * aq[:, 0]
            idx = np.nonzero(mask)[0][ok]
            better = np.abs(perp[ok]) <= np.abs(pseudo[idx])
            pseudo[idx[better]] = perp[ok][better]
    return true_d, ortho, pseudo


def winding(contours, P):
    """Nonzero winding (bool) of points P."""
    w = np.zeros(len(P), np.int32)
    for c in contours:
        poly = outline.flatten(c, 0.02)
        x0, y0 = poly[:, 0], poly[:, 1]
        x1, y1 = np.roll(x0, -1), np.roll(y0, -1)
        px, py = P[:, 0:1], P[:, 1:2]
        up = (y0 <= py) & (y1 > py)
        down = (y0 > py) & (y1 <= py)
        side = (x1 - x0) * (py - y0) - (px - x0) * (y1 - y0)
        w += np.sum(up & (side > 0), 1) - np.sum(down & (side < 0), 1)
    return w != 0


def field(contours, width, height, scale, origin=(0.0, 0.0), distance_range=1.0):
    """The MTSDF (height, width, 4), values 0..1, of contours on a grid of `scale` texels per unit whose texel (0, 0) has its
    top-left corner at `origin`."""
    xs = origin[0] + (np.arange(width) + 0.5) / scale
    ys = origin[1] + (np.arange(height) + 0.5) / scale
    X, Y = np.meshgrid(xs, ys)
    P = np.stack([X.ravel(), Y.ravel()], 1)
    N = len(P)
    far = 1e9
    out = np.zeros((N, 4))
    if not contours:
        out[:] = 0.0
        return out.reshape(height, width, 4)
    contour_edges = []
    for c in contours:
        edges = [Edge(outline.start_of(c, i), s) for i, s in enumerate(c)]
        if len(edges) < 3:
            edges = split_edges(edges)
        contour_edges.append(edges)
    color_edges(contour_edges)
    best = {ch: (np.full(N, far), np.full(N, 2.0), np.full(N, far)) for ch in (RED, GREEN, BLUE)}
    true_best = np.full(N, far)
    true_abs = np.full(N, far)
    for edges in contour_edges:
        for e in edges:
            td, ortho, pseudo = edge_distance(e, P)
            ad = np.abs(td)
            closer = ad < true_abs
            true_abs = np.where(closer, ad, true_abs)
            for ch in (RED, GREEN, BLUE):
                if not e.color & ch:
                    continue
                babs, bortho, bpseudo = best[ch]
                better = (ad < babs - 1e-9) | ((np.abs(ad - babs) <= 1e-9) & (ortho < bortho))
                best[ch] = (np.where(better, ad, babs), np.where(better, ortho, bortho), np.where(better, pseudo, bpseudo))
    ins = winding(contours, P)
    true_d = np.where(ins, true_abs, -true_abs)
    # the pseudo-distances' signs are the edges' (right of the direction = inside for clockwise outer contours)
    chans = [best[ch][2] for ch in (RED, GREEN, BLUE)]
    chans = [np.where(c >= far / 2, -far, c) for c in chans]
    med = np.median(np.stack(chans, 1), 1)
    wrong = (med > 0) != ins
    for i in range(3):
        chans[i] = np.where(wrong, true_d, chans[i])
    for i, c in enumerate(chans + [true_d]):
        out[:, i] = np.clip(0.5 + c / distance_range, 0, 1)
    return out.reshape(height, width, 4)


def render(mtsdf, out_w, out_h, distance_range_texels):
    """What a renderer draws from a field: the field bilinearly sampled at out_w x out_h pixels over the same area, the
    median of its colours made coverage with a one-pixel ramp (screen pixel range: distance_range_texels * out / field size).
    For review sheets and tests."""
    h, w = mtsdf.shape[:2]
    ys = (np.arange(out_h) + 0.5) * h / out_h - 0.5
    xs = (np.arange(out_w) + 0.5) * w / out_w - 0.5
    y0 = np.clip(np.floor(ys).astype(int), 0, h - 1)
    x0 = np.clip(np.floor(xs).astype(int), 0, w - 1)
    y1, x1 = np.clip(y0 + 1, 0, h - 1), np.clip(x0 + 1, 0, w - 1)
    fy, fx = np.clip(ys - np.floor(ys), 0, 1)[:, None, None], np.clip(xs - np.floor(xs), 0, 1)[None, :, None]
    s = (mtsdf[y0][:, x0] * (1 - fy) * (1 - fx) + mtsdf[y0][:, x1] * (1 - fy) * fx
         + mtsdf[y1][:, x0] * fy * (1 - fx) + mtsdf[y1][:, x1] * fy * fx)
    med = np.median(s[..., :3], -1)
    px_range = max(distance_range_texels * out_w / w, 1.0)
    return np.clip((med - 0.5) * px_range + 0.5, 0, 1)
