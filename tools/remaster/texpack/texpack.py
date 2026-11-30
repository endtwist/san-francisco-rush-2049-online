#!/usr/bin/env python3
"""Texture pack: match the N64 texture keys to the decoded arcade / Dreamcast textures, pick a
replacement per key, write the pack, and write review sheets. Driven by build_pack.sh.

  texpack.py match  --work WORK [--venues track1,car_00,...]   -> WORK/match/<venue>.json
  texpack.py build  --work WORK --out PACK                     -> PACK/textures/<KEY>.png + aliases.json
  texpack.py survey --work WORK                                -> WORK/survey.md (coverage tables)
  texpack.py review --work WORK --out PACK                     -> WORK/review/<venue>.png

WORK/sources is written by sources.py. The N64 side is the repository's own extracted data: the
venue texture tables tools/content/meshes/<venue>[_props]_textures.json and the texels
Rush2049-Mac/Resources/textures/<KEY>.png. Animated keys (the flipbook groups of
tools/content/meshes/<venue>_aliases.json, references/display-lists-and-textures.md "Texture
animation") are never replaced, and tools/remaster/texpack/rejects.json lists the matches turned
down by eye.
"""
import argparse, collections, json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, HERE)
MESHES = os.path.join(ROOT, 'tools', 'content', 'meshes')
N64_TEXTURES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'textures')

import numpy as np
from PIL import Image
import byname
import matcher
import screens
from sources import FRONT_END_PREFIX

ACCEPT_CC, ACCEPT_MAE = 0.90, 35.0

# N64 venue -> (Dreamcast level file, arcade TE slot holding the same course;
# references/arcade-and-dreamcast-editions.md "Editions and track slots", tools/arcade/match_n64.txt)
TRACKS = {'track1': ('TRACK1', 'TRACK1'), 'track2': ('TRACK2', 'TRACK2'), 'track3': ('TRACK3', 'TRACK3'),
          'track4': ('TRACK4', 'TRACK5'), 'track5': ('TRACK5', 'TRACK6'), 'track6': ('TRACK6', 'TRACK7')}
OTHER_LEVELS = dict([('battle%d' % i, ('DM%d' % i, None)) for i in range(1, 9)] +
                    [('stunt%d' % i, ('STUNT%d' % i, None)) for i in range(1, 5)] + [('obstacle1', ('OBSTACLE1', None))])
CARS = ['car_%02d' % i for i in range(13)]
# the menus, title, attract, Controller Pak and ONLINE screens and the HUDs (screens.py): matched against the arcade and
# Dreamcast front-end and HUD sets (sources.py FRONT_END_PREFIX)
SCREENS = 'screens'
ALL_VENUES = list(TRACKS) + CARS + list(OTHER_LEVELS) + [SCREENS]


def n64_png(key):
    """The N64 texels of a key: the resources folder's, else the screens set's (tools/content/screens/textures)."""
    p = os.path.join(N64_TEXTURES, key + '.png')
    return p if os.path.exists(p) else os.path.join(screens.TEXTURES, key + '.png')


# ------------------------------------------------------------------ inputs

def load_rgba(path):
    return np.ascontiguousarray(np.asarray(Image.open(path).convert('RGBA')))


def venue_table(venue):
    """{key: manifest row} for the venue's own and prop textures (the sky is the N64's own art)."""
    if venue == SCREENS:
        return screens.table()['textures']
    table = {}
    for part in ('', '_props'):
        p = os.path.join(MESHES, '%s%s_textures.json' % (venue, part))
        if os.path.exists(p):
            for k, row in json.load(open(p)).items():
                table.setdefault(k, row)
    return table


def animated_keys(venue):
    """Every key of a flipbook group: replacing them with one image would stop the animation.
    (uv_scroll groups keep one key; the scroll moves the tile origin, so they stay replaceable.)
    The screens set has none here: its flipbooks are mapped whole or left alone after matching (whole_flipbooks)."""
    if venue == SCREENS:
        return set()
    p = os.path.join(MESHES, '%s_aliases.json' % venue)
    out = set()
    if os.path.exists(p):
        a = json.load(open(p))
        for g in a.get('groups', {}).values():
            if g.get('kind') != 'uv_scroll':
                out.update(g.get('keys', []))
        for k, v in a.get('aliases', {}).items():
            out.update((k, v))
    return out


def rejects():
    """{KEY: "<venue>: why"}: keys whose best match was turned down by eye on the review sheets or in the
    before / after frames. A key is the same texture wherever it is used, so a reject holds in every venue."""
    p = os.path.join(HERE, 'rejects.json')
    return json.load(open(p)) if os.path.exists(p) else {}


def source_index(work):
    """{sid: row} with sid = '<origin>/<set>/<file>'."""
    out = {}
    for origin in ('arcade', 'dc'):
        p = os.path.join(work, 'sources', origin, 'index.json')
        if not os.path.exists(p):
            continue
        for set_name, rows in json.load(open(p)).items():
            for r in rows:
                out['%s/%s/%s' % (origin, set_name, r['file'])] = dict(r, origin=origin, set=set_name)
    return out


def load_sources(work, index, sets):
    """[matcher.Source] for the given (origin, set) pairs, duplicates (same texels) dropped."""
    import hashlib
    seen, out = set(), []
    for sid in sorted(index):
        r = index[sid]
        if (r['origin'], r['set']) not in sets:
            continue
        a = load_rgba(os.path.join(work, 'sources', sid))
        h = hashlib.sha1(a.tobytes()).hexdigest()
        if (r['origin'], h) in seen:
            continue
        seen.add((r['origin'], h))
        out.append(matcher.Source(sid, a))
    return out


def venue_sets(venue, index):
    """(first-pass sets, second-pass sets) for a venue: its own level / car files first, the rest after."""
    all_sets = sorted(set((r['origin'], r['set']) for r in index.values()))
    if venue == SCREENS:
        return [s for s in all_sets if s[1].startswith(FRONT_END_PREFIX)], []
    if venue in CARS:
        # the cars' own files first (Dreamcast default paint, arcade first colour), the other paints after
        first = [s for s in all_sets if (s[0] == 'dc' and s[1].startswith('CAR') and 'PJ' not in s[1]) or
                 (s[0] == 'arcade' and s[1].startswith('CAR') and s[1].endswith('_COL1'))]
        rest = [s for s in all_sets if s[1].startswith('CAR') and s not in first]
        return first, rest
    dc_set, arcade_set = TRACKS.get(venue) or OTHER_LEVELS[venue]
    first = [s for s in all_sets if s == ('dc', dc_set) or s == ('arcade', arcade_set)]
    rest = [s for s in all_sets if s not in first and not s[1].startswith('CAR') and not s[1].startswith(FRONT_END_PREFIX)]
    return first, rest


def accepted(c):
    """An image match by the thresholds; a name match (byname.py) by its own checks."""
    if c.get('by') == 'name':
        return c['ok']
    return c['cc'] >= ACCEPT_CC and c['mae'] <= ACCEPT_MAE


# ------------------------------------------------------------------ match

def cmd_match(args):
    index = source_index(args.work)
    os.makedirs(os.path.join(args.work, 'match'), exist_ok=True)
    for venue in args.venues:
        out_path = os.path.join(args.work, 'match', venue + '.json')
        if venue == SCREENS and (args.force or not os.path.exists(names_path(args.work))):
            match_screens_by_name(args.work, index)
        if os.path.exists(out_path) and not args.force:
            print('[match] %s: cached' % venue, flush=True)
            continue
        table = venue_table(venue)
        targets = {k: matcher.Target(k, load_rgba(n64_png(k))) for k in table
                   if os.path.exists(n64_png(k))}
        first, rest = venue_sets(venue, index)
        res = matcher.match_all(targets, load_sources(args.work, index, set(first)), jobs=args.jobs)
        # second pass, per origin: keys that origin did not match yet, against its other sets
        for origin in ('dc', 'arcade'):
            todo = {k: t for k, t in targets.items()
                    if not any(accepted(c) and c['source'].startswith(origin + '/') for c in res[k])}
            pool = load_sources(args.work, index, set(s for s in rest if s[0] == origin))
            if todo and pool:
                more = matcher.match_all(todo, pool, scales=matcher.SECOND_PASS_SCALES,
                                         orientations=['id', 'fy', 'fx', 'r180'], jobs=args.jobs)
                for k, cands in more.items():
                    res[k] = sorted(res[k] + cands, key=lambda c: (-(c['cc'] - c['mae'] / 255.0), c['source'],
                                                                     c['orient'], c['x'], c['y']))
        json.dump(res, open(out_path, 'w'), indent=0, sort_keys=True)
        n = sum(1 for v in res.values() if any(accepted(c) for c in v))
        print('[match] %s: %d keys, %d matched' % (venue, len(targets), n), flush=True)


def names_path(work):
    return os.path.join(work, 'match', SCREENS + '.names.json')


def match_screens_by_name(work, index):
    """WORK/match/screens.names.json: {'keys': {key: name candidate}, 'records': {"resource:record": placement}}
    (byname.py: each named N64 record placed in the same-name front-end source, the keys cut from it mapped through)."""
    cache = {}

    def load(sid):
        if sid not in cache:
            cache[sid] = load_rgba(os.path.join(work, 'sources', sid))
        return cache[sid]
    keys, records = byname.match(screens.table()['textures'], index, load, lambda k: load_rgba(n64_png(k)), FRONT_END_PREFIX)
    json.dump({'keys': keys, 'records': records}, open(names_path(work), 'w'), indent=0, sort_keys=True)
    print('[match] screens by name: %d records paired (%d accepted), %d keys (%d accepted)' % (
        len(records), sum(1 for p in records.values() if p['ok']), len(keys), sum(1 for c in keys.values() if c['ok'])),
        flush=True)


# ------------------------------------------------------------------ select

def choose(key, cands, origins=('arcade', 'dc')):
    """The replacement for a key: among the accepted candidates, the most source texels per key
    texel (the highest resolution), then the better match (cc - mae/255), then a fixed order."""
    ok = [c for c in cands if accepted(c) and c['source'].split('/')[0] in origins]
    if not ok:
        return None
    # a name match first (the record and the source are the same texture by name and by picture), then resolution
    return sorted(ok, key=lambda c: (c.get('by') != 'name', -round(c['cw'] * c['ch'], 0), -(c['cc'] - c['mae'] / 255.0),
                                     c['source'], c['orient'], c['x'], c['y']))[0]


def selections(work, venues, origins=('arcade', 'dc')):
    """{venue: {key: (candidate, reason)}} where reason is None (used) or why it is not."""
    rej = rejects()
    # a key animated in any venue stays the game's own everywhere (the same texture can be a signal frame elsewhere)
    anim = set().union(*(animated_keys(v) for v in ALL_VENUES))
    out = {}
    for venue in venues:
        p = os.path.join(work, 'match', venue + '.json')
        if not os.path.exists(p):
            continue
        res = json.load(open(p))
        res = car_filtered(work, venue, res)
        if venue == SCREENS and os.path.exists(names_path(work)):
            for k, c in json.load(open(names_path(work)))['keys'].items():
                res[k] = [c] + res.get(k, [])
        sel = {}
        for k in sorted(res):
            c = choose(k, res[k], origins)
            if c is None:
                sel[k] = (None, 'unmatched')
            elif k in rej or (n64_flat(k) and c.get('by') != 'name'):   # a flat part of a named picture goes with it
                sel[k] = (c, 'rejected')
            elif k in anim:
                sel[k] = (c, 'animated')
            elif texels(c) <= n64_texels(venue, k):
                sel[k] = (c, 'same resolution')
            else:
                sel[k] = (c, None)
        if venue == SCREENS:
            whole_flipbooks(sel)
        out[venue] = sel
    return out


def whole_flipbooks(sel):
    """The screens set's flipbooks (screens.py flipbooks()) mapped whole or not at all: a flipbook whose every frame is
    used and whose frames seen leave no gap keeps them; any other has all its frames marked 'animated' (left alone).
    Returns [(keys, mapped, why)] for the survey."""
    report = []
    for book in screens.table().get('flipbooks', []):
        keys = [k for k in book['keys'] if k in sel]
        unmatched = [k for k in keys if sel[k][1] is not None]
        if book['complete'] and not unmatched and len(keys) == len(book['keys']):
            report.append((book['keys'], True, 'every frame matched'))
            continue
        why = 'frames missing between those seen' if not book['complete'] else \
            '%d of %d frames not usable (%s)' % (len(unmatched), len(book['keys']),
                                                 ', '.join(sorted(set(sel[k][1] for k in unmatched))))
        for k in keys:
            sel[k] = (sel[k][0], 'animated')
        report.append((book['keys'], False, why))
    return report


def car_family(source):
    """'dc/CAR12PJ8/...' -> 'dc/CAR12', 'arcade/CAR5_COL2/...' -> 'arcade/CAR5': one car, any paint."""
    origin, set_name = source.split('/')[:2]
    return origin + '/' + re.match(r'CAR\d+', set_name).group(0)


def same_car_only(res):
    """A car's small textures (simple shapes, few texels) also correlate with parts of other cars: keep the candidates
    of the one source car per origin that matches the most of this car's keys, so each N64 car takes its art from
    one Dreamcast car and one arcade car."""
    votes = collections.Counter()
    for cands in res.values():
        for origin in ('dc', 'arcade'):
            c = choose(None, cands, (origin,))
            if c:
                votes[car_family(c['source'])] += 1
    best = {}
    for fam, n in votes.most_common():
        best.setdefault(fam.split('/')[0], fam)
    return {k: [c for c in cands if car_family(c['source']) in best.values()] for k, cands in res.items()}


def car_filtered(work, venue, res):
    """A car's candidates: one source car per origin (same_car_only), then the N64 paint and a stricter correlation."""
    if venue not in CARS:
        return res
    res = same_car_only(res)
    return {k: [c for c in cands if accepted(c) and c['cc'] >= CAR_MIN_CC and same_paint(work, k, c)] for k, cands in res.items()}


CAR_PAINT_TOLERANCE = 10   # mean colour difference per channel (0-255)
CAR_MIN_CC = 0.93          # cars: small, simple shapes correlate easily, so a stricter correlation


def same_paint(work, key, c):
    """Whether the replacement has the N64 texture's mean colour (each channel within CAR_PAINT_TOLERANCE over the opaque
    texels): the Dreamcast and arcade cars come in other paints (a silver N64 car matched a blue Dreamcast side panel)."""
    n64 = load_rgba(n64_png(key)).astype(np.float32)
    r = replacement_image(work, key, c)
    r = np.asarray(Image.fromarray(r, 'RGBA').resize((n64.shape[1], n64.shape[0]), Image.BOX)).astype(np.float32)
    m = n64[..., 3] > 127
    if m.sum() < 4:
        m = np.ones_like(m)
    diff = np.abs(n64[..., :3][m].mean(0) - r[..., :3][m].mean(0))
    return float(diff.max()) <= CAR_PAINT_TOLERANCE


def n64_flat(key, cache={}):
    """A (nearly) one-colour key: matched by any region of that colour, so never replaced (matcher.Target.flat)."""
    if key not in cache:
        cache[key] = matcher.Target(key, load_rgba(n64_png(key))).flat
    return cache[key]


def n64_texels(venue, key, cache={}):
    """Texels of the key's image (the decoded tile, Resources/textures/<KEY>.png)."""
    if key not in cache:
        with Image.open(n64_png(key)) as im:
            cache[key] = im.width * im.height
    return cache[key]


def texels(c):
    return c['cw'] * c['ch']


def replacement_image(work, key, c, cache={}):
    sid = c['source']
    if sid not in cache:
        cache.clear()
        cache[sid] = load_rgba(os.path.join(work, 'sources', sid))
    img = byname.recolour(matcher.extract(cache[sid], c), c.get('colour'))
    if c.get('under'):
        # a picture the N64 draws without blending (byname.DRAWN_OPAQUE): laid over the N64's see-through colour, whose
        # texels its see-through ones keep (they are drawn), so no bleed
        return byname.over_colour(img, c['under'])
    n64 = load_rgba(n64_png(key))
    src_has_alpha = (img[..., 3] < 250).any()
    n64_cut = (n64[..., 3] < 255).any()   # cut-out or translucent (water)
    if not n64_cut and src_has_alpha:
        # the N64 texture is opaque: so is its replacement (an arcade sign's see-through background stays the N64's solid one)
        img = img.copy()
        img[..., 3] = 255
    elif n64_cut and not src_has_alpha:
        # keep the N64 alpha, upsampled to the replacement's size: nearest for a cut-out (0 / 255), bilinear for translucency
        binary = np.isin(n64[..., 3], (0, 255)).all()
        a = Image.fromarray(n64[..., 3]).resize((img.shape[1], img.shape[0]), Image.NEAREST if binary else Image.BILINEAR)
        img = img.copy()
        img[..., 3] = np.asarray(a)
    if key in screens.table()['textures']:
        img = bleed_rgb(img)
    return img


def bleed_rgb(img):
    """img with every see-through texel (alpha 0) given the colour of the nearest texel that is not: the renderer filters
    the 2x images bilinearly and blends them non-premultiplied, so black there drew dark edges around the HUD's and the
    menus' cut-outs. Alpha is unchanged."""
    from scipy import ndimage
    clear = img[..., 3] == 0
    if not clear.any() or clear.all():
        return img
    _, (iy, ix) = ndimage.distance_transform_edt(clear, return_indices=True)
    out = img.copy()
    out[..., :3] = img[iy, ix, :3]
    return out


def cmd_build(args):
    sel = selections(args.work, args.venues, tuple(args.origins.split(',')))
    tex_dir = os.path.join(args.out, 'textures')
    os.makedirs(tex_dir, exist_ok=True)
    for f in os.listdir(tex_dir):   # a rebuild replaces the whole pack
        if f.endswith('.png') or f == 'aliases.json':
            os.remove(os.path.join(tex_dir, f))
    aliases, written, mapping = {}, set(), {}
    rej = rejects()
    all_anim = set().union(*(animated_keys(v) for v in ALL_VENUES))
    # one image per key wherever it is used: a key some venue leaves out (animated, rejected) is left out everywhere; else
    # the best of the venues' choices (each venue matched against its own sources first), by the same order as choose()
    per_key = collections.defaultdict(list)
    for venue in sorted(sel):
        for k, (c, why) in sel[venue].items():
            per_key[k].append((venue, c, why))
    for k in sorted(per_key):
        uses = per_key[k]
        if any(why in ('animated', 'rejected') for _, _, why in uses):
            continue
        ok = [(venue, c) for venue, c, why in uses if why is None]
        if not ok:
            continue
        venue, c = sorted(ok, key=lambda vc: (-vc[1]['cw'] * vc[1]['ch'], -(vc[1]['cc'] - vc[1]['mae'] / 255.0),
                                               vc[1]['source'], vc[1]['orient'], vc[0]))[0]
        Image.fromarray(replacement_image(args.work, k, c), 'RGBA').save(os.path.join(tex_dir, k + '.png'))
        written.add(k)
        mapping[k] = dict(venue=venue, **c)
        # the smaller N64 mip tiles of this texture sample the same image in their own texel space
        for v, _, _ in uses:
            for mk in venue_table(v).get(k, {}).get('mips') or []:
                if mk and mk != k and mk not in all_anim and mk not in rej:
                    aliases.setdefault(mk, k + '.png')
    for mk in list(aliases):
        if mk in written:
            del aliases[mk]
    json.dump(dict(sorted(aliases.items())), open(os.path.join(tex_dir, 'aliases.json'), 'w'), indent=1)
    json.dump(mapping, open(os.path.join(args.out, 'mapping.json'), 'w'), indent=1, sort_keys=True)
    with open(os.path.join(args.out, 'README.txt'), 'w') as f:
        f.write('Rush 2049 texture pack, built locally by tools/remaster/build_pack.sh from your own\n'
                'arcade / Dreamcast disc images. Derived from those discs: do not distribute it.\n'
                'textures/<KEY>.png replace the N64 textures with that key; textures/aliases.json maps the\n'
                'smaller mip tiles to the same images. mapping.json says where each image came from.\n')
    print('[build] %s: %d textures, %d mip aliases' % (args.out, len(written), len(aliases)), flush=True)


# ------------------------------------------------------------------ survey


def cmd_survey(args):
    index = source_index(args.work)
    lines = ['# Texture pack coverage', '',
             'Accepted match: correlation >= %.2f and mean RGB error <= %.0f. "higher res" = the source crop has '
             'more texels than the N64 key. "fills" = DC matches for keys the arcade did not match. Animated keys '
             '(flipbooks), rejected matches and matches at the N64 resolution are counted as matched here but left out of the '
             'pack ("used in pack" = higher res, not animated, not rejected). Cars count only candidates from the one source car '
             'per origin that matches the most keys, with the N64 paint and a correlation of 0.93 or more.' %
             (ACCEPT_CC, ACCEPT_MAE), '',
             '| venue | N64 keys | arcade | arcade higher res | DC | DC higher res | DC fills | combined | combined higher res | used in pack | animated | rejected |',
             '|---|---|---|---|---|---|---|---|---|---|---|---|']
    total = collections.Counter()
    sel_all = selections(args.work, args.venues)
    for venue in args.venues:
        p = os.path.join(args.work, 'match', venue + '.json')
        if not os.path.exists(p):
            continue
        res = car_filtered(args.work, venue, json.load(open(p)))
        row = collections.Counter(keys=len(res))
        for k, cands in res.items():
            a = choose(k, cands, ('arcade',)); d = choose(k, cands, ('dc',)); b = choose(k, cands)
            n64 = n64_texels(venue, k)
            row['arcade'] += a is not None; row['arcade_hi'] += bool(a and texels(a) > n64)
            row['dc'] += d is not None; row['dc_hi'] += bool(d and texels(d) > n64)
            row['dc_fill'] += bool(d and not a)
            row['both'] += b is not None; row['both_hi'] += bool(b and texels(b) > n64)
            c, why = sel_all[venue][k]
            row['used'] += why is None; row['anim'] += why == 'animated'; row['rej'] += why == 'rejected'
        total.update(row)
        lines.append(fmt_row(venue, row))
    lines.append(fmt_row('**all**', total))
    # source sizes
    lines += ['', '## Source texture sizes', '', '| set | textures | median size | max size | mean texels |', '|---|---|---|---|---|']
    by = collections.defaultdict(list)
    for r in index.values():
        by['%s %s' % (r['origin'], r['set'])].append((r['w'], r['h']))
    for venue in args.venues:
        t = venue_table(venue)
        by['n64 ' + venue] = [(r['w'], r['h']) for r in t.values()]
    for name in sorted(by):
        s = by[name]
        if not s:
            continue
        area = sorted(w * h for w, h in s)
        med = sorted(s, key=lambda x: x[0] * x[1])[len(s) // 2]
        mx = max(s, key=lambda x: x[0] * x[1])
        lines.append('| %s | %d | %dx%d | %dx%d | %.0f |' % (name, len(s), med[0], med[1], mx[0], mx[1], sum(area) / len(area)))
    open(os.path.join(args.work, 'survey.md'), 'w').write('\n'.join(lines) + '\n')
    print('\n'.join(lines[:len(args.venues) + 8]))


def fmt_row(name, r):
    k = max(1, r['keys'])
    pct = lambda n: '%d (%d%%)' % (n, round(100 * n / k))
    return '| %s | %d | %s | %s | %s | %s | %s | %s | %s | %s | %d | %d |' % (
        name, r['keys'], pct(r['arcade']), pct(r['arcade_hi']), pct(r['dc']), pct(r['dc_hi']), pct(r['dc_fill']),
        pct(r['both']), pct(r['both_hi']), pct(r['used']), r['anim'], r['rej'])


# ------------------------------------------------------------------ review sheets

def on_checker(img, cell=8):
    w, h = img.size
    yy, xx = np.mgrid[0:h, 0:w]
    board = np.where(((yy // cell + xx // cell) & 1)[..., None] == 1, (200, 60, 200), (90, 20, 90)).astype(np.uint8)
    bg = Image.fromarray(np.dstack([board, np.full((h, w), 255, np.uint8)]), 'RGBA')
    return Image.alpha_composite(bg, img).convert('RGB')


def cmd_review(args):
    from PIL import ImageDraw
    sel = selections(args.work, args.venues)
    out_dir = os.path.join(args.work, 'review')
    os.makedirs(out_dir, exist_ok=True)
    C = 150
    for venue, s in sel.items():
        rows = [(k, c, why) for k, (c, why) in sorted(s.items()) if c is not None and why is None]   # what the pack uses
        if not rows:
            continue
        cols = 5
        per_page = cols * 6
        for page in range(0, len(rows), per_page):
            chunk = rows[page:page + per_page]
            nrows = (len(chunk) + cols - 1) // cols
            S = Image.new('RGB', (cols * (2 * C + 8), nrows * (C + 26)), (24, 24, 30))
            dr = ImageDraw.Draw(S)
            for i, (k, c, why) in enumerate(chunk):
                gx, gy = (i % cols) * (2 * C + 8), (i // cols) * (C + 26)
                n = Image.open(n64_png(k)).convert('RGBA').resize((C, C), Image.NEAREST)
                r = Image.fromarray(replacement_image(args.work, k, c), 'RGBA').resize((C, C), Image.BILINEAR)
                S.paste(on_checker(n), (gx, gy))   # transparent texels show the checker
                S.paste(on_checker(r), (gx + C + 2, gy))
                tag = why or ('%dx%d' % (c['cw'], c['ch']))
                col = (255, 120, 120) if why else (220, 220, 220)
                dr.text((gx, gy + C + 1), '%s %s' % (k, tag), fill=col)
                src = c['source'].split('/')[0] + ':' + c['source'].split('/')[-1][4:18]
                if c.get('by') == 'name':   # record and key correlation, colour error, recoloured or not
                    dr.text((gx, gy + C + 12), 'name %s r%.2f k%.2f %.0f%s %s' % (
                        src, c['record_cc'], c['cc'], c['mae'], ' fit' if c.get('colour') else '', c['orient']), fill=col)
                else:
                    dr.text((gx, gy + C + 12), '%s %.2f %.0f %s' % (src, c['cc'], c['mae'], c['orient']), fill=col)
            S.save(os.path.join(out_dir, '%s_%02d.png' % (venue, page // per_page)))
        print('[review] %s: %d sheets' % (venue, (len(rows) + per_page - 1) // per_page), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('cmd', choices=['match', 'build', 'survey', 'review'])
    ap.add_argument('--work', required=True)
    ap.add_argument('--out')
    ap.add_argument('--venues', default=','.join(ALL_VENUES))
    ap.add_argument('--origins', default='arcade,dc', help='build: which sources may supply images')
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--force', action='store_true')
    args = ap.parse_args()
    args.venues = [v for v in args.venues.split(',') if v]
    {'match': cmd_match, 'build': cmd_build, 'survey': cmd_survey, 'review': cmd_review}[args.cmd](args)


if __name__ == '__main__':
    main()
