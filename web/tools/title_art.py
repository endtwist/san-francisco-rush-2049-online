#!/usr/bin/env python3
"""web/tools/title_art.py -- the page's title art (the loading screen and the link preview) from the remaster pack.

  web/tools/title_art.py PACK_DIR OUT_DIR

The game's title screen is two images in resource 54, RUSH_SPLASH_A (256 texels wide) and RUSH_SPLASH_B (64 wide) side by side,
each loaded in strips; tools/content/screens/screens_textures.json lists the strips the title screen draws, with their place in
their image. Each strip is drawn from the pack's texture of the same key: PACK_DIR/local/textures/<KEY>.png when there is one
(the high-resolution title picture, tools/remaster/title_hd.py: 8x), else PACK_DIR/textures/<KEY>.png or the one aliases.json
names (the Dreamcast's, 2x). The art is the pack's without what the game draws over it (PRESS START, the copyright line). The
picture is put together at the largest scale among its strips (a smaller strip resized up to it); the images are stored bottom
row first. Writes:
  OUT_DIR/title.webp  the loading screen: the picture at up to TITLE_WIDTH x 1100 (no larger than the strips give); the page
                      covers the window with it (site.css .loader-art), so a 1920-wide window shows it at 1.2x;
  OUT_DIR/og.jpg      the link preview: the picture centred on the page's background at Open Graph's 1200 x 630 (or the
                      picture's height when that is smaller), JPEG for the sites that read it.
Needs Pillow.
"""
import json
import os
import sys

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
SCREENS_TABLE = os.path.join(ROOT, 'tools', 'content', 'screens', 'screens_textures.json')
IMAGE_LEFT = {'RUSH_SPLASH_A': 0, 'RUSH_SPLASH_B': 256}   # the two images' place on the screen, in N64 texels
TITLE_TEXELS = (320, 220)
TITLE_WIDTH = 1600                                        # the loading screen's picture at most this wide (1600 x 1100)
TITLE_QUALITY = 82                                        # WebP
PREVIEW_SIZE = (1200, 630)                                # Open Graph's
PREVIEW_QUALITY = 85                                      # JPEG
PAGE_BACKGROUND = (5, 7, 12)                              # site.css --ink


def title_strips():
    """[(key, image, y, n64 width, n64 height)] of the title screen's strips"""
    table = json.load(open(SCREENS_TABLE))['textures']
    strips = []
    for key, t in table.items():
        n64 = t.get('n64')
        if 'title' in t.get('screens', []) and n64 and n64.get('record') in IMAGE_LEFT:
            strips.append((key, n64['record'], n64['y'], t['w'], t['h']))
    return sorted(strips, key=lambda s: (s[1], s[2]))


def strip_file(pack, aliases, key):
    local = os.path.join(pack, 'local', 'textures', key + '.png')
    return local if os.path.exists(local) else os.path.join(pack, 'textures', aliases.get(key, key + '.png'))


def picture(pack):
    """(the title picture, top row first, as an RGB image; its scale over the N64's texels; how many strips came from local/)"""
    aliases_path = os.path.join(pack, 'textures', 'aliases.json')
    aliases = json.load(open(aliases_path)) if os.path.exists(aliases_path) else {}
    strips = title_strips()
    if not strips:
        sys.exit('error: no title strips in ' + SCREENS_TABLE)
    images = []
    for key, image, y, w, h in strips:
        path = strip_file(pack, aliases, key)
        if not os.path.exists(path):
            sys.exit(f'error: {path} (title strip {key}) is not in the pack')
        im = Image.open(path).convert('RGBA')
        s = im.width // w
        if s < 1 or im.size != (w * s, h * s):
            sys.exit(f'error: {path} is {im.width}x{im.height}, not {w}x{h} at a whole scale')
        images.append((im, image, y, w, h, s, os.sep + 'local' + os.sep in path))
    scale = max(i[5] for i in images)
    canvas = Image.new('RGBA', (TITLE_TEXELS[0] * scale, TITLE_TEXELS[1] * scale), PAGE_BACKGROUND + (255,))
    for im, image, y, w, h, s, _ in images:
        if s != scale:
            im = im.resize((w * scale, h * scale), Image.LANCZOS)
        # the images are stored bottom row first (the title screen draws them flipped): a strip's rows y .. y+h-1 are the
        # picture's rows 220-y-h .. 220-y-1 upside down
        canvas.alpha_composite(im.transpose(Image.FLIP_TOP_BOTTOM), (IMAGE_LEFT[image] * scale, (TITLE_TEXELS[1] - y - h) * scale))
    return canvas.convert('RGB'), scale, sum(1 for i in images if i[6])


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    pack, out = sys.argv[1], sys.argv[2]
    art, scale, local = picture(pack)
    os.makedirs(out, exist_ok=True)
    width = min(TITLE_WIDTH, art.width)
    title = art.resize((width, round(width * art.height / art.width)), Image.LANCZOS) if width != art.width else art
    title.save(os.path.join(out, 'title.webp'), 'WEBP', quality=TITLE_QUALITY, method=6)
    preview_height = min(PREVIEW_SIZE[1], art.height)
    preview_width = round(preview_height * PREVIEW_SIZE[0] / PREVIEW_SIZE[1])
    shown = art.resize((round(preview_height * art.width / art.height), preview_height), Image.LANCZOS)
    preview = Image.new('RGB', (preview_width, preview_height), PAGE_BACKGROUND)
    preview.paste(shown, ((preview_width - shown.width) // 2, 0))
    preview.save(os.path.join(out, 'og.jpg'), 'JPEG', quality=PREVIEW_QUALITY, optimize=True, progressive=True)
    sizes = {f: os.path.getsize(os.path.join(out, f)) for f in ('title.webp', 'og.jpg')}
    print(f'[title_art] {out}/title.webp {title.width}x{title.height} ({sizes["title.webp"]} bytes), og.jpg '
          f'{preview_width}x{preview_height} ({sizes["og.jpg"]} bytes); the picture at {scale}x, {local} of its strips from local/')


if __name__ == '__main__':
    main()
