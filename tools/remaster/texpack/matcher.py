"""Find each N64 texture key inside the arcade and Dreamcast source textures.

A key's image (the texels the game decodes, Rush2049-Mac/Resources/textures/<KEY>.png) is looked for
in every source texture under the 8 orientations of the square (the N64 stores rows bottom-up, so
most matches are vertical flips), at uniform scales including non-integer ones, as the whole source
image (resized to the key's size on each axis independently) or as a sub-rectangle of it.

The search orients the small key image rather than the source, and scales the source down with area
averaging: cv2.matchTemplate (TM_CCOEFF_NORMED over RGB) at every scale. A candidate is scored by that
correlation and by the mean absolute RGB error of the matched texels (both over the key's opaque
texels). The same inputs always give the same candidates in the same order: sources are visited in
sorted order and ties break on (source id, orientation, scale, x, y).
"""
import os
import numpy as np
import cv2

# 8 orientations of the square, each a sequence of steps applied to an (h, w, c) array:
# 'T' transpose, 'X' mirror left-right, 'Y' mirror top-bottom.
ORIENTATIONS = {'id': '', 'fx': 'X', 'fy': 'Y', 'r180': 'XY', 'T': 'T', 'Tfx': 'TX', 'Tfy': 'TY', 'Tr180': 'TXY'}
ORIENTATION_ORDER = ['id', 'fy', 'fx', 'r180', 'T', 'Tfx', 'Tfy', 'Tr180']

# Uniform scales tried for sub-rectangles (source texels per key texel).
SUB_SCALES = (1.0, 4 / 3, 1.5, 2.0, 8 / 3, 3.0, 4.0, 6.0, 8.0)
SECOND_PASS_SCALES = (1.0, 2.0, 4.0)
MIN_CORRELATION_KEPT = 0.85


def apply_steps(a, steps):
    for s in steps:
        if s == 'T': a = a.transpose(1, 0, 2)
        elif s == 'X': a = a[:, ::-1]
        elif s == 'Y': a = a[::-1]
    return np.ascontiguousarray(a)


def orient(a, name):
    return apply_steps(a, ORIENTATIONS[name])


def unorient(a, name):
    """Inverse of orient(): every step is its own inverse, applied in reverse order."""
    return apply_steps(a, ORIENTATIONS[name][::-1])


class Target:
    """One N64 key: its RGBA texels and the mask of texels that count."""
    __slots__ = ('key', 'rgba', 'w', 'h', 'mask', 'flat')

    def __init__(self, key, rgba):
        self.key = key
        self.rgba = rgba
        self.h, self.w = rgba.shape[:2]
        opaque = rgba[..., 3] > 127
        self.mask = opaque if opaque.sum() >= 8 else np.ones_like(opaque)
        # (nearly) one colour: any source region of that colour would match it
        self.flat = float(rgba[..., :3][self.mask].std(axis=0).mean()) < 4.0


class Source:
    """One source texture and its area-downscaled copies, scale -> uint8 RGB."""
    __slots__ = ('sid', 'rgba', 'w', 'h', 'scaled')

    def __init__(self, sid, rgba):
        self.sid = sid
        self.rgba = rgba
        self.h, self.w = rgba.shape[:2]
        self.scaled = {}

    def at_scale(self, s):
        if s not in self.scaled:
            if s == 1.0:
                self.scaled[s] = np.ascontiguousarray(self.rgba[..., :3])
            else:
                w, h = int(round(self.w / s)), int(round(self.h / s))
                self.scaled[s] = cv2.resize(np.ascontiguousarray(self.rgba[..., :3]), (max(1, w), max(1, h)),
                                            interpolation=cv2.INTER_AREA) if w >= 4 and h >= 4 else None
        return self.scaled[s]


def masked_error(key_rgb, src_rgb, mask):
    return float(np.abs(key_rgb.astype(np.float32) - src_rgb.astype(np.float32))[mask].mean())


def candidate(score, mae, sid, o, sx, sy, x, y, kind, w, h):
    """A match: the key equals unorient(source[y:y+h*sy, x:x+w*sx] resampled, o).
    x, y, the crop origin, are in source texels; w, h are the ORIENTED key's size."""
    return dict(cc=round(score, 4), mae=round(mae, 2), source=sid, orient=o, sx=round(sx, 4), sy=round(sy, 4),
                x=int(x), y=int(y), cw=int(round(w * sx)), ch=int(round(h * sy)), kind=kind)


def match_target(t, sources, scales=SUB_SCALES, orientations=ORIENTATION_ORDER, keep=4):
    """All candidates for one key above MIN_CORRELATION_KEPT, best first (by cc - mae/255)."""
    if t.flat:
        return []
    out = []
    for o in orientations:
        k = orient(t.rgba, o)
        kh, kw = k.shape[:2]
        k_rgb = np.ascontiguousarray(k[..., :3])
        k_mask = orient(t.mask[..., None], o)[..., 0]
        for src in sources:
            # whole source resized to the key (independent scale per axis, never upscaled)
            if src.w >= kw and src.h >= kh and (src.w, src.h) != (kw, kh):
                r = cv2.resize(np.ascontiguousarray(src.rgba[..., :3]), (kw, kh), interpolation=cv2.INTER_AREA)
                cc = float(cv2.matchTemplate(r, k_rgb, cv2.TM_CCOEFF_NORMED)[0, 0])
                if cc >= MIN_CORRELATION_KEPT:
                    out.append(candidate(cc, masked_error(k_rgb, r, k_mask), src.sid, o, src.w / kw, src.h / kh,
                                         0, 0, 'full', kw, kh))
            for s in scales:
                D = src.at_scale(s)
                if D is None or D.shape[0] < kh or D.shape[1] < kw:
                    continue
                full = D.shape[0] == kh and D.shape[1] == kw
                if full and s != 1.0:
                    continue   # the whole-image case above covers it at exact ratios
                cc_map = cv2.matchTemplate(D, k_rgb, cv2.TM_CCOEFF_NORMED)
                _, cc, _, (x, y) = cv2.minMaxLoc(cc_map)
                if not np.isfinite(cc) or cc < MIN_CORRELATION_KEPT:
                    continue
                sub = D[y:y + kh, x:x + kw]
                # the crop in source texels: scaled copy texel (x, y) covers source [x*sx, (x+1)*sx)
                sx, sy = src.w / D.shape[1], src.h / D.shape[0]
                out.append(candidate(cc, masked_error(k_rgb, sub, k_mask), src.sid, o, sx, sy,
                                     round(x * sx), round(y * sy), 'full' if full else 'sub', kw, kh))
    out.sort(key=lambda c: (-(c['cc'] - c['mae'] / 255.0), c['source'], c['orient'], c['sx'], c['x'], c['y']))
    # best per source and orientation only, so a repeated pattern does not fill the list;
    # at most `keep` per origin (arcade, dc) so each origin's best survives for the coverage tables
    seen, per_origin, best = set(), {}, []
    for c in out:
        origin = c['source'].split('/')[0]
        if (c['source'], c['orient']) in seen or per_origin.get(origin, 0) >= keep:
            continue
        seen.add((c['source'], c['orient']))
        per_origin[origin] = per_origin.get(origin, 0) + 1
        best.append(c)
    return best


# ------------------------------------------------------------------ parallel driver
_POOL = {}


def _work(args):
    key, scales, orientations, keep = args
    t = _POOL['targets'][key]
    return key, match_target(t, _POOL['sources'], scales, orientations, keep)


def match_all(targets, sources, scales=SUB_SCALES, orientations=ORIENTATION_ORDER, keep=4, jobs=None):
    """targets: {key: Target}; sources: [Source] -> {key: [candidates]} (deterministic)."""
    import multiprocessing as mp
    sources = sorted(sources, key=lambda s: s.sid)
    _POOL['targets'], _POOL['sources'] = targets, sources
    keys = sorted(targets)
    jobs = jobs or max(1, min(8, (os.cpu_count() or 2) - 2))
    cv2.setNumThreads(1)
    if jobs == 1 or len(keys) < 4:
        res = dict(_work((k, scales, orientations, keep)) for k in keys)
    else:
        ctx = mp.get_context('fork')
        with ctx.Pool(jobs) as p:
            res = dict(p.imap_unordered(_work, [(k, scales, orientations, keep) for k in keys], chunksize=2))
    return {k: res[k] for k in keys}


def extract(source_rgba, c):
    """The replacement image for a candidate: the source crop, oriented back to the key's frame."""
    crop = source_rgba[c['y']:c['y'] + c['ch'], c['x']:c['x'] + c['cw']]
    return unorient(np.ascontiguousarray(crop), c['orient'])
