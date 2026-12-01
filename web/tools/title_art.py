#!/usr/bin/env python3
"""web/tools/title_art.py -- the page's title art (the loading screen and the link preview) from the remaster pack.

  web/tools/title_art.py PACK_DIR OUT_DIR

The game's title screen is two images in resource 54, RUSH_SPLASH_A (256 texels wide) and RUSH_SPLASH_B (64 wide) side by side,
each loaded in strips; tools/content/screens/screens_textures.json lists the strips the title screen draws, with their place in
their image. Each strip is drawn from the pack's texture of the same key (PACK_DIR/textures/<KEY>.png, or the one aliases.json
names), at the pack's scale, so the art is the pack's (the Dreamcast's) without what the game draws over it (PRESS START, the
copyright line). The images are stored bottom row first. Writes:
  OUT_DIR/title.png   the whole picture, 320 x 220 N64 texels at the pack's scale (640 x 440);
  OUT_DIR/og.png      the link preview: the picture centred on the page's background at 1.91:1 (840 x 440).
No image library: PNG read and written with zlib (8-bit RGB / RGBA, not interlaced: what build_pack.sh writes).
"""
import json
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
SCREENS_TABLE = os.path.join(ROOT, 'tools', 'content', 'screens', 'screens_textures.json')
IMAGE_LEFT = {'RUSH_SPLASH_A': 0, 'RUSH_SPLASH_B': 256}   # the two images' place on the screen, in N64 texels
TITLE_TEXELS = (320, 220)
PAGE_BACKGROUND = (5, 7, 12)                              # site.css --ink
PREVIEW_ASPECT = 1.91                                     # Open Graph's 1200 x 630


def read_png(path):
    """(width, height, rows of RGBA bytes)"""
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError(f'{path}: not a PNG')
    pos, idat, header = 8, b'', None
    while pos < len(data):
        length, kind = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b'IHDR':
            header = struct.unpack('>IIBBBBB', body)
        elif kind == b'IDAT':
            idat += body
        pos += 12 + length
    width, height, depth, color, _, _, interlace = header
    if depth != 8 or color not in (2, 6) or interlace:
        raise ValueError(f'{path}: depth {depth}, colour type {color}, interlace {interlace} (8-bit RGB / RGBA only)')
    channels = 4 if color == 6 else 3
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, previous = [], bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            left = line[i - channels] if i >= channels else 0
            up = previous[i]
            corner = previous[i - channels] if i >= channels else 0
            if kind == 1:
                line[i] = (line[i] + left) & 255
            elif kind == 2:
                line[i] = (line[i] + up) & 255
            elif kind == 3:
                line[i] = (line[i] + ((left + up) >> 1)) & 255
            elif kind == 4:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                line[i] = (line[i] + (left if pa <= pb and pa <= pc else up if pb <= pc else corner)) & 255
        previous = line
        if channels == 3:
            line = bytearray(b''.join(bytes(line[x:x + 3]) + b'\xff' for x in range(0, stride, 3)))
        rows.append(line)
    return width, height, rows


def write_png(path, width, height, rows):
    """rows of RGB bytes"""
    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xffffffff)
    raw = b''.join(b'\x00' + bytes(r) for r in rows)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def title_strips():
    """[(key, image, y, n64 width, n64 height)] of the title screen's strips"""
    table = json.load(open(SCREENS_TABLE))['textures']
    strips = []
    for key, t in table.items():
        n64 = t.get('n64')
        if 'title' in t.get('screens', []) and n64 and n64.get('record') in IMAGE_LEFT:
            strips.append((key, n64['record'], n64['y'], t['w'], t['h']))
    return sorted(strips, key=lambda s: (s[1], s[2]))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    pack, out = sys.argv[1], sys.argv[2]
    textures = os.path.join(pack, 'textures')
    aliases_path = os.path.join(textures, 'aliases.json')
    aliases = json.load(open(aliases_path)) if os.path.exists(aliases_path) else {}
    strips = title_strips()
    if not strips:
        sys.exit('error: no title strips in ' + SCREENS_TABLE)
    scale = None
    canvas = None
    for key, image, y, w, h in strips:
        path = os.path.join(textures, aliases.get(key, key + '.png'))
        if not os.path.exists(path):
            sys.exit(f'error: {path} (title strip {key}) is not in the pack')
        pw, ph, rows = read_png(path)
        if scale is None:
            scale = pw // w
            canvas = [bytearray(PAGE_BACKGROUND * (TITLE_TEXELS[0] * scale)) for _ in range(TITLE_TEXELS[1] * scale)]
        if pw != w * scale or ph != h * scale:
            sys.exit(f'error: {path} is {pw}x{ph}, not {w}x{h} at the scale {scale}')
        left, top = IMAGE_LEFT[image] * scale, y * scale
        for r, row in enumerate(rows):
            if top + r >= len(canvas):
                break
            target = canvas[top + r]
            for x in range(pw):
                alpha = row[4 * x + 3]
                for c in range(3):
                    back = target[3 * (left + x) + c]
                    target[3 * (left + x) + c] = (row[4 * x + c] * alpha + back * (255 - alpha) + 127) // 255
    # the images are stored bottom row first (the title screen draws them flipped): the picture is upside down until here
    canvas.reverse()
    width, height = TITLE_TEXELS[0] * scale, TITLE_TEXELS[1] * scale
    os.makedirs(out, exist_ok=True)
    write_png(os.path.join(out, 'title.png'), width, height, canvas)
    preview_width = int(round(height * PREVIEW_ASPECT))
    side = (preview_width - width) // 2
    pad = bytes(PAGE_BACKGROUND * side)
    tail = bytes(PAGE_BACKGROUND * (preview_width - width - side))
    write_png(os.path.join(out, 'og.png'), preview_width, height, [pad + bytes(r) + tail for r in canvas])
    print(f'[title_art] {out}/title.png {width}x{height}, og.png {preview_width}x{height} ({len(strips)} strips, pack scale {scale})')


if __name__ == '__main__':
    main()
