"""tools/rebuild/ingame_review.py -- the in-game review images of the rebuilt stretch: render2 in the game against the original.

  python3 -I tools/rebuild/ingame_review.py R2_DIR GL_DIR LQ_DIR BLENDER_PNG ORIG_PNG TRACE_JSON OUT_DIR

R2_DIR: tools/parity/replay.mjs --mode r2 (r2_f<field>.png and .json: render2's picture and camera, the cars as it placed them);
GL_DIR, LQ_DIR: --mode gl (the original track in the game's high-quality look; and with RUSH_HQ=0, the N64 look), the same drive and
fields. Writes:
  fields_<f>.png          render2 in game | the original (GL HQ) | the N64 look [| the Blender v2b render at 1429]
  corner.mp4, corner_n64.mp4   the corner, every 3rd field: render2 | the original (GL HQ); render2 | the N64 look
  cars_<f>.png            each car render2 places on screen, close: render2 | the original (paint, contact)
  wheels.png              the player's car at fields through the corner, close: render2 | the original
  skids.png               the road behind the cars where the game lays its skid marks: render2 | the original
  physics.json            the player's car as render2 places it against the game's own trace (no renderer): lines and speed
  sbs_<f>.png             full size: render2 | the original (GL HQ), 3840 x 1080, at fields 1150 1381 1429 1489 1600
  buildings/<piece>.png   with GLTF (argv 8, the render2 scene): each rebuilt building face at the field where it is largest on
                          screen, render2 | the original at the same camera, full resolution crops; buildings.png their sheet
"""
import glob
import json
import math
import os
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

R2, GL, LQ, BL, ORIG, TRACE, OUT = sys.argv[1:8]
GLTF = sys.argv[8] if len(sys.argv) > 8 else None
os.makedirs(OUT, exist_ok=True)
FT = 0.3048
O = [5503.5, 122.7, -211.5]
try:
    FONT = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 30)
    SMALL = ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc', 18)
except Exception:
    FONT = SMALL = ImageFont.load_default()


def label(im, t, f=FONT):
    im = im.copy()
    d = ImageDraw.Draw(im)
    d.rectangle((0, 0, d.textlength(t, font=f) + 24, f.size + 16), fill=(0, 0, 0))
    d.text((12, 6), t, fill=(255, 255, 255), font=f)
    return im


def load(d, prefix, f):
    p = os.path.join(d, f'{prefix}_f{f:06d}.png')
    return Image.open(p).convert('RGB') if os.path.exists(p) else None


def project(cam, p):
    """a render2 world point to pixels of render2's frame"""
    e, fw, up = np.array(cam['eye']), np.array(cam['forward']), np.array(cam['up'])
    fw = fw / np.linalg.norm(fw)
    rt = np.cross(fw, up); rt /= np.linalg.norm(rt)
    up = np.cross(rt, fw)
    v = np.array(p) - e
    z = v @ fw
    if z <= 0.5:
        return None
    th = math.tan(cam['fovY'] / 2)
    asp = cam['width'] / cam['height']
    x, y = (v @ rt) / (z * th * asp), (v @ up) / (z * th)
    return ((x + 1) / 2 * cam['width'], (1 - y) / 2 * cam['height'], z)


fields = sorted(int(os.path.basename(p)[4:10]) for p in glob.glob(os.path.join(R2, 'r2_f*.png')))
W, H = 1920, 1080
# fields side by side
for f in (1150, 1429, 1600):
    tiles = [(load(R2, 'r2', f), f'render2 in the game (v2b), field {f}'), (load(GL, 'gl', f), 'the original (GL HQ)'), (load(LQ, 'gl', f), 'the original (N64 look)')]
    if f == 1429:
        tiles.append((Image.open(BL).convert('RGB'), 'Blender v2b render (same camera)'))
    tiles = [(t, s) for t, s in tiles if t is not None]
    sheet = Image.new('RGB', (W, H // 2 * ((len(tiles) + 1) // 2)))
    for i, (t, s) in enumerate(tiles):
        sheet.paste(label(t.resize((W // 2, H // 2)), s), ((i % 2) * W // 2, (i // 2) * H // 2))
    sheet.save(os.path.join(OUT, f'fields_{f}.png'))
    if f == 1429 and os.path.exists(ORIG):
        Image.open(ORIG).convert('RGB').save(os.path.join(OUT, 'orig_1429_n64.png'))
    load(R2, 'r2', f).save(os.path.join(OUT, f'render2_ingame_f{f}.png'))
# full size, side by side
for f in (1150, 1381, 1429, 1489, 1600):
    a, b = load(R2, 'r2', f), load(GL, 'gl', f)
    if a is None or b is None:
        continue
    sh = Image.new('RGB', (2 * W, H))
    sh.paste(label(a, f'render2, field {f}'), (0, 0))
    sh.paste(label(b, 'the original (GL HQ)'), (W, 0))
    sh.save(os.path.join(OUT, f'sbs_{f}.png'))


def building_boxes(path):
    """each rebuilt building face in the render2 scene (nodes of_n64_<key>_<i> with facade materials): its corners (glTF space)"""
    g = json.load(open(path))
    mats = g['materials']
    out = {}

    def walk(ni, M):
        n = g['nodes'][ni]
        T = np.eye(4)
        if 'matrix' in n:
            T = np.array(n['matrix']).reshape(4, 4).T
        else:
            t, r, sc = n.get('translation', [0, 0, 0]), n.get('rotation', [0, 0, 0, 1]), n.get('scale', [1, 1, 1])
            x, y, z, w = r
            R = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                          [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                          [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
            T[:3, :3] = R * np.array(sc)
            T[:3, 3] = t
        M = M @ T
        if 'mesh' in n:
            prims = g['meshes'][n['mesh']]['primitives']
            if any('fac_' in mats[p['material']].get('name', '') for p in prims if 'material' in p):
                lo = np.min([g['accessors'][p['attributes']['POSITION']]['min'] for p in prims], 0)
                hi = np.max([g['accessors'][p['attributes']['POSITION']]['max'] for p in prims], 0)
                cs = np.array([[x, y, z, 1] for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])]) @ M.T
                out[n.get('name', str(ni))] = cs[:, :3]
        for k in n.get('children', []):
            walk(k, M)
    for ni in g['scenes'][g.get('scene', 0)]['nodes']:
        walk(ni, np.eye(4))
    return out


if GLTF:
    bdir = os.path.join(OUT, 'buildings')
    os.makedirs(bdir, exist_ok=True)
    cams = {f: json.load(open(os.path.join(R2, f'r2_f{f:06d}.json'))) for f in fields}
    rows = []
    for name, cs in sorted(building_boxes(GLTF).items()):
        best = None
        for f, cam in cams.items():
            pr = [project(cam, c) for c in cs]
            if any(p is None for p in pr):
                continue
            xs, ys = [p[0] for p in pr], [p[1] for p in pr]
            x0, x1, y0, y1 = max(0, min(xs)), min(W, max(xs)), max(0, min(ys)), min(H, max(ys))
            if x1 - x0 < 40 or y1 - y0 < 40:
                continue
            area = (x1 - x0) * (y1 - y0)
            if best is None or area > best[0]:
                best = (area, f, (int(x0), int(y0), int(x1), int(y1)))
        if best is None:
            continue
        _, f, box = best
        a, b = load(R2, 'r2', f), load(GL, 'gl', f)
        if a is None or b is None:
            continue
        cw, ch = box[2] - box[0], box[3] - box[1]
        sh = Image.new('RGB', (2 * cw + 8, ch))
        sh.paste(a.crop(box), (0, 0))
        sh.paste(b.crop(box), (cw + 8, 0))
        sh = label(sh, f'{name}  field {f}: render2 | original', SMALL)
        sh.save(os.path.join(bdir, f'{name}.png'))
        rows.append(sh)
    if rows:
        T = 900
        thumbs = [r.resize((T, max(1, int(r.height * T / r.width)))) for r in rows]
        sheet = Image.new('RGB', (2 * T + 8, sum((t.height + 8) for t in thumbs[::2]) + 400))
        y = [0, 0]
        for i, t in enumerate(thumbs):
            c = 0 if y[0] <= y[1] else 1
            sheet.paste(t, (c * (T + 8), y[c]))
            y[c] += t.height + 8
        sheet.crop((0, 0, 2 * T + 8, max(y))).save(os.path.join(OUT, 'buildings.png'))
    print('BUILDINGS', len(rows), 'crops in', bdir)
# clips: the corner
for name, ref, pre in (('corner.mp4', GL, 'original (GL HQ)'), ('corner_n64.mp4', LQ, 'original (N64 look)')):
    tmp = os.path.join(OUT, '_frames')
    os.makedirs(tmp, exist_ok=True)
    k = 0
    for f in fields:
        a, b = load(R2, 'r2', f), load(ref, 'gl', f)
        if a is None or b is None:
            continue
        fr = Image.new('RGB', (W, H // 2))
        fr.paste(label(a.resize((W // 2, H // 2)), f'render2 (v2b)  field {f}', SMALL), (0, 0))
        fr.paste(label(b.resize((W // 2, H // 2)), pre, SMALL), (W // 2, 0))
        fr.save(os.path.join(tmp, f'{k:04d}.png'))
        k += 1
    subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-framerate', '20', '-i', os.path.join(tmp, '%04d.png'), '-c:v', 'libx264',
                    '-pix_fmt', 'yuv420p', '-crf', '20', os.path.join(OUT, name)], check=True)
    for p in glob.glob(os.path.join(tmp, '*.png')):
        os.remove(p)
    os.rmdir(tmp)
# cars: each car close at 1429 (paint, contact)
for f in (1429, 1450):
    cam = json.load(open(os.path.join(R2, f'r2_f{f:06d}.json')))
    a, b = load(R2, 'r2', f), load(GL, 'gl', f)
    crops = []
    for c in cam['cars']:
        w = c['world']
        pr = project(cam, (w[12], w[13] + 0.6, w[14]))
        if pr is None or not (0 < pr[0] < W and 0 < pr[1] < H):
            continue
        s = int(min(420, max(140, 2600 / pr[2])))
        box = (int(pr[0] - s), int(pr[1] - s * 0.7), int(pr[0] + s), int(pr[1] + s * 0.6))
        crops.append((c['index'], box))
    if crops:
        T = 420
        sheet = Image.new('RGB', (T * 2 + 8, (T * 3 // 4 + 8) * len(crops)))
        for i, (ci, box) in enumerate(crops):
            for j, (im, s) in enumerate(((a, 'render2'), (b, 'original'))):
                sheet.paste(label(im.crop(box).resize((T, T * 3 // 4)), f'car {ci} {s}', SMALL), (j * (T + 8), i * (T * 3 // 4 + 8)))
        sheet.save(os.path.join(OUT, f'cars_{f}.png'))
# the player's wheels through the corner
picks = [f for f in fields if f >= 1380][::8][:8]
T = 480
sheet = Image.new('RGB', (T * 2 + 8, (T * 9 // 16 + 8) * len(picks)))
for i, f in enumerate(picks):
    cam = json.load(open(os.path.join(R2, f'r2_f{f:06d}.json')))
    near = min(cam['cars'], key=lambda c: np.linalg.norm(np.array(c['world'][12:15]) - np.array(cam['eye'])))
    pr = project(cam, (near['world'][12], near['world'][13] + 0.4, near['world'][14]))
    cx, cy = (pr[0], pr[1]) if pr else (W / 2, H * 0.62)
    box = (int(cx - 260), int(cy - 110), int(cx + 260), int(cy + 180))
    for j, (d, pre, s) in enumerate(((R2, 'r2', 'render2'), (GL, 'gl', 'original'))):
        im = load(d, pre, f)
        if im is not None:
            sheet.paste(label(im.crop(box).resize((T, T * 9 // 16)), f'{s} field {f}', SMALL), (j * (T + 8), i * (T * 9 // 16 + 8)))
sheet.save(os.path.join(OUT, 'wheels.png'))
# skid marks: the road behind the pack at the start (the game lays them as the cars pull away) and through the corner
picks = [1165, 1171, 1177, 1402, 1429, 1459]   # (fields the replay sampled: 1147 + 3k)
sheet = Image.new('RGB', (T * 2 + 8, (T * 9 // 16 + 8) * len(picks)))
for i, f in enumerate(picks):
    box = (360, 560, 1560, 1080)
    for j, (d, pre, s) in enumerate(((R2, 'r2', 'render2'), (GL, 'gl', 'original'))):
        im = load(d, pre, f)
        if im is not None:
            sheet.paste(label(im.crop(box).resize((T, T * 9 // 16)), f'{s} field {f}', SMALL), (j * (T + 8), i * (T * 9 // 16 + 8)))
sheet.save(os.path.join(OUT, 'skids.png'))
# physics: render2's placement of the player's car against the game's own trace (no renderer)
tr = {x['field']: x for x in json.load(open(TRACE))['fields']}
res = {}
for shift in range(0, 7):
    ds = []
    for f in fields:
        cam = json.load(open(os.path.join(R2, f'r2_f{f:06d}.json')))
        t = tr.get(f - shift)
        if not t or not cam.get('cars'):
            continue
        rc = np.array([(O[0] - c['world'][12] / FT, O[2] + c['world'][14] / FT) for c in cam['cars']])
        ds.append(float(np.min(np.linalg.norm(rc - np.array(t['pos'])[[0, 2]], axis=1))))
    res[shift] = {'median_ft': float(np.median(ds)), 'p95_ft': float(np.percentile(ds, 95)), 'max_ft': float(np.max(ds)), 'n': len(ds)}
json.dump({'note': 'the player car as render2 placed it (its body transform, game feet) against tools/parity/record.sh\'s trace of the '
           'same drive run natively without any renderer: horizontal distance to the nearest render2 car, per field shift (the web page '
           'and the native bridge number fields differently)', 'by_shift': res}, open(os.path.join(OUT, 'physics.json'), 'w'), indent=1)
print('REVIEW', OUT, json.dumps(res[min(res, key=lambda k: res[k]['median_ft'])]))
