"""tools/contact/clip.py -- a slow-motion close-up of the player's car's wheels through a run of fields: render2 beside the original.

  python3 -I tools/contact/clip.py R2_DIR GL_DIR OUT.mp4 [--fps 15] [--size 640]

R2_DIR / GL_DIR: tools/contact/replay.sh r2 / gl captured every field (r2_f<field>.png + .json with contacts.ndjson; gl_f<field>.png).
Each frame is cut around the player's car's four wheels as render2 placed them (the box smoothed over the run, so the camera does not
jump), the same pixels of the original beside it, scaled to SIZE high; played at FPS (the game's 60 fields a second: 15 is 4x slower).
"""
import glob
import json
import os
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from crops import contacts_at, project  # noqa: E402

FONT = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 20)


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    fps = int(sys.argv[sys.argv.index('--fps') + 1]) if '--fps' in sys.argv else 15
    size = int(sys.argv[sys.argv.index('--size') + 1]) if '--size' in sys.argv else 640
    if '--fps' in sys.argv:
        a.remove(str(fps))
    if '--size' in sys.argv:
        a.remove(str(size))
    r2d, gld, out = a[:3]
    cams = sorted(glob.glob(os.path.join(r2d, 'r2_f*.json')))
    boxes, keep = [], []
    for p in cams:
        cam = json.load(open(p))
        w = contacts_at(r2d, cam['field'])
        if not len(w):
            continue
        d = np.linalg.norm(w[:, 1:4] - np.array(cam['eye']), axis=1)
        car = w[np.argmin(d), 0]
        pts = [project(cam, o[1:4] + np.array([0, dy, 0])) for o in w[w[:, 0] == car] for dy in (o[10], -o[10])]
        pts = np.array([q for q in pts if q is not None])
        if not len(pts):
            continue
        lo, hi = pts.min(0), pts.max(0)
        boxes.append(np.r_[(lo + hi) / 2, max(hi - lo) * 1.3 + 60])
        keep.append(cam)
    B = np.array(boxes)
    k = 9
    Bs = np.array([B[max(0, i - k):i + k + 1].mean(0) for i in range(len(B))])
    tmp = os.path.join(r2d, 'clip_frames')
    os.makedirs(tmp, exist_ok=True)
    for i, (cam, b) in enumerate(zip(keep, Bs)):
        f = cam['want']
        r2 = Image.open(os.path.join(r2d, f'r2_f{f:06d}.png')).convert('RGB')
        glp = os.path.join(gld, f'gl_f{f:06d}.png')
        gl = Image.open(glp).convert('RGB').resize(r2.size) if os.path.exists(glp) else Image.new('RGB', r2.size)
        W, H = b[2] * 1.6, b[2]
        box = tuple(int(v) for v in (b[0] - W / 2, b[1] - H / 2, b[0] + W / 2, b[1] + H / 2))
        tw = int(size * 1.6) // 2 * 2
        fr = Image.new('RGB', (tw * 2 + 8, size))
        for j, (im, name) in enumerate(((r2, 'render2 (remastered)'), (gl, 'original (game renderer)'))):
            c = im.crop(box).resize((tw, size), Image.LANCZOS)
            dd = ImageDraw.Draw(c)
            dd.rectangle((0, 0, 330, 28), fill=(0, 0, 0))
            dd.text((8, 3), f'{name}  field {f}', fill=(255, 255, 255), font=FONT)
            fr.paste(c, (j * (tw + 8), 0))
        fr.save(os.path.join(tmp, f'{i:05d}.png'))
    subprocess.run(['nice', '-n', '19', 'ffmpeg', '-y', '-loglevel', 'error', '-framerate', str(fps), '-i', os.path.join(tmp, '%05d.png'),
                    '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '18', out], check=True)
    print('CLIP', out, len(keep), 'frames at', fps, 'fps')


if __name__ == '__main__':
    main()
