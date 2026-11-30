"""The screens set matched by name: each N64 texture record (n64res) paired with the Dreamcast and arcade textures of the
same name, its place in them found and checked by image, and every screens key cut from that record mapped through it.

The Dreamcast port keeps the N64's texture names (BUTTON, CIRCSTART, EXP01-30, DPIC1, ...), mostly at 2x or 4x, often
stretched to a power-of-two size, sometimes as one picture where the N64 has two pieces (BACKGROUND_A and _B are the
Dreamcast BACKGROUND, which also holds BACKGROUND2). For each record:
  - candidates: the front-end sources (sources.py FRONT_END_PREFIX sets) of the same name, else of its stem
    (n64res.stem), else ALIASES;
  - place(): under the 8 orientations, the whole source stretched to the record or the record found at a uniform scale
    (SCALES and the source's own size ratios), by correlation of luminance (masked TM_CCOEFF_NORMED) over the record's
    opaque texels and, for pictures held in their alpha (smoke, glows), over luminance times alpha;
  - accepted where that correlation is >= RECORD_MIN_CC and the colours agree (mean RGB error <= texpack.ACCEPT_MAE),
    or agree after an affine colour fit (residual <= COLOUR_FIT_MAX_ERROR: the replacement is then recoloured to the
    N64's colours, as the Dreamcast's other paint of the same picture);
  - each key cut from the record (its row['n64'] x, y) becomes the matching part of the source, checked again on its
    own: correlation >= KEY_MIN_CC where the key has any structure, colour error <= texpack.ACCEPT_MAE.
Image-only matches (matcher.py) keep their own thresholds; a name match is preferred where both exist.
"""
import json, os, re

import numpy as np
import cv2

import matcher
import n64res

SCALES = (1.0, 1.5, 2.0, 3.0, 4.0, 8.0)
SMOOTH_SIGMA = 1.0
# vertical over horizontal scale tried besides 1: the N64's full-screen pictures are 220 lines of the 240-line art
ASPECTS = (1.0, 240 / 220)
RECORD_MIN_CC = 0.80
KEY_MIN_CC = 0.50
STRUCTURE_MIN_STD = 4.0      # luminance spread below which a key is one colour: checked by colour only
COLOUR_FIT_MAX_ERROR = 15.0
ACCEPT_MAE = 35.0
# records (or pieces taken together, Pieces) whose same-name match was turned down by eye; {"resource:NAME": why}
RECORD_REJECTS = {
    '64:ELAPSEBG': 'see-through inside where the N64 timer frame is opaque black',
    '64:ELAPSEBG2': 'see-through inside where the N64 timer frame is opaque black',
    '64:SPEEDBG': 'see-through inside where the N64 speed frame is opaque black',
    '64:SPEEDBG2': 'see-through inside where the N64 speed frame is opaque black',
    '64:MAPDOT': 'numbered circles where the N64 has plain colour bars',
    '54:MIDWAY': 'the Dreamcast logo is softer and sits lower (HOME ENTERTAINMENT cut off at the bottom of the N64 piece); '
                 'two strips of the swoosh also differ in colour',
}
# pictures the N64 draws without blending, whose see-through texels show their own colour: the menu backgrounds' circuit
# lines and map outlines are see-through texels of one grey. The Dreamcast keeps those lines see-through (graded alpha
# over a dark colour) and draws something light under them; here its texels are laid over the N64's see-through colour,
# the lines come out grey as on the N64, and only the texels that stay mostly see-through are see-through.
DRAWN_OPAQUE = {'54:BACKGROUND', '54:BACKGROUND2'}
# Dreamcast names for N64 records the Dreamcast renamed (still checked by image)
ALIASES = {'2PLR_LOGO': ['MULTI_LOGO'], '3PLR_LOGO': ['MULTI_LOGO'],
           'BCOIN_BLUE': ['BATTLECOIN'], 'BCOIN_GREEN': ['BATTLECOIN'], 'BCOIN_RED': ['BATTLECOIN'],
           'BCOIN_YELLOW': ['BATTLECOIN']}


def luminance(rgb):
    rgb = rgb.astype(np.float32)
    return rgb[..., 0] * 0.299 + rgb[..., 1] * 0.587 + rgb[..., 2] * 0.114


def features(rgba):
    """[(kind, feature image, mask)]: 'lum' luminance over the opaque texels; where some texels are see-through also
    'lum*alpha', luminance times alpha over all texels (a picture held in its alpha: smoke, glows), and 'lum-all',
    luminance over all texels (a picture the game draws without blending, whose palette's alpha bits are not used:
    the menu backgrounds)."""
    lum = luminance(rgba[..., :3])
    opaque = rgba[..., 3] > 127
    out = []
    if opaque.sum() >= 8:
        out.append(('lum', lum, opaque.astype(np.float32)))
    if not opaque.all():
        out.append(('lum*alpha', lum * (rgba[..., 3].astype(np.float32) / 255.0), np.ones_like(lum)))
        out.append(('lum-all', lum, np.ones_like(lum)))
    return out


def source_feature(kind, D):
    lum = luminance(D[..., :3])
    return (lum * (D[..., 3] / 255.0) if kind == 'lum*alpha' else lum).astype(np.float32)


def smooth(feature):
    """A texel's worth of blur: lines one texel wide on the N64 and redrawn finer on the Dreamcast still line up."""
    return cv2.GaussianBlur(feature, (0, 0), SMOOTH_SIGMA)


def correlation(src_feature, record_feature, mask):
    """(cc, x, y): the best masked normalised correlation of the record in the (scaled) source, both smoothed."""
    src_feature, record_feature = smooth(src_feature), smooth(record_feature)
    if src_feature.shape == record_feature.shape:
        cc = cv2.matchTemplate(src_feature, record_feature, cv2.TM_CCOEFF_NORMED, mask=mask)[0, 0]
        return (float(cc), 0, 0) if np.isfinite(cc) and cc <= 1.0001 else (-1.0, 0, 0)
    ccm = cv2.matchTemplate(src_feature, record_feature, cv2.TM_CCOEFF_NORMED, mask=mask)
    ccm[~np.isfinite(ccm) | (ccm > 1.0001)] = -1   # a flat source window divides by ~0
    _, cc, _, (x, y) = cv2.minMaxLoc(ccm)
    return float(cc), int(x), int(y)


def scaled_source(src, w, h):
    return cv2.resize(np.ascontiguousarray(src).astype(np.float32), (w, h), interpolation=cv2.INTER_AREA)


def place(record, src, transform=None):
    """The best placement of record (h, w, 4) in src (H, W, 4): {orient, sx, sy, x, y, cw, ch, cc, kind} in source
    texels (matcher.extract's convention: record == orient back of the crop resampled), or None. transform, when
    given, (orient, kind, sx, sy) fixes all but the offset (the frames of one animation share it)."""
    best = None
    for o in ([transform[0]] if transform else matcher.ORIENTATION_ORDER):
        r = matcher.orient(record, o)
        h, w = r.shape[:2]
        feats = [(kind, f, m) for kind, f, m in features(r) if f[m > 0].std() >= STRUCTURE_MIN_STD / 2]
        if not feats:
            continue
        shapes = []
        if (src.shape[1], src.shape[0]) != (w, h):
            shapes.append(('full', src.shape[1] / w, src.shape[0] / h))
        for s in sorted(set(SCALES) | {src.shape[1] / w, src.shape[0] / h}):
            for aspect in ASPECTS:
                shapes.append(('sub', s, round(s * aspect, 4)))
        if transform:
            shapes = [tuple(transform[1:])]
        for kind, sx, sy in shapes:
            W, H = (w, h) if kind == 'full' else (int(round(src.shape[1] / sx)), int(round(src.shape[0] / sy)))
            if W < w or H < h:
                continue
            D = scaled_source(src, W, H)
            for feature, f, m in feats:
                cc, x, y = correlation(source_feature(feature, D), f.astype(np.float32), m)
                c = dict(orient=o, sx=round(sx, 4), sy=round(sy, 4), x=int(round(x * sx)), y=int(round(y * sy)),
                         cw=int(round(w * sx)), ch=int(round(h * sy)), cc=round(cc, 4), kind=kind, feature=feature)
                if best is None or (c['cc'], -c['cw'] * c['ch']) > (best['cc'], -best['cw'] * best['ch']):
                    best = c
    return best


def resampled_crop(src, c, w, h):
    """The candidate's crop of src oriented back to the target frame and resampled to w x h (area averaging)."""
    crop = matcher.extract(src, c)
    return cv2.resize(np.ascontiguousarray(crop), (w, h), interpolation=cv2.INTER_AREA)


def colour_check(n64, replacement):
    """(mean RGB error, None) when the colours agree as they are, else (residual, 3x4 matrix) of the affine colour fit
    replacement -> n64 over the N64's opaque texels; the caller compares the error with its limit."""
    mask = n64[..., 3] > 127
    if mask.sum() < 8:
        mask = np.ones(mask.shape, bool)
    a = replacement[..., :3][mask].astype(np.float64)
    b = n64[..., :3][mask].astype(np.float64)
    mae = float(np.abs(a - b).mean())
    if mae <= ACCEPT_MAE:
        return mae, None
    A = np.c_[a, np.ones(len(a))]
    M, *_ = np.linalg.lstsq(A, b, rcond=None)
    return float(np.abs(A @ M - b).mean()), M.T.round(4).tolist()


def see_through_colour(rgba):
    """The N64's colour of its see-through texels (their median), or None when it has none."""
    clear = rgba[..., 3] == 0
    if not clear.any():
        return None
    return [int(v) for v in np.median(rgba[..., :3][clear], axis=0)]


def over_colour(img, under):
    """img laid over the colour `under` (its RGB blended by its alpha); alpha 0 where img stays mostly see-through
    (alpha < 128), else 255. Without `under`, img unchanged."""
    if not under:
        return img
    a = img[..., 3:4].astype(np.float32) / 255.0
    out = img.copy()
    out[..., :3] = np.clip(img[..., :3] * a + np.asarray(under, np.float32) * (1 - a), 0, 255).round().astype(np.uint8)
    out[..., 3] = np.where(img[..., 3] < 128, 0, 255)
    return out


def opaque(rgba):
    out = rgba.copy()
    out[..., 3] = 255
    return out


def recolour(img, matrix):
    """img (h, w, 4) with its RGB through the 3x4 affine colour matrix (alpha unchanged)."""
    if not matrix:
        return img
    M = np.asarray(matrix, np.float64)
    rgb = img[..., :3].reshape(-1, 3).astype(np.float64)
    out = img.copy()
    out[..., :3] = np.clip(np.c_[rgb, np.ones(len(rgb))] @ M.T, 0, 255).round().astype(np.uint8).reshape(img.shape[:2] + (3,))
    return out


def source_names(index, prefix):
    """{NAME: [sid]} of the front-end source textures."""
    out = {}
    for sid, r in sorted(index.items()):
        if r['set'].startswith(prefix):
            out.setdefault(r['name'].upper(), []).append(sid)
    return out


def candidates_for(name, by_name):
    """The sources of the record's name, else of its stem (a picture's pieces: NAME_A, NAME2_B, or NAME2 for the pieces
    together), else of its ALIASES."""
    for n in (name, n64res.stem(name), n64res.stem(name + '_A')):
        if n in by_name:
            return by_name[n]
    return [sid for alias in ALIASES.get(name, []) for sid in by_name.get(alias, [])]


class Pieces:
    """The pieces of one wide N64 picture (n64res.stem: NAME_A, NAME_B, ... of one height) side by side, as the game
    draws them, placed as one record: the Dreamcast holds the picture whole."""

    def __init__(self, pieces, draw_params):
        self.pieces = pieces
        self.resource, self.name = pieces[0].resource, re.sub(r'_[AB]$', '', pieces[0].name)
        self.h = pieces[0].h
        self.w = sum(p.w for p in pieces)
        self.offsets = np.cumsum([0] + [p.w for p in pieces[:-1]]).tolist()
        self.draw_params = draw_params

    def rgba(self, params=None):
        return np.concatenate([p.rgba(self.draw_params.get((p.resource, p.name))) for p in self.pieces], axis=1)


def piece_groups(records):
    """[[records]]: the records that are pieces of one picture (same resource and stem, same height, names _A, _B...)
    grouped, every other record alone."""
    groups = {}
    for r in records:
        groups.setdefault((r.resource, re.sub(r'_[AB]$', '', r.name)), []).append(r)
    out = []
    for _, g in sorted(groups.items()):
        g.sort(key=lambda r: r.name)
        if len(g) > 1 and len(set(r.h for r in g)) == 1:
            out.append(g)
        else:
            out += [[r] for r in g]
    return out


def piece_placement(whole, offset, piece):
    """A piece's placement from the placement of the whole picture (identity or flips only)."""
    p = dict(whole)
    x, y, w, h, _, _ = oriented_rect(offset, 0, piece.w, piece.h, whole['record_w'], whole['record_h'], whole['orient'])
    p.update(x=int(round(whole['x'] + x * whole['sx'])), y=int(round(whole['y'] + y * whole['sy'])),
             cw=int(round(w * whole['sx'])), ch=int(round(h * whole['sy'])), pieces_of=whole['name'])
    return p


def record_placements(records, by_name, load, draw_params=None):
    """{(resource, record): {'source', placement..., 'colour_error', 'colour', 'ok', 'why'}} for every record with a
    same-name source: the best-correlated source and place, judged by RECORD_MIN_CC and the colours. Pieces of one
    picture are placed together (Pieces)."""
    draw_params = draw_params or {}
    out = {}
    animation_frames = {(res, f) for res, frames in n64res.animations().values() for f in frames}
    records = [r for r in records if (r.resource, r.name) not in animation_frames] + \
        [r for r in records if (r.resource, r.name) in animation_frames]
    for group in piece_groups(records):
        if len(group) == 1:
            out.update(place_record(group[0], group[0].rgba(draw_params.get((group[0].resource, group[0].name))),
                                    by_name, load))
            continue
        whole = Pieces(group, draw_params)
        if '%d:%s' % (whole.resource, whole.name) in DRAWN_OPAQUE:
            rgba = whole.rgba()
            under = see_through_colour(rgba)
            placed = place_record(whole, opaque(rgba), by_name, lambda sid: over_colour(load(sid), under))
            placed = {k: dict(p, under=under) for k, p in placed.items()}
            for offset, piece in zip(whole.offsets, group):
                p = placed.get((whole.resource, whole.name), {})
                out[(piece.resource, piece.name)] = piece_placement(dict(p, record_w=whole.w, record_h=whole.h,
                                                                         name=whole.name), offset, piece) \
                    if 'orient' in p else p
            continue
        if not candidates_for(whole.name, by_name) or any(p.name in by_name for p in group):
            # the source keeps the pieces apart too (RUSH_SPLASH_A, _B): each on its own
            for piece in group:
                out.update(place_record(piece, piece.rgba(draw_params.get((piece.resource, piece.name))), by_name, load))
            continue
        placed = place_record(whole, whole.rgba(), by_name, load)[(whole.resource, whole.name)]
        for offset, piece in zip(whole.offsets, group):
            if 'orient' in placed:
                out[(piece.resource, piece.name)] = piece_placement(dict(placed, record_w=whole.w, record_h=whole.h,
                                                                         name=whole.name), offset, piece)
            else:
                out[(piece.resource, piece.name)] = placed
    for resource, frames in n64res.animations().values():
        same_transform(out, resource, frames, records, by_name, load, draw_params)
    return out


def same_transform(out, resource, frames, records, by_name, load, draw_params):
    """The frames of one animation in one transform: those placed otherwise than most of them are placed again with
    the most common orientation and scale (a frame with little structure can correlate better turned round)."""
    placed = [(f, out[(resource, f)]) for f in frames if 'orient' in out.get((resource, f), {})]
    if len(placed) < 2:
        return
    votes = {}
    for _, p in placed:
        t = (p['orient'], p['kind'], p['sx'], p['sy'])
        votes[t] = votes.get(t, 0) + 1
    common = sorted(votes.items(), key=lambda tv: (-tv[1], tv[0]))[0][0]
    by_key = {(r.resource, r.name): r for r in records}
    for f, p in placed:
        if (p['orient'], p['kind'], p['sx'], p['sy']) != common and (resource, f) in by_key:
            rec = by_key[(resource, f)]
            out.update(place_record(rec, rec.rgba(draw_params.get((resource, f))), by_name, load, common))


def place_record(rec, rgba, by_name, load, transform=None):
    """{(resource, name): placement} of one record (or Pieces) in its best same-name source."""
    out = {}
    sids = candidates_for(rec.name, by_name)
    if not sids:
        return out
    best = None
    for sid in sorted(sids):
        p = place(rgba, load(sid), transform)
        if p and (best is None or p['cc'] > best['cc']):
            best = dict(p, source=sid)
    if best is None:
        out[(rec.resource, rec.name)] = dict(ok=False, why='nothing to correlate (one colour)', source=sids[0])
        return out
    crop = resampled_crop(load(best['source']), best, rec.w, rec.h)
    err, matrix = colour_check(rgba, crop)
    best.update(colour_error=round(err, 2), colour=matrix)
    if '%d:%s' % (rec.resource, rec.name) in RECORD_REJECTS:
        best.update(ok=False, why='rejected by eye: ' + RECORD_REJECTS['%d:%s' % (rec.resource, rec.name)])
    elif best['cc'] < RECORD_MIN_CC:
        best.update(ok=False, why='picture differs (cc %.2f)' % best['cc'])
    elif err > (COLOUR_FIT_MAX_ERROR if matrix else ACCEPT_MAE):
        best.update(ok=False, why='colours differ (error %.0f after a colour fit)' % err)
    else:
        best.update(ok=True, why=None)
    out[(rec.resource, rec.name)] = best
    return out


def oriented_rect(x, y, w, h, W, H, orient):
    """The rectangle (x, y, w, h) of a W x H image after matcher.orient(image, orient): (x, y, w, h, W, H)."""
    for step in matcher.ORIENTATIONS[orient]:
        if step == 'T':
            x, y, w, h, W, H = y, x, h, w, H, W
        elif step == 'X':
            x = W - x - w
        elif step == 'Y':
            y = H - y - h
    return x, y, w, h, W, H


def key_candidate(placement, rec, n64_name, key_rgba, src):
    """The candidate for one key cut from rec at n64_name (x, y): the placement's crop of the key's rectangle, with its
    own check. Same fields as matcher's candidates plus by='name', ok, why, record_cc, colour."""
    kh, kw = key_rgba.shape[:2]
    ox, oy, ow, oh, _, _ = oriented_rect(n64_name['x'], n64_name['y'], kw, kh, rec.w, rec.h, placement['orient'])
    sx, sy = placement['sx'], placement['sy']
    c = dict(source=placement['source'], orient=placement['orient'], sx=sx, sy=sy,
             x=int(round(placement['x'] + ox * sx)), y=int(round(placement['y'] + oy * sy)),
             cw=max(1, int(round(ow * sx))), ch=max(1, int(round(oh * sy))), kind='name', by='name',
             record='%d:%s' % (rec.resource, rec.name), record_cc=placement['cc'], colour=placement.get('colour'),
             pieces_of=placement.get('pieces_of'), palette=n64_name.get('palette', 'own'))
    if c['x'] + c['cw'] > src.shape[1] or c['y'] + c['ch'] > src.shape[0]:
        c.update(cc=0.0, mae=255.0, ok=False, why='outside the source')
        return c
    crop = recolour(resampled_crop(src, c, kw, kh), c['colour'])
    # the key compared by each feature its texels allow (luminance, luminance times alpha, luminance of all texels: a
    # background drawn without blending has see-through texels in its palette); the best one counts
    structured, cc = False, 1.0
    for kind, k_f, m in features(key_rgba):
        mask = m > 0
        if k_f[mask].std() < STRUCTURE_MIN_STD:
            continue
        k_f, c_f = smooth(k_f.astype(np.float32)), smooth(source_feature(kind, crop.astype(np.float32)))
        kind_cc = float(np.corrcoef(k_f[mask], c_f[mask])[0, 1]) if c_f[mask].std() > 0 else 0.0
        cc = kind_cc if not structured else max(cc, kind_cc)
        structured = True
    opaque = key_rgba[..., 3] > 127
    if opaque.sum() < 8:
        opaque = np.ones(opaque.shape, bool)
    mae = float(np.abs(key_rgba[..., :3][opaque].astype(np.float32) - crop[..., :3][opaque].astype(np.float32)).mean())
    c.update(cc=round(cc, 4), mae=round(mae, 2))
    if not placement['ok']:
        c.update(ok=False, why=placement['why'])
    elif structured and cc < KEY_MIN_CC:
        c.update(ok=False, why='this part differs (cc %.2f)' % cc)
    elif mae > ACCEPT_MAE:
        c.update(ok=False, why='this part\'s colours differ (error %.0f)' % mae)
    else:
        c.update(ok=True, why=None)
    return c


def match(table_rows, index, load, key_rgba, prefix):
    """{key: name candidate} for every named key of the screens table whose record has a same-name source, and the
    record placements {"resource:record": placement} for the survey."""
    by_name = source_names(index, prefix)
    draw_params = {}
    for k, r in sorted(table_rows.items()):
        if 'n64' in r:
            draw_params.setdefault((r['n64']['resource'], r['n64']['record']), r['params'])
    recs = [n64res.find_record(res, name) for res, name in sorted(draw_params)]
    placements = record_placements([r for r in recs if r], by_name, load, draw_params)
    out = {}
    for k, row in sorted(table_rows.items()):
        n = row.get('n64')
        if not n or (n['resource'], n['record']) not in placements:
            continue
        p = placements[(n['resource'], n['record'])]
        if 'orient' not in p:
            continue
        src, key = load(p['source']), key_rgba(k)
        if p.get('under'):
            src, key = over_colour(src, p['under']), opaque(key)
        out[k] = key_candidate(p, n64res.find_record(n['resource'], n['record']), n, key, src)
        if p.get('under'):
            out[k]['under'] = p['under']
    whole_pictures(out)
    return out, {'%d:%s' % rk: p for rk, p in sorted(placements.items())}


def whole_pictures(candidates):
    """One picture, one decision: the keys cut from one record (or from the pieces placed together) are all used or
    none, as the frames of a flipbook: a part that differs (the emblem of BACKGROUND2) would leave a patchwork of N64
    and Dreamcast strips. Marks every key of such a picture not ok."""
    by_picture = {}
    for k, c in candidates.items():
        by_picture.setdefault((c['source'], c.get('pieces_of') or c['record'], c.get('palette')), []).append(k)
    for keys in by_picture.values():
        failing = [k for k in keys if not candidates[k]['ok']]
        if failing and len(failing) < len(keys):
            why = 'another part of this picture differs (%s)' % candidates[failing[0]]['why']
            for k in keys:
                if candidates[k]['ok']:
                    candidates[k].update(ok=False, why=why)
