"""tools/contact/compare.py -- render2 before and after a change beside the original (the game's renderer), field by field, cut around
the player's car: a sheet of stills and a slow-motion clip.

  python3 -I tools/contact/compare.py BEFORE_DIR AFTER_DIR GL_DIR FIRST:LAST [--sheet OUT.png] [--clip OUT.mp4] [--fps 15]
                                       [--size 480] [--pad 1.3] [--title T]

BEFORE_DIR / AFTER_DIR: tools/contact/replay.sh r2 captured every field (r2_f<field>.png + .json, contacts.ndjson); GL_DIR: replay.sh gl
(gl_f<field>.png). The box is the player's car's wheels as the after run placed them (the car nearest the eye), its size times --pad,
smoothed over the run (the camera does not jump), the same pixels in all three. --sheet: one row a field (before, after, original);
--clip: the rows played at --fps (the game's 60 fields a second: 15 is 4x slower).
"""
import os
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from crops import contacts_at, project  # noqa: E402

FONT = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 20)


def opt(name, default, cast=str):
    return cast(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default


def main():
    args, skip = [], False
    for a in sys.argv[1:]:
        if skip:
            skip = False
            continue
        if a.startswith('--'):
            skip = True
            continue
        args.append(a)
    before, after, gl, span = args[:4]
    f0, f1 = (int(v) for v in span.split(':'))
    size, pad, fps = opt('--size', 480, int), opt('--pad', 1.3, float), opt('--fps', 15, int)
    sheet, clip, title = opt('--sheet', None), opt('--clip', None), opt('--title', None)
    import json
    fields, boxes = [], []
    for f in range(f0, f1 + 1):
        p = os.path.join(after, f'r2_f{f:06d}.json')
        if not os.path.exists(p):
            continue
        cam = json.load(open(p))
        w = contacts_at(after, cam['field'])
        if not len(w):
            continue
        d = np.linalg.norm(w[:, 1:4] - np.array(cam['eye']), axis=1)
        car = w[np.argmin(d), 0]
        pts = [project(cam, o[1:4] + np.array([0, dy, 0])) for o in w[w[:, 0] == car] for dy in (o[10], -o[10])]
        pts = np.array([q for q in pts if q is not None])
        if not len(pts):
            continue
        lo, hi = pts.min(0), pts.max(0)
        fields.append(f)
        boxes.append(np.r_[(lo + hi) / 2, max(hi - lo) * pad + 60])
    if not fields:
        sys.exit('no frames')
    B = np.array(boxes)
    k = 6
    Bs = np.array([B[max(0, i - k):i + k + 1].mean(0) for i in range(len(B))])
    tw = int(size * 1.6) // 2 * 2
    rows = []
    for f, b in zip(fields, Bs):
        W, H = b[2] * 1.6, b[2]
        box = tuple(int(v) for v in (b[0] - W / 2, b[1] - H / 2, b[0] + W / 2, b[1] + H / 2))
        row = Image.new('RGB', (tw * 3 + 16, size), (20, 20, 20))
        for j, (d, pre, name) in enumerate(((before, 'r2', 'render2 before'), (after, 'r2', 'render2 after'), (gl, 'gl', 'original (game renderer)'))):
            p = os.path.join(d, f'{pre}_f{f:06d}.png')
            im = Image.open(p).convert('RGB') if os.path.exists(p) else Image.new('RGB', (1920, 1080))
            if im.size != (1920, 1080):
                im = im.resize((1920, 1080))
            c = im.crop(box).resize((tw, size), Image.LANCZOS)
            dd = ImageDraw.Draw(c)
            t = f'{name}  field {f}'
            dd.rectangle((0, 0, dd.textlength(t, font=FONT) + 16, 28), fill=(0, 0, 0))
            dd.text((8, 3), t, fill=(255, 255, 255), font=FONT)
            row.paste(c, (j * (tw + 8), 0))
        rows.append(row)
    if sheet:
        top = 40 if title else 0
        page = Image.new('RGB', (rows[0].width, top + len(rows) * (size + 8)), (20, 20, 20))
        if title:
            ImageDraw.Draw(page).text((10, 8), title, fill=(255, 255, 255), font=FONT)
        for i, r in enumerate(rows):
            page.paste(r, (0, top + i * (size + 8)))
        page.save(sheet)
        print('SHEET', sheet, len(rows))
    if clip:
        tmp = os.path.join(after, 'compare_frames')
        os.makedirs(tmp, exist_ok=True)
        for i, r in enumerate(rows):
            r.save(os.path.join(tmp, f'{i:05d}.png'))
        subprocess.run(['nice', '-n', '19', 'ffmpeg', '-y', '-loglevel', 'error', '-framerate', str(fps), '-i', os.path.join(tmp, '%05d.png'),
                        '-vf', 'pad=ceil(iw/2)*2:ceil(ih/2)*2', '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '18', clip], check=True)
        print('CLIP', clip, len(rows), 'frames at', fps, 'fps')


if __name__ == '__main__':
    main()
