"""tools/render2/scene_install.py -- a render2 scene's export copied into its folder in the game: only the files its render2.json and glTF
name (render2.json, the model and its buffers and images, the sky, the LUT, the lightmap, fog, probes).

  python3 -I tools/render2/scene_install.py EXPORT_DIR SCENE_DIR
"""
import json
import os
import shutil
import sys

src, dst = sys.argv[1:3]
m = json.load(open(os.path.join(src, 'render2.json')))
files = {'render2.json', m['model']}
for k in ('sky', 'lut', 'fog'):
    if isinstance(m.get(k), str):
        files.add(m[k])
lm = m.get('lightmap')
files |= set([lm] if isinstance(lm, str) else (lm or []))
files |= set(m.get('probe_images', []))
g = json.load(open(os.path.join(src, m['model'])))
files |= {b['uri'] for b in g.get('buffers', []) if 'uri' in b} | {i['uri'] for i in g.get('images', []) if 'uri' in i}
tot = 0
for f in sorted(files):
    s = os.path.join(src, f)
    if not os.path.exists(s):   # (the LUT and the like: already in the scene's folder)
        if os.path.exists(os.path.join(dst, f)):
            continue
        raise SystemExit('missing ' + f)
    os.makedirs(os.path.dirname(os.path.join(dst, f)) or dst, exist_ok=True)
    shutil.copy2(s, os.path.join(dst, f))
    tot += os.path.getsize(s)
print('INSTALLED', len(files), 'files', round(tot / 2 ** 20, 1), 'MB ->', dst)
