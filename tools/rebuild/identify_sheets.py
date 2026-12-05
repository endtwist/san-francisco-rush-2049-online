"""tools/rebuild/identify_sheets.py -- the identification contact sheets: per key, its texels as the game lays them (the reading
sheet), the original's GL frames from the drive where its pieces show largest (two distinct moments, its box drawn), the LQ frame
of the first, and its reference photo where there is one.

  python -I tools/rebuild/identify_sheets.py PHASE1B_DIR CAPTURES_DIR      (PHASE1B_DIR/identify/facts.json from identify_keys.py)
writes PHASE1B_DIR/identify/<key>.png and <key>_views.json (the views it chose)
"""
import json
import os
import sys

from PIL import Image, ImageDraw

D, CAP = sys.argv[1], sys.argv[2]
facts = json.load(open(os.path.join(D, 'identify', 'facts.json')))


def label(im, t):
    im = im.copy()
    dr = ImageDraw.Draw(im)
    dr.rectangle([0, 0, 8 + 6 * len(t), 14], fill=(0, 0, 0))
    dr.text((3, 1), t, fill=(255, 255, 0))
    return im


def fit(im, h):
    return im.resize((max(1, int(im.width * h / im.height)), h), Image.LANCZOS)


def ref_image(k):
    rd = os.path.join(D, 'refs', k)
    if not os.path.isdir(rd):
        return None
    for f in sorted(os.listdir(rd)):
        if f.lower().endswith(('.jpg', '.jpeg', '.png')):
            return os.path.join(rd, f)
    tsv = os.path.join(rd, 'sources.tsv')
    if os.path.exists(tsv):
        for ln in open(tsv).read().splitlines()[1:]:
            p = os.path.normpath(os.path.join(rd, ln.split('\t')[0]))
            if os.path.exists(p) and p.lower().endswith(('.jpg', '.jpeg', '.png')):
                return p
    return None


H = 300
for k, pcs in facts.items():
    views = []
    for p in pcs:
        for v in p['views']:
            x0, y0, x1, y1 = v['box']
            hud = 0.5 if (x0 > 1450 and (y1 < 420 or y0 > 640)) else 1.0   # (under the race's lap counter or its map)
            sc = min(v['share'], 0.25) * v.get('visible', 1.0) ** 2 * (1.0 if v['in_front'] else 0.6) * hud
            views.append((sc, v, p['piece']))
    views.sort(key=lambda t: -t[0])
    chosen = []
    for sc, v, pc in views:
        if all(abs(v['field'] - c[1]['field']) >= 30 for c in chosen):
            chosen.append((sc, v, pc))
        if len(chosen) == 2:
            break
    tiles = []
    rs = os.path.join(D, 'specs', k + '_reading.png')
    if os.path.exists(rs):
        im = Image.open(rs).convert('RGB')
        tiles.append(label(fit(im.crop((0, 0, im.width // 2 + 20, im.height)), H), 'texels as laid (rows from the foot)'))
    for i, (sc, v, pc) in enumerate(chosen):
        f = v['field']
        for src, nm in ((('gl', 'gl_f%06d.png' % f), 'original GL'), (('lq', 'gl_f%06d.png' % f), 'original LQ')):
            if nm == 'original LQ' and i > 0:
                continue
            path = os.path.join(CAP, *src)
            if not os.path.exists(path):
                continue
            im = Image.open(path).convert('RGB')
            x0, y0, x1, y1 = v['box']
            pw, ph = (x1 - x0) * 0.35 + 30, (y1 - y0) * 0.35 + 30
            bx = (int(max(0, x0 - pw)), int(max(0, y0 - ph)), int(min(1920, x1 + pw)), int(min(1080, y1 + ph)))
            cr = im.crop(bx)
            dr = ImageDraw.Draw(cr)
            dr.rectangle([x0 - bx[0], y0 - bx[1], x1 - bx[0], y1 - bx[1]], outline=(255, 0, 255), width=2)
            tiles.append(label(fit(cr, H), f'{nm} field {f} ({pc[-4:]}, {v["dist_m"]} m)'))
    rp = ref_image(k)
    if rp:
        tiles.append(label(fit(Image.open(rp).convert('RGB'), H), 'reference photo (refs/)'))
    W = sum(t.width for t in tiles) + 6 * len(tiles)
    o = Image.new('RGB', (max(W, 200), H), (20, 20, 20))
    x = 0
    for t in tiles:
        o.paste(t, (x, 0))
        x += t.width + 6
    o.save(os.path.join(D, 'identify', k + '.png'))
    json.dump([{'field': c[1]['field'], 'piece': c[2], 'box': c[1]['box'], 'dist_m': c[1]['dist_m']} for c in chosen], open(os.path.join(D, 'identify', k + '_views.json'), 'w'))
print('SHEETS', len(facts))
