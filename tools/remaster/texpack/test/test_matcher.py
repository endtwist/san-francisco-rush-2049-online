#!/usr/bin/env python3
"""Synthetic checks of the texture matcher and the pack selection (no disc data needed):
every orientation round-trips, a key is found as a whole source at a non-integer and non-uniform
scale and as a sub-rectangle at a non-integer scale, the replacement crop reproduces the key, the
search is deterministic, the highest-resolution accepted source wins, and an N64 cut-out keeps its alpha."""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import numpy as np
import cv2
import matcher, texpack

fails = 0
def check(ok, what):
    global fails
    print(('PASS ' if ok else 'FAIL ') + what)
    fails += not ok

rng = np.random.default_rng(7)
def art(w, h):
    """smooth random RGB art (structure at several scales), opaque"""
    small = rng.integers(0, 256, (max(2, h // 8), max(2, w // 8), 3), dtype=np.uint8)
    a = cv2.resize(small, (w, h), interpolation=cv2.INTER_CUBIC)
    a = np.clip(a.astype(int) + rng.integers(-12, 12, a.shape), 0, 255).astype(np.uint8)
    return np.dstack([a, np.full((h, w), 255, np.uint8)])

def down(a, w, h):
    return np.dstack([cv2.resize(np.ascontiguousarray(a[..., :3]), (w, h), interpolation=cv2.INTER_AREA),
                      np.full((h, w), 255, np.uint8)])

a = art(32, 16)
check(all(np.array_equal(matcher.unorient(matcher.orient(a, o), o), a) for o in matcher.ORIENTATIONS), 'orient / unorient round trip, 8 orientations')

def best(key_img, srcs, **kw):
    t = matcher.Target('K', key_img)
    c = matcher.match_target(t, [matcher.Source(s, img) for s, img in srcs], **kw)
    return c[0] if c else None

# whole source, non-uniform non-integer ratio (96x80 -> 32x32), stored upside down
src = art(96, 80)
key = matcher.orient(down(src, 32, 32), 'fy')
c = best(key, [('dc/T/000_A.png', src)])
check(c is not None and c['kind'] == 'full' and c['orient'] == 'fy' and (c['cw'], c['ch']) == (96, 80) and c['cc'] > 0.97,
      'whole source at 3 x 2.5, vertical flip: %r' % ((c and (c['kind'], c['orient'], c['cw'], c['ch'], c['cc'])),))

# sub-rectangle at 1.5x: key = 24x24 window (from x=36, y=12) of a 192x96 source, downscaled by 1.5, mirrored
src2 = art(192, 96)
win = src2[12:12 + 36, 36:36 + 36]
key2 = matcher.orient(down(win, 24, 24), 'fx')
c2 = best(key2, [('arcade/T/001_B.png', src2)])
ok = c2 is not None and c2['orient'] == 'fx' and abs(c2['sx'] - 1.5) < 0.01 and abs(c2['x'] - 36) <= 2 and abs(c2['y'] - 12) <= 2
check(ok, 'sub-rectangle at 1.5x, mirrored: %r' % ((c2 and (c2['orient'], c2['sx'], c2['x'], c2['y'], c2['cc'])),))
if c2:
    rep = matcher.extract(src2, c2)
    back = down(rep, 24, 24)
    err = np.abs(back[..., :3].astype(int) - key2[..., :3].astype(int)).mean()
    check(rep.shape[:2] == (36, 36) and err < 6, 'replacement crop (%dx%d) scales back to the key (mean error %.1f)' % (rep.shape[1], rep.shape[0], err))

# determinism
srcs = [('dc/T/%03d.png' % i, art(64, 64)) for i in range(6)] + [('dc/T/999.png', src)]
r1 = matcher.match_target(matcher.Target('K', key), [matcher.Source(s, i) for s, i in srcs])
r2 = matcher.match_target(matcher.Target('K', key), [matcher.Source(s, i) for s, i in reversed(srcs)])
check(r1 == r2 and len(r1) > 0, 'same candidates in the same order whatever the source order')

# selection: highest resolution among accepted, then match quality
cands = [dict(cc=0.99, mae=3, source='arcade/T/a', orient='id', x=0, y=0, cw=64, ch=64),
         dict(cc=0.93, mae=20, source='dc/T/b', orient='fy', x=0, y=0, cw=128, ch=128),
         dict(cc=0.80, mae=5, source='dc/T/c', orient='fy', x=0, y=0, cw=512, ch=512)]
s = texpack.choose('K', cands)
check(s['source'] == 'dc/T/b', 'choose: the 128x128 accepted match over the better 64x64 one; the 512x512 below threshold is not used')
check(texpack.choose('K', cands, ('arcade',))['source'] == 'arcade/T/a', 'choose: per origin')

# alpha: an opaque source keeps the N64 cut-out
import tempfile
from PIL import Image
n64 = art(16, 16); n64[:8, :, 3] = 0
d = tempfile.mkdtemp()
os.makedirs(os.path.join(d, 'sources', 'dc', 'T'))
srcA = art(64, 64)
Image.fromarray(srcA).save(os.path.join(d, 'sources', 'dc', 'T', 'x.png'))
old = texpack.N64_TEXTURES; texpack.N64_TEXTURES = d
Image.fromarray(n64).save(os.path.join(d, 'K.png'))
img = texpack.replacement_image(d, 'K', dict(source='dc/T/x.png', orient='id', x=0, y=0, cw=64, ch=64))
texpack.N64_TEXTURES = old
check(img.shape == (64, 64, 4) and (img[:32, :, 3] == 0).all() and (img[32:, :, 3] == 255).all(), 'opaque source: the N64 cut-out alpha, upsampled')
sys.exit(1 if fails else 0)
