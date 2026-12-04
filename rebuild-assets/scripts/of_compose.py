# of_compose.py OF_DIR DST PREFIX: the review images for one oneframe run
#   PREFIX sidebyside_f1429.png   original (GL HQ) | remaster
#   PREFIX clay_with_original_edges_f1429.png   the clay with the original's edges (unlit base render) in magenta
#   PREFIX daylight_f1429.png     original | remaster by night | remaster by day (if rendered)
#   PREFIX facades_f1429.png      per facade: original (its texels, unlit, base.blend) | remaster night | remaster day
import glob
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

OF, DST, PRE = sys.argv[1], sys.argv[2], sys.argv[3]
REF = os.path.expanduser('~/Downloads/rush-rebuild-review/oneframe/original_gl_f1429.png')
os.makedirs(DST, exist_ok=True)
try:
    font = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 34)
    small = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 20)
except Exception:
    font = small = ImageFont.load_default()


def label(im, t, f=font):
    im = im.copy()
    d = ImageDraw.Draw(im)
    h = f.size + 20
    d.rectangle((0, 0, d.textlength(t, font=f) + 28, h), fill=(0, 0, 0))
    d.text((14, 8), t, fill=(255, 255, 255), font=f)
    return im


gl = Image.open(REF).convert('RGB').resize((1920, 1080), Image.LANCZOS)
rp = os.path.join(OF, 'remaster_1920x1080.png')
rm = Image.open(rp if os.path.exists(rp) else os.path.join(OF, 'remaster_960x540.png')).convert('RGB').resize((1920, 1080))
sbs = Image.new('RGB', (3840, 1080))
sbs.paste(label(gl, 'original (GL HQ), field 1429'), (0, 0))
sbs.paste(label(rm, 'Blender remaster v2, same camera'), (1920, 0))
sbs.save(os.path.join(DST, PRE + 'sidebyside_f1429.png'))
rm.save(os.path.join(DST, PRE + 'remaster_f1429.png'))
if os.path.exists(os.path.join(OF, 'clay.png')):
    clay = Image.open(os.path.join(OF, 'clay.png')).convert('RGBA')
    bg = Image.new('RGBA', clay.size, (40, 52, 90, 255))
    bg.alpha_composite(clay)
    clay = bg.convert('RGB')
    base = Image.open(os.path.join(OF, 'base_view.png')).convert('RGB').resize(clay.size, Image.LANCZOS)
    e = np.asarray(base.convert('L').filter(ImageFilter.FIND_EDGES)).astype(np.float32)
    c = np.asarray(clay).copy()
    c[e > 60] = (255, 0, 200)
    label(Image.fromarray(c), 'clay (v2 geometry) with the original\'s edges (magenta)').save(os.path.join(DST, PRE + 'clay_with_original_edges_f1429.png'))
day = os.path.join(OF, 'remaster_day_1920x1080.png')
if os.path.exists(day):
    W, H = 1280, 720
    out = Image.new('RGB', (W * 3, H))
    for i, (im, t) in enumerate(((gl, 'original'), (rm, 'v2 night'), (Image.open(day).convert('RGB'), 'v2 daylight check'))):
        out.paste(label(im.resize((W, H), Image.LANCZOS), t), (i * W, 0))
    out.save(os.path.join(DST, PRE + 'daylight_f1429.png'))
cd = os.path.join(OF, 'closeups')
names = sorted({os.path.basename(p).rsplit('_', 1)[0] for p in glob.glob(os.path.join(cd, '*_base.png'))})
if names:
    S = 420
    rows = []
    for n in names:
        tiles = []
        for tag, t in (('base', 'original (its texels, unlit)'), ('night', 'v2 night'), ('day', 'v2 day')):
            p = os.path.join(cd, f'{n}_{tag}.png')
            im = Image.open(p).convert('RGB').resize((S, S), Image.LANCZOS) if os.path.exists(p) else Image.new('RGB', (S, S))
            tiles.append(label(im, t, small))
        row = Image.new('RGB', (S * 3 + 260, S), (20, 20, 24))
        d = ImageDraw.Draw(row)
        d.text((10, S // 2 - 30), n.replace('n64_', ''), fill=(255, 255, 255), font=small)
        for i, t in enumerate(tiles):
            row.paste(t, (260 + i * S, 0))
        rows.append(row)
    sheet = Image.new('RGB', (rows[0].width, S * len(rows) + 4 * len(rows)), (0, 0, 0))
    for i, r in enumerate(rows):
        sheet.paste(r, (0, i * (S + 4)))
    sheet.save(os.path.join(DST, PRE + 'facades_f1429.png'))
print('composed', DST, PRE)
