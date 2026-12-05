#!/usr/bin/env python3
"""tools/remaster/menu_hd.py -- the menus' art from high-resolution copies of it, into a pack's local/ folder.

  tools/remaster/menu_hd.py --out PACK_DIR [--background FILE] [--background2 FILE] [--pieces DIR] [--wide FILE] [--wide2 FILE]
                            [--scale 8] [--fit]

The menus' pictures and pieces, all in resource 54 (tools/content/screens/screens_textures.json):
  --background FILE   the background of every menu: images BACKGROUND_A (256 texels wide, at x 0) and BACKGROUND_B (64 wide, at
                      x 256), 320 x 220 texels in strips, like the title screen's picture;
  --background2 FILE  the track-select background: BACKGROUND2_A / BACKGROUND2_B, the same way;
  --pieces DIR        DIR/<record>.png, the record's whole image in its texel order (not flipped: a1.png, the A ball, is stored
                      upside down and stays so), at a whole multiple of its N64 size, RGBA: a1, b1, background_sfx, button,
                      button_select, button_title, cursor, cursor_b, arrow_lrg_lr_fg (any record of the table, by its name in
                      lower case).

The pictures go through title_hd.write_picture: resized to 320 x 220 at --scale and cut into the strips, rows flipped back to
the stored order. They are taken as framed on the texel grid: the background's texels decoded in the screens table
(tools/content/screens/textures) draw the circuit traces light where the game shows them dark, so the title's intensity fit to
that picture does not apply (ECC correlation 0.21 for a 2x copy of the background as the game shows it, whose traces lie on
the decoded ones). --fit fits and checks them as the title's.

--wide FILE: the background's wide picture and FILE's .cover (tools/remaster/menubg.py) copied to PACK_DIR/local/wide/<KEY>.png
and .cover, KEY the background's first strip: what the renderers draw over a target wider than 4:3 (hle_backdrop.c,
RHLEBackdrop.swift: the "layers" cover, the glow under its holes).
--wide2 FILE: the track-select background's wide picture (tools/remaster/trackmap.py), the same way, KEY BACKGROUND2's first strip.

A piece is cut into every texture of its record (the record's whole image, or a part of it the game loads on its own: the
table's x, y, w, h) at --scale times that texture's N64 size, resized when the piece is at another multiple. Each piece is
checked against the N64 texels (box-filtered to the N64 size): it must correlate better as it is than flipped either way
(--no-flip-check: reported only, for pieces made from the model's own texture map with other lighting, tools/remaster/ui_blender).

Everything is written as PACK_DIR/local/textures/<KEY>.png: searched by both renderers before the pack's own textures
(hle_tex.c, RHLETextureCache.swift), committed with the pack. Its inputs live in the repository's remaster-art/, also
committed.
Needs python3 with numpy, Pillow and opencv-python (as build_pack.sh).
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from title_hd import TABLE, N64_TEXTURES, write_picture  # noqa: E402

BACKGROUND_IMAGES = {'BACKGROUND_A': 0, 'BACKGROUND_B': 256}
BACKGROUND2_IMAGES = {'BACKGROUND2_A': 0, 'BACKGROUND2_B': 256}
FLIP_MARGIN = 0.1   # a piece correlating with its N64 texels this much better flipped is refused (nearly symmetric pieces: the arrow)


def record_textures(record):
    """[(key, x, y, w, h)] of the textures cut from `record`'s image, and the image's size (w, h) in N64 texels"""
    textures = []
    for key, t in json.load(open(TABLE))['textures'].items():
        n64 = t.get('n64')
        if n64 and n64.get('record') == record:
            textures.append((key, n64['x'], n64['y'], t['w'], t['h']))
    if not textures:
        return [], (0, 0)
    size = (max(x + w for _, x, _, w, _ in textures), max(y + h for _, _, y, _, h in textures))
    return sorted(textures), size


def record_palette(key):
    """'own' when the texture's colours are its record's palette, 'other' when its texels are drawn with another palette (a
    piece's colours do not apply to it)"""
    return json.load(open(TABLE))['textures'][key].get('n64', {}).get('palette')


def write_wide(path, out, images=BACKGROUND_IMAGES):
    """a background's wide picture (tools/remaster/menubg.py, trackmap.py: PNG + .cover beside it) -> PACK/local/wide/<KEY>.png
    + .cover, KEY the background's first strip (the renderers look a wide picture up by the keys of the background's textures)"""
    from title_hd import picture_strips
    key = picture_strips(images)[0][0]
    cover = os.path.splitext(path)[0] + '.cover'
    if not os.path.exists(cover):
        sys.exit(f'error: {cover}: no such file (the picture\'s place in the wide picture)')
    dst = os.path.join(out, 'local', 'wide')
    os.makedirs(dst, exist_ok=True)
    import shutil
    shutil.copyfile(path, os.path.join(dst, key + '.png'))
    shutil.copyfile(cover, os.path.join(dst, key + '.cover'))
    w, h = Image.open(path).size
    print(f'[menu_hd] {path} {w}x{h} -> {dst}/{key}.png + .cover ({open(cover).read().strip()})')


def on_grey(image):
    """luminance over mid-grey (the colour under transparent texels does not count)"""
    grey = Image.new('RGBA', image.size, (128, 128, 128, 255))
    grey.alpha_composite(image.convert('RGBA'))
    return np.asarray(grey.convert('L'), np.float32)


def correlation(a, b):
    a, b = a.ravel() - a.mean(), b.ravel() - b.mean()
    return float((a * b).sum() / (np.sqrt((a * a).sum() * (b * b).sum()) + 1e-9))


def write_piece(path, out, scale, flip_check=True, own_palette_only=False):
    record = os.path.splitext(os.path.basename(path))[0].upper()
    textures, (rw, rh) = record_textures(record)
    if not textures:
        sys.exit(f'error: {path}: no record {record} in {TABLE}')
    piece = Image.open(path).convert('RGBA')
    pw, ph = piece.size
    if pw % rw or ph % rh or pw // rw != ph // rh:
        sys.exit(f'error: {path} is {pw}x{ph}, not a whole multiple of {record}\'s {rw}x{rh} texels')
    # the piece against the N64 texels of its whole-image texture (when the record has one), as it is and flipped
    whole = [t for t in textures if (t[1], t[2], t[3], t[4]) == (0, 0, rw, rh)]
    check = ''
    if whole:
        n64 = on_grey(Image.open(os.path.join(N64_TEXTURES, whole[0][0] + '.png')))
        small = on_grey(piece.resize((rw, rh), Image.BOX))
        c, cy, cx = correlation(small, n64), correlation(small[::-1], n64), correlation(small[:, ::-1], n64)
        if flip_check and max(cy, cx) > c + FLIP_MARGIN:
            sys.exit(f'error: {path} matches {record}\'s N64 texels better flipped (as is {c:.3f}, flipped vertically '
                     f'{cy:.3f}, horizontally {cx:.3f})')
        check = f'; vs the N64 texels: correlation {c:.3f} (flipped {cy:.3f} / {cx:.3f})'
    k = pw // rw
    if k != scale:
        piece = piece.resize((rw * scale, rh * scale), Image.LANCZOS)
    rgba = np.asarray(piece)
    dst = os.path.join(out, 'local', 'textures')
    os.makedirs(dst, exist_ok=True)
    skipped = [t[0] for t in textures if own_palette_only and record_palette(t[0]) == 'other']
    for key, x, y, w, h in textures:
        if key in skipped:
            continue
        part = rgba[y * scale:(y + h) * scale, x * scale:(x + w) * scale]
        img = Image.fromarray(part, 'RGBA') if part[..., 3].min() < 255 else Image.fromarray(part[..., :3], 'RGB')
        img.save(os.path.join(dst, key + '.png'), compress_level=9)
    print(f'[menu_hd] {path} {pw}x{ph} ({k}x) -> {record}: {len(textures) - len(skipped)} texture(s) at {scale}x '
          f'({", ".join(t[0] for t in textures if t[0] not in skipped)}){check}'
          + (f'; left out (another record\'s palette on these texels): {", ".join(skipped)}' if skipped else ''))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', required=True, help='the pack folder (the textures go to OUT/local/textures)')
    ap.add_argument('--background', help='the menus\' background picture (any size of the 320 x 220 aspect)')
    ap.add_argument('--background2', help='the track-select background picture')
    ap.add_argument('--pieces', help='a folder of <record>.png pieces (each the record\'s whole image)')
    ap.add_argument('--own-palette-only', action='store_true',
                    help='leave out the textures of a piece\'s record that are drawn with another palette (table palette "other")')
    ap.add_argument('--wide', help='the menus\' wide background (PNG with a .cover beside it; tools/remaster/menubg.py)')
    ap.add_argument('--wide2', help='the track-select background\'s wide picture (PNG with a .cover beside it; '
                                    'tools/remaster/trackmap.py)')
    ap.add_argument('--scale', type=int, default=8, help='output texels per N64 texel (default 8)')
    ap.add_argument('--fit', action='store_true', help='fit the pictures\' framing to the N64 picture (as title_hd.py)')
    ap.add_argument('--no-flip-check', action='store_true',
                    help='report the pieces\' correlation with the N64 texels but do not refuse a better flipped one (pieces '
                         'rendered from the model\'s own texture map, tools/remaster/ui_blender, whose lighting is not the N64 art\'s)')
    a = ap.parse_args()
    if not (a.background or a.background2 or a.pieces or a.wide or a.wide2):
        sys.exit('error: nothing to do: give --background, --background2, --pieces, --wide and/or --wide2')
    if a.background:
        write_picture(a.background, a.out, a.scale, BACKGROUND_IMAGES, fit_to_n64=a.fit, label='menu_hd')
    if a.background2:
        write_picture(a.background2, a.out, a.scale, BACKGROUND2_IMAGES, fit_to_n64=a.fit, label='menu_hd')
    if a.wide:
        write_wide(a.wide, a.out)
    if a.wide2:
        write_wide(a.wide2, a.out, BACKGROUND2_IMAGES)
    if a.pieces:
        files = sorted(f for f in os.listdir(a.pieces) if f.lower().endswith('.png'))
        if not files:
            sys.exit(f'error: no .png pieces in {a.pieces}')
        for f in files:
            write_piece(os.path.join(a.pieces, f), a.out, a.scale, flip_check=not a.no_flip_check,
                        own_palette_only=a.own_palette_only)


if __name__ == '__main__':
    main()
