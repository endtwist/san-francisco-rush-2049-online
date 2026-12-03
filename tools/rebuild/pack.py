"""tools/rebuild/pack.py -- the runtime's files from build_bake.py's export: the lightmap PNG as JPEG, both files into
Rush2049-Mac/Resources/rebuild/ (git-ignored), and their sizes (as downloaded, and gzip'd as a server would send them).

  python3 -I tools/rebuild/pack.py EXPORT_DIR [--quality 90]
"""
import gzip
import os
import shutil
import sys

from PIL import Image

src = sys.argv[1]
q = int(sys.argv[sys.argv.index('--quality') + 1]) if '--quality' in sys.argv else 90
dst = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'Rush2049-Mac', 'Resources', 'rebuild')
os.makedirs(dst, exist_ok=True)
# the lightmap in 2 x 2 tiles of 2048 (the runtime decodes and compresses one tile at a time, inside the game's memory zone)
lm = Image.open(os.path.join(src, 'track4_lightmap.png')).convert('RGB')
T = lm.width // 2
for k in range(4):
    lm.crop(((k % 2) * T, (k // 2) * T, (k % 2 + 1) * T, (k // 2 + 1) * T)).save(os.path.join(dst, f'track4_lightmap_{k}.jpg'), quality=q, optimize=True)
old = os.path.join(dst, 'track4_lightmap.jpg')
if os.path.exists(old):
    os.remove(old)
shutil.copy(os.path.join(src, 'track4_rebuild.glb'), dst)
stale = os.path.join(dst, 'track4_lightmap.png')
if os.path.exists(stale):
    os.remove(stale)
for f in ('track4_rebuild.glb', 'track4_lightmap_0.jpg', 'track4_lightmap_1.jpg', 'track4_lightmap_2.jpg', 'track4_lightmap_3.jpg', 'track4_stretch.json'):
    p = os.path.join(dst, f)
    raw = open(p, 'rb').read()
    print(f'{f}: {len(raw) / 1e6:.2f} MB, gzip {len(gzip.compress(raw, 9)) / 1e6:.2f} MB')
