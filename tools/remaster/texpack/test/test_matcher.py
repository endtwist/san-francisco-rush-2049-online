#!/usr/bin/env python3
"""Synthetic checks of the texture matcher and the pack selection (no disc data needed):
every orientation round-trips, a key is found as a whole source at a non-integer and non-uniform
scale and as a sub-rectangle at a non-integer scale, the replacement crop reproduces the key, the
search is deterministic, the highest-resolution accepted source wins, and an N64 cut-out keeps its alpha.
Structure search: a recoloured key (other palette, channels mixed) is found by luminance at another scale per
axis and with a crop that wraps past the source edge, its replacement takes the N64 colours, and a smooth
gradient key is not searched."""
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

# structure search: the key is a recoloured (channels mixed and shifted), 4x across / 2x along downscale of a crop
# that runs off the right edge of a repeating source and continues at its left
src3 = art(128, 64)
wide = np.concatenate([src3, src3], 1)
win3 = wide[8:8 + 32, 112:112 + 64]                     # 64 wide from x=112: wraps at x=128
small = down(win3, 16, 16)
mix = np.array([[0.2, 0.5, 0.6], [0.6, 0.3, 0.2], [0.2, 0.2, 0.1]], np.float32)
key3 = small.copy(); key3[..., :3] = np.clip(small[..., :3].astype(np.float32) @ mix + 20, 0, 255).astype(np.uint8)
t3 = matcher.Target('K3', key3)
plain = matcher.match_target(t3, [matcher.Source('dc/T/010_C.png', src3)])
check(not any(texpack.accepted(c) for c in plain), 'recoloured key: the colour search does not accept it')
cs = matcher.match_structure(t3, [matcher.StructureSource('dc/T/010_C.png', src3)], keep=1)
c3 = cs[0] if cs else None
ok = c3 is not None and (c3['sx'], c3['sy']) == (4.0, 2.0) and abs(c3['x'] - 112) <= 4 and abs(c3['y'] - 8) <= 2 and texpack.accepted_structure(c3)
check(ok, 'structure search: 4x / 2x, wrapping crop: %r' % ((c3 and (c3['sx'], c3['sy'], c3['x'], c3['y'], c3['cc'], c3['fit_mae'])),))
if c3:
    rep3 = matcher.extract(src3, c3)
    back3 = down(rep3, 16, 16)
    err3 = np.abs(back3[..., :3].astype(int) - key3[..., :3].astype(int)).mean()
    check(rep3.shape[:2] == (32, 64) and err3 < 8, 'structure replacement (%dx%d) is in the N64 colours (mean error %.1f)' % (rep3.shape[1], rep3.shape[0], err3))
    check(matcher.match_structure(t3, [matcher.StructureSource('dc/T/010_C.png', src3)], keep=1) == cs, 'structure search is deterministic')
yy, xx = np.mgrid[0:16, 0:32]
grad = np.dstack([xx * 7, yy * 9, xx * 3 + yy * 4, np.full((16, 32), 255)]).astype(np.uint8)
check(matcher.match_structure(matcher.Target('G', grad), [matcher.StructureSource('dc/T/011_D.png', art(64, 64))]) == [],
      'structure search: a smooth gradient key is not searched')

# geometry: the replacement is the Dreamcast texture resampled through the N64 -> Dreamcast texel map (2x across with
# a mirror, 4x along, from offset (40, 96), wrapping), and the image picks the voted offset the key shows
import geometry
dc = art(128, 128)
A = np.array([[-2.0, 0.0], [0.0, 4.0]])
off = np.array([40.0, 96.0])
kw, kh = 32, 16
ys, xs = np.mgrid[0:kh * 4, 0:kw * 2].astype(np.float64)
u, v = (xs + 0.5) / 2, (ys + 0.5) / 4
mx = (A[0, 0] * u + off[0] - 0.5) % 128; my = (A[1, 1] * v + off[1] - 0.5) % 128
expect = dc[np.floor(my).astype(int) % 128, np.floor(mx).astype(int) % 128]
gc = dict(kind='geometry', affine=A.tolist(), offset=off.tolist(), dc_size=[128, 128], cw=kw * 2, ch=kh * 4, sx=2.0, sy=4.0)
rep4 = geometry.extract(dc, gc, (kw, kh))
check(rep4.shape[:2] == (kh * 4, kw * 2) and np.abs(rep4.astype(int) - expect.astype(int)).max() <= 1,
      'geometry: the map resamples the Dreamcast texture (mirrored, 2x / 4x, wrapping)')
key4 = down(rep4, kw, kh)
gc2 = dict(gc, offset=[0.0, 0.0])
geometry.refine(gc2, key4, dc, [[8, 32], [40, 96], [72, 0]])
check(gc2['offset'] == [40.0, 96.0] and gc2['lum_cc'] > 0.99, 'geometry: the image picks the voted offset the key shows: %r %r' % (gc2['offset'], gc2['lum_cc']))
gc3 = dict(gc, offset=[0.0, 0.0])
geometry.refine(gc3, key4, dc, [[8, 32]])
check(gc3['offset'] == [40.0, 96.0], 'geometry: an offset no triangle voted for, when the picture fits clearly better: %r' % (gc3['offset'],))
gc5 = dict(gc, offset=[40.0, 96.0])
tinted = key4.copy(); tinted[..., :3] = np.clip(key4[..., :3].astype(int) + [40, -30, 10], 0, 255).astype(np.uint8)
geometry.colour_transfer(gc5, tinted, dc)
means = down(geometry.extract(dc, gc5, (kw, kh)), kw, kh)[..., :3].reshape(-1, 3).mean(0)
check(np.abs(means - tinted[..., :3].reshape(-1, 3).mean(0)).max() < 3, 'geometry: colour transfer moves the mean to the N64 colours')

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
