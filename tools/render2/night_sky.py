#!/usr/bin/env python3
"""tools/render2/night_sky.py -- the in-place remaster's night sky (render2/scenes/inplace): a procedural equirect HDR in render2's
.r2hdr format ('R2HF', width, height, 0, then RGBA half floats, row 0 the top; render2/shaders/common.wgsl equirect_uv: u from
atan2(x, -z), v from acos(y)). The game's own night palette (the GL look's sky over track 4): near black at the zenith, a deep royal
blue down to the horizon, a dark ground below it, a moon disc with a soft halo at the scene's moon direction, sparse faint stars.
Generated, not game art.

  night_sky.py OUT.r2hdr [--moon x,y,z] [--size 2048x1024]
"""
import argparse, struct
import numpy as np

ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('--moon', default='-0.2802,0.5736,-0.7698')
ap.add_argument('--size', default='2048x1024')
a = ap.parse_args()
W, H = (int(v) for v in a.size.split('x'))
moon = np.array([float(v) for v in a.moon.split(',')]); moon /= np.linalg.norm(moon)

u = (np.arange(W) + 0.5) / W
v = (np.arange(H) + 0.5) / H
U, V = np.meshgrid(u, v)
phi = (U - 0.5) * 2 * np.pi            # atan2(x, -z)
theta = V * np.pi                      # acos(y)
y = np.cos(theta); s = np.sin(theta)
x = np.sin(phi) * s; z = -np.cos(phi) * s
d = np.stack([x, y, z], -1)

zenith = np.array([0.0012, 0.0022, 0.012])
horizon = np.array([0.020, 0.040, 0.30])
ground = np.array([0.006, 0.008, 0.03])
up = np.clip(y, 0, 1)[..., None]
t = (1 - up) ** 5                       # the blue gathers at the horizon
sky = zenith * (1 - t) + horizon * t
below = np.clip(-y, 0, 1)[..., None]
sky = np.where(y[..., None] >= 0, sky, horizon * np.exp(-below * 12) + ground * (1 - np.exp(-below * 12)))

cosm = np.clip((d * moon).sum(-1), -1, 1)
ang = np.degrees(np.arccos(cosm))
disc = np.clip((2.2 - ang) / 0.25, 0, 1)[..., None]
halo = (np.exp(-ang / 6.0) * 0.06 + np.exp(-ang / 1.5) * 0.25)[..., None]
moon_col = np.array([1.0, 0.97, 0.9])
sky = sky + halo * np.array([0.35, 0.45, 1.0]) * 0.5 + disc * moon_col * 4.0

rng = np.random.default_rng(2049)
n = int(W * H * 0.0006)
sx = rng.integers(0, W, n); sy = rng.integers(0, int(H * 0.42), n)
bright = rng.random(n) ** 6 * 0.6 + 0.02
sky[sy, sx] += bright[:, None] * np.array([0.9, 0.95, 1.0])

rgba = np.concatenate([sky, np.ones((H, W, 1))], -1).astype(np.float16)
with open(a.out, 'wb') as f:
    f.write(b'R2HF' + struct.pack('<III', W, H, 0))
    f.write(rgba.tobytes())
print(f'[night_sky] {a.out}: {W}x{H}, mean radiance {sky.mean((0, 1))}')
