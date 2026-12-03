#!/usr/bin/env python3
"""tools/remaster/title_hd.py -- the title screen's picture from a high-resolution copy of it, into a pack's local/ folder.

  tools/remaster/title_hd.py --art FILE --out PACK_DIR [--scale 8]

The title screen is two images in resource 54, RUSH_SPLASH_A (256 texels wide, at x 0) and RUSH_SPLASH_B (64 wide, at x 256),
together 320 x 220 texels, each loaded in strips (tools/content/screens/screens_textures.json: each strip's key, image, first
row and size). The images are stored bottom row first: the title screen draws them flipped.

FILE is the whole picture without what the game draws over it (PRESS START, the copyright line), at any size of the 320 x 220
aspect (the owner's copy is 2560 x 1760: 8x). It is game art: it lives outside git (the repository's /remaster-art/, see
.gitignore) and so does what this writes.

  1. FILE is resized to 320 x 220 texels at --scale (not at all when it is that size already).
  2. Its framing is fitted to the N64's picture (the strips' N64 texels, tools/content/screens/textures): a translation by ECC
     on the picture box-filtered to 320 x 220 (and an affine fit, to check it is not scaled or turned). The picture is moved by
     the translation rounded to whole pixels of the output (no resampling), its edge pixels repeated into the gap.
  3. Each strip is cut from it at its place (rows flipped back to the stored order) and written as
     PACK_DIR/local/textures/<KEY>.png (8-bit RGB) at --scale times the strip's N64 size.

The renderers search PACK_DIR/local before the pack's own textures (hle_tex.c, RHLETextureCache.swift); a replacement is drawn
in the N64 texture's own texel space at whatever resolution its PNG has, so these strips at 8x sit beside a pack at 2x. The
strips are clamped (the game's tile mode) and each PNG holds only its own rows: no strip samples its neighbour.
Needs python3 with numpy, Pillow and opencv-python (as build_pack.sh).
"""
import argparse
import json
import os
import sys

import numpy as np
import cv2
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
SCREENS_DIR = os.path.join(ROOT, 'tools', 'content', 'screens')
TABLE = os.path.join(SCREENS_DIR, 'screens_textures.json')
N64_TEXTURES = os.path.join(SCREENS_DIR, 'textures')
IMAGE_LEFT = {'RUSH_SPLASH_A': 0, 'RUSH_SPLASH_B': 256}   # the two images' place on the screen, in N64 texels
TITLE_W, TITLE_H = 320, 220
MIN_CORRELATION = 0.95     # ECC correlation with the N64 picture below this: not the title picture
MAX_SCALE_ERROR = 0.005    # an affine fit further than this from 1 (or turned): framed differently, refused


def title_strips():
    """[(key, image, first row, N64 width, N64 height)] of the title screen's strips"""
    strips = []
    for key, t in json.load(open(TABLE))['textures'].items():
        n64 = t.get('n64')
        if 'title' in t.get('screens', []) and n64 and n64.get('record') in IMAGE_LEFT:
            strips.append((key, n64['record'], n64['y'], t['w'], t['h']))
    return sorted(strips, key=lambda s: (s[1], s[2]))


def screen_rows(y, h, scale):
    """The picture's rows (top first, at scale) holding a strip's stored rows y .. y+h-1 (stored bottom row first)."""
    return (TITLE_H - y - h) * scale, (TITLE_H - y) * scale


def n64_picture(strips):
    """The N64's picture, top row first, 320 x 220 RGB float."""
    pic = np.zeros((TITLE_H, TITLE_W, 3), np.float32)
    for key, image, y, w, h in strips:
        texels = np.asarray(Image.open(os.path.join(N64_TEXTURES, key + '.png')).convert('RGB'), np.float32)
        if texels.shape[:2] != (h, w):
            sys.exit(f'error: {key}.png is {texels.shape[1]}x{texels.shape[0]}, not {w}x{h}')
        top, bottom = screen_rows(y, h, 1)
        pic[top:bottom, IMAGE_LEFT[image]:IMAGE_LEFT[image] + w] = texels[::-1]
    return pic


def fit(reference, picture, motion):
    gray = lambda a: cv2.cvtColor(a, cv2.COLOR_RGB2GRAY)
    criteria = (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 500, 1e-7)
    small = cv2.resize(picture, (TITLE_W, TITLE_H), interpolation=cv2.INTER_AREA)
    return cv2.findTransformECC(gray(reference), gray(small), np.eye(2, 3, dtype=np.float32), motion, criteria, None, 5)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--art', required=True, help='the whole title picture (any size of the 320 x 220 aspect)')
    ap.add_argument('--out', required=True, help='the pack folder (the strips go to OUT/local/textures)')
    ap.add_argument('--scale', type=int, default=8, help='output texels per N64 texel (default 8)')
    a = ap.parse_args()
    s = a.scale
    strips = title_strips()
    if len(strips) == 0:
        sys.exit('error: no title strips in ' + TABLE)

    art = np.asarray(Image.open(a.art).convert('RGB'), np.float32)
    h0, w0 = art.shape[:2]
    if abs(w0 / h0 - TITLE_W / TITLE_H) > 0.01:
        sys.exit(f'error: {a.art} is {w0}x{h0}, not of the title picture\'s {TITLE_W}:{TITLE_H} aspect')
    W, H = TITLE_W * s, TITLE_H * s
    if (w0, h0) != (W, H):
        art = cv2.resize(art, (W, H), interpolation=cv2.INTER_AREA if w0 > W else cv2.INTER_LANCZOS4)
        art = np.clip(art, 0, 255)

    reference = n64_picture(strips)
    cc, shift = fit(reference, art, cv2.MOTION_TRANSLATION)
    _, affine = fit(reference, art, cv2.MOTION_AFFINE)
    linear = affine[:, :2]
    if cc < MIN_CORRELATION or np.abs(linear - np.eye(2)).max() > MAX_SCALE_ERROR:
        sys.exit(f'error: {a.art} does not match the N64 title picture (correlation {cc:.4f}, affine {np.round(affine, 4).tolist()})')
    # the fit: small(x + t) ~ n64(x), so the picture moves by -t (in output pixels: -t * scale), rounded to whole pixels
    dx, dy = (int(round(-float(shift[0, 2]) * s)), int(round(-float(shift[1, 2]) * s)))
    if max(abs(dx), abs(dy)) > 2 * s:
        sys.exit(f'error: {a.art} is framed {dx}, {dy} px from the N64 picture: more than two texels')
    padded = np.pad(art, ((max(dy, 0), max(-dy, 0)), (max(dx, 0), max(-dx, 0)), (0, 0)), mode='edge')
    art = padded[max(-dy, 0):max(-dy, 0) + H, max(-dx, 0):max(-dx, 0) + W]
    cc_after, rest = fit(reference, art, cv2.MOTION_TRANSLATION)
    print(f'[title_hd] {a.art} {w0}x{h0} -> {W}x{H} ({s}x); framing vs the N64 picture: '
          f'{float(shift[0, 2]):+.3f}, {float(shift[1, 2]):+.3f} texels (correlation {cc:.4f}, affine scale '
          f'{linear[0, 0]:.4f} / {linear[1, 1]:.4f}), moved {dx:+d}, {dy:+d} px; left {float(rest[0, 2]):+.3f}, '
          f'{float(rest[1, 2]):+.3f} texels (correlation {cc_after:.4f})')

    art = np.clip(np.round(art), 0, 255).astype(np.uint8)
    out = os.path.join(a.out, 'local', 'textures')
    os.makedirs(out, exist_ok=True)
    total = 0
    for key, image, y, w, h in strips:
        top, bottom = screen_rows(y, h, s)
        left = IMAGE_LEFT[image] * s
        strip = np.ascontiguousarray(art[top:bottom, left:left + w * s][::-1])
        path = os.path.join(out, key + '.png')
        Image.fromarray(strip, 'RGB').save(path, compress_level=9)
        total += os.path.getsize(path)
    print(f'[title_hd] {len(strips)} strips -> {out} ({total} bytes)')


if __name__ == '__main__':
    main()
