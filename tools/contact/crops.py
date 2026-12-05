"""tools/contact/crops.py -- wheel close-ups: render2 beside the original (the game's renderer), at the same game field.

  python3 -I tools/contact/crops.py R2_DIR GL_DIR OUT.png FIELD[:CAR[:WHEELS]] ... [--marks] [--scale K] [--title T]

R2_DIR: tools/contact/replay.sh r2 (r2_f<field>.png / .json, contacts.ndjson); GL_DIR: replay.sh gl (gl_f<field>.png). Per FIELD the
crop frames the car's wheels (CAR: render2's car index, default the car nearest the eye; WHEELS: e.g. 01 for wheels 0 and 1 of the
four as listed, default all) as render2 placed them; the same pixels of the original's frame beside it, each scaled K times (default 3).
--marks draws each tyre's lowest point (red tick) and the visible surface under it (green tick) on the render2 crop.
"""
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

try:
    FONT = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 22)
except Exception:
    FONT = ImageFont.load_default()


def project(cam, p):
    e, fw, up = np.array(cam['eye']), np.array(cam['forward'], float), np.array(cam['up'], float)
    fw /= np.linalg.norm(fw)
    rt = np.cross(fw, up); rt /= np.linalg.norm(rt)
    up = np.cross(rt, fw)
    v = np.asarray(p, float) - e
    z = v @ fw
    if z <= 0.05:
        return None
    t = np.tan(cam['fovY'] / 2)
    asp = cam['width'] / cam['height']
    x, y = (v @ rt) / (z * t * asp), (v @ up) / (z * t)
    return np.array([(x + 1) / 2 * cam['width'], (1 - y) / 2 * cam['height']])


def label(im, t):
    d = ImageDraw.Draw(im)
    d.rectangle((0, 0, d.textlength(t, font=FONT) + 16, 30), fill=(0, 0, 0))
    d.text((8, 3), t, fill=(255, 255, 255), font=FONT)
    return im


def contacts_at(r2dir, field):
    p = os.path.join(r2dir, 'contacts.ndjson')
    best = None
    for line in open(p):
        r = json.loads(line)
        if r['field'] == field:
            best = r
        elif r['field'] > field and best is not None:
            break
    if best is None:
        return np.zeros((0, 16))
    w = np.array([np.nan if v is None else v for v in best['w']], float).reshape(-1, best.get('n', 16))
    keep, seen = [], []
    for k in range(len(w)):
        if any(np.linalg.norm(w[k, 1:4] - s) < 0.2 for s in seen):
            continue
        seen.append(w[k, 1:4]); keep.append(k)
    return w[keep]


def mark(im, sel, cam, box):
    """each tyre's lowest point as render2 placed it (red) and the visible surface under it (green), short ticks"""
    d = ImageDraw.Draw(im)
    for o in sel:
        c = o[1:4]
        b = project(cam, np.array([c[0], o[4], c[2]]))
        g = project(cam, np.array([c[0], o[14], c[2]])) if np.isfinite(o[14]) else None
        for q, col in ((b, (255, 40, 40)), (g, (40, 255, 40))):
            if q is not None:
                x, y = q[0] - box[0], q[1] - box[1]
                d.line((x - 6, y, x + 6, y), fill=col, width=1)


def crop_pair(r2dir, gldir, spec, marks, scale):
    parts = spec.split(':')
    field = int(parts[0])
    cam = json.load(open(os.path.join(r2dir, f'r2_f{field:06d}.json')))
    r2 = Image.open(os.path.join(r2dir, f'r2_f{field:06d}.png')).convert('RGB')
    glp = os.path.join(gldir, f'gl_f{field:06d}.png')
    gl = Image.open(glp).convert('RGB').resize(r2.size) if os.path.exists(glp) else None
    w = contacts_at(r2dir, cam['field'])
    if not len(w):
        return None
    eye = np.array(cam['eye'])
    if len(parts) > 1 and parts[1] != '':
        car = int(parts[1])
    else:
        d = np.linalg.norm(w[:, 1:4] - eye, axis=1)
        car = int(w[np.argmin(d), 0])
    sel = w[w[:, 0] == car]
    if len(parts) > 2:
        sel = sel[[int(c) for c in parts[2] if int(c) < len(sel)]]
    pts = []
    for o in sel:
        c, rad, hw = o[1:4], o[10], o[9]
        for dy in (rad, -rad):
            q = project(cam, c + np.array([0, dy, 0]))
            if q is not None:
                pts.append(q)
    if not pts:
        return None
    pts = np.array(pts)
    lo, hi = pts.min(0), pts.max(0)
    size = max(hi - lo) * 1.25 + 40
    cx, cy = (lo + hi) / 2
    W, H = size * 1.6, size
    box = tuple(int(v) for v in (cx - W / 2, cy - H / 2, cx + W / 2, cy + H / 2))
    a = r2.crop(box)
    out = [a]
    b_ = gl.crop(box) if gl is not None else None
    if marks:
        for im in [a] + ([b_] if b_ is not None else []):
            mark(im, sel, cam, box)
    if b_ is not None:
        out.append(b_)
    tw, th = int(W * scale), int(H * scale)
    sheet = Image.new('RGB', (tw * len(out) + 8 * (len(out) - 1), th))
    names = ['render2 (remastered)', 'original (game renderer)']
    for i, im in enumerate(out):
        sheet.paste(label(im.resize((tw, th), Image.LANCZOS), f'{names[i]}  field {field}'), (i * (tw + 8), 0))
    return sheet


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    opts = sys.argv[1:]
    marks = '--marks' in opts
    scale = float(opts[opts.index('--scale') + 1]) if '--scale' in opts else 3.0
    if '--scale' in opts:
        args.remove(opts[opts.index('--scale') + 1])
    title = opts[opts.index('--title') + 1] if '--title' in opts else None
    if title:
        args.remove(title)
    r2dir, gldir, out = args[:3]
    sheets = [s for s in (crop_pair(r2dir, gldir, sp, marks, scale) for sp in args[3:]) if s is not None]
    if not sheets:
        sys.exit('no crops')
    Wd = max(s.width for s in sheets)
    top = 40 if title else 0
    page = Image.new('RGB', (Wd, top + sum(s.height + 8 for s in sheets)), (20, 20, 20))
    if title:
        ImageDraw.Draw(page).text((10, 8), title, fill=(255, 255, 255), font=FONT)
    y = top
    for s in sheets:
        page.paste(s, (0, y)); y += s.height + 8
    page.save(out)
    print('CROPS', out, len(sheets))


if __name__ == '__main__':
    main()
