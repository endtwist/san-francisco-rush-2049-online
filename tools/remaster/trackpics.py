#!/usr/bin/env python3
"""tools/remaster/trackpics.py -- the track and arena preview pictures at 8x, into a pack's local/ folder.

  tools/remaster/trackpics.py --art DIR --out PACK_DIR [--scale 8]

The round preview pictures of the select screens are the 19 TXHD records of resource 60 (fe_track_icons): TPIC1-6 (the race
tracks), OPIC1, SPIC1-4 (the stunt arenas) and DPIC1-8 (the battle arenas). Each is 128 x 128 texels, CI8 with one 256-entry
RGBA5551 palette, 1-bit alpha making it a disc. Like the title picture they are stored bottom row first and drawn flipped.
The game loads each in 8 strips of 128 x 16 texels (TMEM holds 2 KB of 8-bit texels beside the palette), drawn as texture
rectangles: the strips' key params are those of TPIC1's strips in tools/content/screens/screens_textures.json (the only
preview captured there; screen select_track), and every strip's key is computed from the record's texels with them
(texpack/n64res.py key_at: the renderer's hash of the texels and the palette). TPIC1's computed keys are checked against the
table's.

DIR/<RECORD>.png: the whole picture upright, as the player sees it, at --scale times 128 (any whole multiple is resized),
RGBA (remaster-art/trackpics/final-8x: SeedVR2 upscales, the circle's alpha antialiased; remaster-art/trackpics/NOTES.md). Each is
checked against the record's N64 texels (box-filtered to 128 x 128, on the opaque texels): it must correlate at least
MIN_CORRELATION once flipped to the stored order, and better than as it is.

Each strip is cut from the picture flipped back to the stored order and written as PACK_DIR/local/textures/<KEY>.png
(RGBA, --scale times 128 x 16): searched by both renderers before the pack's own textures (hle_tex.c,
RHLETextureCache.swift), committed with the pack. The strips are clamped (the game's tile mode) and each PNG holds only its
own rows, as the title's (title_hd.py).
Needs python3 with numpy and Pillow (as build_pack.sh).
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, 'texpack'))
from title_hd import TABLE  # noqa: E402
import n64res  # noqa: E402

RESOURCE = 60
RECORDS = ([f'TPIC{i}' for i in range(1, 7)] + ['OPIC1'] + [f'SPIC{i}' for i in range(1, 5)]
           + [f'DPIC{i}' for i in range(1, 9)])
SIZE = 128
MIN_CORRELATION = 0.9   # the art is blurred before upscaling (remaster-art/trackpics/NOTES.md): 0.92-0.99 measured; flipped, about 0


def strip_params():
    """(params, {first row: key}) of TPIC1's strips in the screens table: the draw params every preview's strips are keyed with"""
    strips = {}
    params = None
    for key, t in json.load(open(TABLE))['textures'].items():
        n64 = t.get('n64') or {}
        if n64.get('resource') == RESOURCE and n64.get('record') == 'TPIC1':
            if params is not None and t['params'] != params:
                sys.exit(f'error: TPIC1\'s strips in {TABLE} are drawn with different params')
            params = t['params']
            strips[n64['y']] = key
    if params is None:
        sys.exit(f'error: no TPIC1 strips in {TABLE}')
    return params, strips


def record_strips(name, params):
    """[(first row, key)] of the record's strips"""
    record = n64res.find_record(RESOURCE, name)
    if record is None or (record.w, record.h) != (SIZE, SIZE):
        sys.exit(f'error: no {SIZE} x {SIZE} record {name} in resource {RESOURCE}')
    return [(y, n64res.key_at(record, params, 0, y)) for y in range(0, record.h, params['h'])]


def correlation(a, b):
    a, b = a.ravel() - a.mean(), b.ravel() - b.mean()
    return float((a * b).sum() / (np.sqrt((a * a).sum() * (b * b).sum()) + 1e-9))


def check(name, picture):
    """(correlation flipped to the stored order, as it is) of the upright picture with the record's N64 texels"""
    n64 = n64res.find_record(RESOURCE, name).rgba().astype(np.float32)
    opaque = n64[..., 3] > 0
    small = np.asarray(picture.convert('RGB').resize((SIZE, SIZE), Image.BOX), np.float32).mean(-1)
    ref = n64[..., :3].mean(-1)
    return correlation(small[::-1][opaque], ref[opaque]), correlation(small[opaque], ref[opaque])


def write_record(name, path, out, scale, params):
    picture = Image.open(path).convert('RGBA')
    w, h = picture.size
    if w != h or w % SIZE:
        sys.exit(f'error: {path} is {w}x{h}, not a whole multiple of {SIZE} x {SIZE}')
    flipped, as_is = check(name, picture)
    if flipped < MIN_CORRELATION or as_is >= flipped:
        sys.exit(f'error: {path} does not match {name}\'s N64 texels upright (correlation {flipped:.3f} once flipped to the '
                 f'stored order, {as_is:.3f} as it is)')
    if w != SIZE * scale:
        picture = picture.resize((SIZE * scale, SIZE * scale), Image.LANCZOS)
    stored = np.ascontiguousarray(np.asarray(picture)[::-1])
    dst = os.path.join(out, 'local', 'textures')
    os.makedirs(dst, exist_ok=True)
    strips = record_strips(name, params)
    for y, key in strips:
        part = stored[y * scale:(y + params['h']) * scale]
        Image.fromarray(np.ascontiguousarray(part), 'RGBA').save(os.path.join(dst, key + '.png'), compress_level=9)
    print(f'[trackpics] {path} {w}x{h} -> {name}: {len(strips)} strips at {scale}x '
          f'(correlation {flipped:.3f} stored, {as_is:.3f} upright as is)')
    return strips


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--art', required=True, help='a folder of <RECORD>.png, each the whole picture upright')
    ap.add_argument('--out', required=True, help='the pack folder (the strips go to OUT/local/textures)')
    ap.add_argument('--scale', type=int, default=8, help='output texels per N64 texel (default 8)')
    a = ap.parse_args()
    params, table = strip_params()
    computed = dict(record_strips('TPIC1', params))
    if computed != table:
        sys.exit(f'error: TPIC1\'s computed strip keys {computed} are not the table\'s {table}')
    missing = [n for n in RECORDS if not os.path.exists(os.path.join(a.art, n + '.png'))]
    if len(missing) == len(RECORDS):
        sys.exit(f'error: no <RECORD>.png in {a.art} (records: {", ".join(RECORDS)})')
    keys = set()
    for name in RECORDS:
        if name in missing:
            continue
        for _, key in write_record(name, os.path.join(a.art, name + '.png'), a.out, a.scale, params):
            if key in keys:
                sys.exit(f'error: key {key} of {name} is another preview\'s strip too')
            keys.add(key)
    print(f'[trackpics] {len(RECORDS) - len(missing)} pictures, {len(keys)} strips -> {a.out}/local/textures'
          + (f'; no picture for {", ".join(missing)}' if missing else ''))


if __name__ == '__main__':
    main()
