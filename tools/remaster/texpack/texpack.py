#!/usr/bin/env python3
"""Texture pack: match the N64 texture keys to the decoded arcade / Dreamcast textures, pick a
replacement per key, write the pack, and write review sheets. Driven by build_pack.sh.

  texpack.py match  --work WORK [--venues track1,car_00,...]   -> WORK/match/<venue>.json
  texpack.py build  --work WORK --out PACK                     -> PACK/textures/<KEY>.png + aliases.json
  texpack.py survey --work WORK                                -> WORK/survey.md (coverage tables)
  texpack.py review --work WORK --out PACK                     -> WORK/review/<venue>.png
  texpack.py area   --work WORK --area DIR [--pack PACK]       -> WORK/area.md (screen area per key, pack status)

WORK/sources is written by sources.py. The N64 side is the repository's own extracted data: the
venue texture tables tools/content/meshes/<venue>[_props]_textures.json and the texels
Rush2049-Mac/Resources/textures/<KEY>.png. With --dc, each key's Dreamcast texture is first found through the
geometry both versions share (geometry.py; WORK/match/<venue>.geometry.json), and that match comes first; the
image matcher covers the rest and cross-checks it. Animated keys (the flipbook groups of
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
import geometry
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
    before / after frames. A key is the same texture wherever it is used, so a reject holds in every venue. A reason
    starting "geometry:" turns down only the key's geometry match (geometry.py); its image matches still count."""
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


# Structure matches (matcher.match_structure: luminance only, per-axis scales, wrapping crops, recoloured to the N64
# colours): the luminance correlation and the mean RGB error left after the colour fit.
STRUCTURE_CC, STRUCTURE_FIT_MAE = 0.90, 12.0


def accepted_structure(c):
    return c['cc'] >= STRUCTURE_CC and c['fit_mae'] <= STRUCTURE_FIT_MAE


def choose_structure(cands, origins=('arcade', 'dc')):
    """The structure replacement for a key: like choose(), among the accepted structure candidates."""
    ok = [c for c in cands if accepted_structure(c) and c['source'].split('/')[0] in origins]
    if not ok:
        return None
    return sorted(ok, key=lambda c: (-round(c['cw'] * c['ch'], 0), -(c['cc'] - c['fit_mae'] / 255.0),
                                     c['source'], c['orient'], c['x'], c['y']))[0]


# Same-resolution matches are used where the N64 texture is a 16-colour (CI4) image and the source has at least
# DEPTH_RATIO times its colours (the 16-bit art without the palette's banding), with a closer match than ACCEPT_*.
DEPTH_MAX_N64_COLOURS, DEPTH_RATIO, DEPTH_CC, DEPTH_MAE = 16, 4, 0.93, 20.0


def colour_count(rgba):
    return len(np.unique(rgba[..., :3].reshape(-1, 3), axis=0))


def more_colour_depth(work, key, c):
    """Whether a same-resolution colour match is used for its colour depth (DEPTH_*)."""
    if c['kind'] == 'structure' or c['cc'] < DEPTH_CC or c['mae'] > DEPTH_MAE:
        return False
    n = colour_count(load_rgba(os.path.join(N64_TEXTURES, key + '.png')))
    return n <= DEPTH_MAX_N64_COLOURS and colour_count(replacement_image(work, key, c)) >= DEPTH_RATIO * n


def structure_results(work, venue):
    p = os.path.join(work, 'match', venue + '.structure.json')
    return json.load(open(p)) if os.path.exists(p) else {}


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
    if args.dc:
        dc_index = json.load(open(os.path.join(args.work, 'sources', 'dc', 'index.json')))
        for venue in args.venues:
            if venue in TRACKS or venue in OTHER_LEVELS:
                match_geometry(args, venue, dc_index)
    for venue in args.venues:
        if venue not in TRACKS and venue not in OTHER_LEVELS:
            continue   # cars: small painted parts, the colour search with the paint check only
        out_path = os.path.join(args.work, 'match', venue + '.structure.json')
        if os.path.exists(out_path) and not args.force:
            print('[match] %s structure: cached' % venue, flush=True)
            continue
        res = json.load(open(os.path.join(args.work, 'match', venue + '.json')))
        geo = geometry_results(args.work, venue)
        # keys without a geometry match or a higher-resolution colour match, against the venue's own level files
        todo = {}
        for k in sorted(res):
            c = choose(k, res[k])
            if c is not None and texels(c) > n64_texels(venue, k):
                continue
            if geo.get(k) and accepted_geometry(geo[k]) and texels(geo[k]) > n64_texels(venue, k):
                continue
            t = matcher.Target(k, load_rgba(os.path.join(N64_TEXTURES, k + '.png')))
            if not t.flat:
                todo[k] = t
        first, _ = venue_sets(venue, index)
        pool = [matcher.StructureSource(s.sid, s.rgba) for s in load_sources(args.work, index, set(first))]
        found = matcher.match_all(todo, pool, scales=matcher.STRUCTURE_SCALES, jobs=args.jobs,
                                  search=matcher.match_structure) if todo and pool else {}
        json.dump(found, open(out_path, 'w'), indent=0, sort_keys=True)
        n = sum(1 for v in found.values() if any(accepted_structure(c) for c in v))
        print('[match] %s structure: %d keys searched, %d matched' % (venue, len(todo), n), flush=True)


def match_geometry(args, venue, dc_index):
    """WORK/match/<venue>.geometry.json: each key's Dreamcast texture found through the shared geometry (geometry.py),
    its offset settled and its replacement cross-checked with the image, recoloured to the N64 mean colour where the
    colours differ (mean RGB error > ACCEPT_MAE)."""
    out_path = os.path.join(args.work, 'match', venue + '.geometry.json')
    if os.path.exists(out_path) and not args.force:
        print('[match] %s geometry: cached' % venue, flush=True)
        return
    import sources
    dc_set = (TRACKS.get(venue) or OTHER_LEVELS[venue])[0]
    rows = dc_index.get(dc_set)
    blob = sources.dc_level_blob(args.dc, rows[0]['build'], dc_set) if rows else None
    if blob is None:
        print('[match] %s geometry: no Dreamcast %s' % (venue, dc_set), flush=True)
        return
    worlds = sources.dc_level_blob(args.dc, rows[0]['build'], dc_set + 'WORLDS')
    files = geometry.dc_txhd_files(blob, rows)
    found, unpaired = geometry.match_venue(venue, blob, lambda i: 'dc/%s/%s' % (dc_set, files[i]) if i in files else None,
                                           n64_size, worlds)
    for k in sorted(found):
        c = found[k]
        if c is None or not os.path.exists(os.path.join(N64_TEXTURES, k + '.png')):
            found[k] = None
            continue
        n64 = load_rgba(os.path.join(N64_TEXTURES, k + '.png'))
        src = load_rgba(os.path.join(args.work, 'sources', c['source']))
        geometry.refine(c, n64, src, c['offsets_voted'])
        if c['mae'] > ACCEPT_MAE:
            geometry.colour_transfer(c, n64, src)
    json.dump(dict(matches=found, unpaired_objects=dict(sorted(unpaired.items()))), open(out_path, 'w'), indent=0,
              sort_keys=True)
    n = sum(1 for c in found.values() if c and accepted_geometry(c))
    print('[match] %s geometry: %d keys, %d mapped, %d accepted' % (venue, len(found), sum(1 for c in found.values() if c), n),
          flush=True)


def n64_size(key, cache={}):
    if key not in cache:
        with Image.open(os.path.join(N64_TEXTURES, key + '.png')) as im:
            cache[key] = im.size
    return cache[key]


# Geometry matches (geometry.py): accepted when at least GEOMETRY_SUPPORT of the key's triangle area voted for the
# texture and map. The image cross-check (lum_cc) does not gate them: organic textures (grass, dirt) and the redrawn
# Dreamcast roads correlate poorly with the N64 picture while being the same surface's art. Sky keys (the N64 sky
# tables) are used only where the picture is the same (lum_cc >= GEOMETRY_SKY_CC).
GEOMETRY_SUPPORT, GEOMETRY_SKY_CC = 0.5, 0.5


def accepted_geometry(c):
    """Enough of the key's triangles agree, and no axis has fewer texels than the N64 image."""
    return c['support'] >= GEOMETRY_SUPPORT and min(c['sx'], c['sy']) >= 1


def geometry_results(work, venue):
    p = os.path.join(work, 'match', venue + '.geometry.json')
    return json.load(open(p))['matches'] if os.path.exists(p) else {}


def sky_keys(venue):
    p = os.path.join(MESHES, venue + '_sky_textures.json')
    return set(json.load(open(p))) if os.path.exists(p) else set()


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
        structure = structure_results(work, venue)
        geo = geometry_results(work, venue) if 'dc' in origins else {}
        sky = sky_keys(venue)
        if venue == SCREENS and os.path.exists(names_path(work)):
            for k, c in json.load(open(names_path(work)))['keys'].items():
                res[k] = [c] + res.get(k, [])
        sel = {}
        for k in sorted(set(res) | set(g for g, c in geo.items() if c and g in sky)):
            gc = geo.get(k)
            if rej.get(k, '').startswith('geometry:'):
                gc = None   # the geometry match was turned down; the image matches still count
            if gc and accepted_geometry(gc) and texels(gc) > n64_texels(venue, k) and \
                    (k not in sky or (gc.get('lum_cc') or 0) >= GEOMETRY_SKY_CC):
                c = gc   # the Dreamcast art of the same faces
            else:
                c = choose(k, res.get(k, []), origins)
            if c is not None and c['kind'] == 'geometry':
                pass
            elif c is None or texels(c) <= n64_texels(venue, k):
                # no higher-resolution colour match: a structure match (recoloured art) may have one
                sc = choose_structure(structure.get(k, []), origins)
                if sc is not None and texels(sc) > n64_texels(venue, k):
                    c = sc
            if c is None:
                sel[k] = (None, 'unmatched')
            elif (k in rej and not rej[k].startswith('geometry:')) or (n64_flat(k) and c.get('by') != 'name'):
                # a turned-down geometry match leaves the image matches; a flat part of a named picture goes with it
                sel[k] = (c, 'rejected')
            elif k in anim:
                sel[k] = (c, 'animated')
            elif texels(c) <= n64_texels(venue, k) and (venue in CARS or c['kind'] == 'geometry' or
                                                         not more_colour_depth(work, k, c)):
                sel[k] = (c, 'same resolution')
            elif texels(c) <= n64_texels(venue, k):
                sel[k] = (dict(c, colour_depth=True), None)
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
    n64 = load_rgba(n64_png(key))
    if c.get('kind') == 'geometry':
        img = geometry.extract(cache[sid], c, (n64.shape[1], n64.shape[0]))
    else:
        img = byname.recolour(matcher.extract(cache[sid], c), c.get('colour'))
    if c.get('under'):
        # a picture the N64 draws without blending (byname.DRAWN_OPAQUE): laid over the N64's see-through colour, whose
        # texels its see-through ones keep (they are drawn), so no bleed
        return byname.over_colour(img, c['under'])
    src_has_alpha = (img[..., 3] < 250).any()
    n64_cut = (n64[..., 3] < 255).any()   # cut-out or translucent (water)
    if not n64_cut and src_has_alpha:
        # the N64 texture is opaque: so is its replacement (an arcade sign's see-through background stays the N64's solid one).
        # The colour a see-through texel stores is never shown on the disc and can be anything (CONS128_01's magenta), so those
        # texels take the colour of the nearest texel that is shown, or the N64 texels where none is.
        img = opaque_over_hidden(img, n64)
    elif n64_cut and not src_has_alpha:
        # keep the N64 alpha, upsampled to the replacement's size: nearest for a cut-out (0 / 255), bilinear for translucency
        binary = np.isin(n64[..., 3], (0, 255)).all()
        a = Image.fromarray(n64[..., 3]).resize((img.shape[1], img.shape[0]), Image.NEAREST if binary else Image.BILINEAR)
        img = img.copy()
        img[..., 3] = np.asarray(a)
    if key in screens.table()['textures']:
        img = bleed_rgb(img)
    return img


# a source texel with less alpha than this is see-through on the disc: its stored colour is not the picture's
SHOWN_ALPHA = 128


def opaque_over_hidden(img, n64):
    """img made opaque for an opaque N64 key: the texels the source shows (alpha >= SHOWN_ALPHA) keep their colour, the
    see-through ones take the nearest shown texel's colour (all see-through: the N64 texels, upsampled)."""
    from scipy import ndimage
    hidden = img[..., 3] < SHOWN_ALPHA
    out = img.copy()
    if hidden.all():
        up = Image.fromarray(n64).resize((img.shape[1], img.shape[0]), Image.BILINEAR)
        out[..., :3] = np.asarray(up)[..., :3]
    elif hidden.any():
        _, (iy, ix) = ndimage.distance_transform_edt(hidden, return_indices=True)
        out[..., :3] = img[iy, ix, :3]
    out[..., 3] = 255
    return out


def hidden_colour_texels(img, n64):
    """Texels whose stored colour an opaque N64 key would have shown before opaque_over_hidden (0: the key is not affected)."""
    if (n64[..., 3] < 255).any():
        return 0
    return int((img[..., 3] < SHOWN_ALPHA).sum())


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
        venue, c = sorted(ok, key=lambda vc: (vc[1]['kind'] != 'geometry', -vc[1]['cw'] * vc[1]['ch'],
                                               -(vc[1]['cc'] - vc[1]['mae'] / 255.0),
                                               vc[1]['source'], vc[1]['orient'], vc[0]))[0]
        Image.fromarray(replacement_image(args.work, k, c), 'RGBA').save(os.path.join(tex_dir, k + '.png'))
        written.add(k)
        mapping[k] = dict(venue=venue, **c)
        # the smaller N64 mip tiles of this texture sample the same image in their own texel space
        for v, _, _ in uses:
            for mk in geometry.texture_tables(v).get(k, {}).get('mips') or []:
                if mk and mk != k and mk not in all_anim and not (mk in rej and not rej[mk].startswith('geometry:')):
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
             'pack ("used in pack" = higher res, or the same resolution with more colour depth (a 16-colour N64 image), not animated, not rejected; '
             'with structure matches (luminance, recoloured to the N64 colours) where no colour match has a higher resolution). Cars count only candidates from the one source car '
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
                tag = why or ('%dx%d%s' % (c['cw'], c['ch'], ' recoloured' if c['kind'] == 'structure' else
                                            ' colour depth' if c.get('colour_depth') else ''))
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


# ------------------------------------------------------------------ screen area

def read_area(path):
    """A RUSH_TEXAREA table (Rush2049-Mac RenderHLE/RHLETextureArea.swift) -> (frames, cells per frame, [(key, visible, drawn)])."""
    frames, cells, rows = 0, 1, []
    for line in open(path):
        f = line.split()
        if line.startswith('#'):
            frames, cells = int(f[2]), int(f[4])
        elif f and f[0] != 'key':
            rows.append((f[0], int(f[1]), int(f[2])))
    return frames, cells, rows


def pack_keys(pack):
    """Keys a built pack replaces: textures/<KEY>.png and the mip tiles of textures/aliases.json."""
    d = os.path.join(pack, 'textures')
    keys = set(f[:-4] for f in os.listdir(d) if f.endswith('.png'))
    p = os.path.join(d, 'aliases.json')
    if os.path.exists(p):
        keys.update(json.load(open(p)))
    return keys


def texture_owners(cache={}):
    """{key: [table names]} over every tools/content/meshes/*_textures.json (sky, cars, frontend ...)."""
    if not cache:
        for f in sorted(os.listdir(MESHES)):
            if f.endswith('_textures.json'):
                for k in json.load(open(os.path.join(MESHES, f))):
                    cache.setdefault(k, []).append(f[:-len('_textures.json')])
    return cache


def key_status(work, venue, key, sel, in_pack, mip_of):
    """Why a key is or is not replaced: 'replaced', 'replaced (mip of KEY)', 'same resolution', 'rejected', 'animated',
    'flat', 'unmatched (best cc 0.87)', 'untextured', 'not a venue texture'."""
    if key == '0000000000000000':
        return 'untextured'
    if key in in_pack:
        return 'replaced' if key not in mip_of else 'replaced (mip of %s)' % mip_of[key]
    top = mip_of.get(key, key)
    if top not in sel:
        owners = texture_owners().get(top)
        return 'not a venue texture (%s)' % ', '.join(owners[:3]) if owners else 'not in any texture table'
    c, why = sel[top]
    if why == 'rejected' and n64_flat(top):
        return 'flat'
    if why == 'unmatched':
        res = json.load(open(os.path.join(work, 'match', venue + '.json'))).get(top, [])
        return 'unmatched (best cc %.2f mae %.0f)' % (res[0]['cc'], res[0]['mae']) if res else 'unmatched (no cc >= %.2f)' % matcher.MIN_CORRELATION_KEPT
    if why is None:
        return 'matched, not in this pack'
    return why + ('' if top == key else ' (mip of %s)' % top)


def cmd_area(args):
    """Screen coverage: per track, the share of visible 3D pixels whose texture the pack replaces, and the top keys."""
    sel_all = selections(args.work, args.venues)
    in_pack = pack_keys(args.pack) if args.pack else set()
    lines = ['# Screen area by texture key', '',
             'From RUSH_TEXAREA tables (%s): visible = share of the 3D pixels of all frames that the key holds when the frame is done '
             '(depth tested; HUD rectangles not counted). Pack: %s.' % (args.area, args.pack or 'none'), '',
             '"venue textures" leaves out the sky (the N64\'s own art), the cars, untextured triangles, and textures in no venue '
             'table (shadows, effects, menu screens).', '',
             '| venue | frames | replaced, all 3D pixels | replaced, venue textures | venue textures, share of 3D pixels | replaced keys / keys seen |',
             '|---|---|---|---|---|---|']
    detail = []
    for venue in args.venues:
        p = os.path.join(args.area, '%s%s.tsv' % (args.prefix, venue))
        if not os.path.exists(p) or venue not in sel_all:
            continue
        frames, cells, rows = read_area(p)
        total = sum(v for _, v, _ in rows) or 1
        mip_of = {}
        for k, row in venue_table(venue).items():
            for mk in row.get('mips') or []:
                if mk and mk != k:
                    mip_of.setdefault(mk, k)
        status = {k: key_status(args.work, venue, k, sel_all[venue], in_pack, mip_of) for k, _, _ in rows}
        rep = sum(v for k, v, _ in rows if status[k].startswith('replaced'))
        own = sum(v for k, v, _ in rows if not status[k].startswith(('not ', 'untextured'))) or 1
        lines.append('| %s | %d | %.1f%% | %.1f%% | %.1f%% | %d / %d |' % (
            venue, frames, 100.0 * rep / total, 100.0 * rep / own, 100.0 * own / total,
            sum(status[k].startswith('replaced') for k, _, _ in rows), len(rows)))
        detail += ['', '## %s' % venue, '', '| # | key | size | visible | drawn | status |', '|---|---|---|---|---|---|']
        for i, (k, v, d) in enumerate(rows[:args.top]):
            size = 'x'.join(map(str, Image.open(os.path.join(N64_TEXTURES, k + '.png')).size)) \
                if os.path.exists(os.path.join(N64_TEXTURES, k + '.png')) else '-'
            detail.append('| %d | %s | %s | %.1f%% | %.1f%% | %s |' % (i + 1, k, size, 100.0 * v / total, 100.0 * d / total, status[k]))
    out = os.path.join(args.work, args.report)
    open(out, 'w').write('\n'.join(lines + detail) + '\n')
    print('\n'.join(lines))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('cmd', choices=['match', 'build', 'survey', 'review', 'area'])
    ap.add_argument('--work', required=True)
    ap.add_argument('--out')
    ap.add_argument('--venues', default=','.join(ALL_VENUES))
    ap.add_argument('--origins', default='arcade,dc', help='build: which sources may supply images')
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--force', action='store_true')
    ap.add_argument('--dc', help='match: the Dreamcast disc folder (build_pack.sh --dc), for the geometry match')
    ap.add_argument('--area', help='area: the folder of RUSH_TEXAREA tables, <prefix><venue>.tsv')
    ap.add_argument('--prefix', default='', help='area: the tables\' file name prefix')
    ap.add_argument('--pack', help='area: the built pack to check against')
    ap.add_argument('--top', type=int, default=30, help='area: keys listed per venue')
    ap.add_argument('--report', default='area.md', help='area: the report\'s file name in WORK')
    args = ap.parse_args()
    args.venues = [v for v in args.venues.split(',') if v]
    {'match': cmd_match, 'build': cmd_build, 'survey': cmd_survey, 'review': cmd_review, 'area': cmd_area}[args.cmd](args)


if __name__ == '__main__':
    main()
