"""tools/render2/v2b_sky.py -- the rebuilt stretch's sky for render2 (sky.r2hdr) from v2b's own world: the colour ramp on the view
direction's height that tools/rebuild/oneframe.py lighting() gives the night (Generated z: 0.48 deep blue (0.05, 0.025, 0.30), 0.53
(0.03, 0.014, 0.23), 0.72 near black (0.006, 0.003, 0.05); constant outside), strength 1, linear radiance as Cycles renders it.

  python3 -I tools/render2/v2b_sky.py OUT.r2hdr

(The scene export wrote the original game's sky colours here instead -- sRGB 8,28,64 overhead, 14,30,40 low -- as linear radiance:
14x darker than v2b's at the horizon, so render2's sky was near black, and with it every unbaked surface's ambient, the fog's sky light
and the wet road's reflection of the sky. phase2_export.py world_sky() reads the same ramp from the blend.)
"""
import math
import struct
import sys

import numpy as np

RAMP = [(0.48, (0.05, 0.025, 0.30)), (0.53, (0.03, 0.014, 0.23)), (0.72, (0.006, 0.003, 0.05))]
W, H = 1024, 512


def main(out):
    y = np.cos((np.arange(H) + 0.5) / H * math.pi)   # row 0 the top: y = 1 (the world's Generated z)
    pos = np.array([p for p, _ in RAMP])
    cols = np.array([c for _, c in RAMP])
    rows = np.stack([np.interp(y, pos, cols[:, c]) for c in range(3)], -1)
    px = np.ones((H, W, 4), np.float32)
    px[..., :3] = rows[:, None, :]
    with open(out, 'wb') as f:
        f.write(b'R2HF' + struct.pack('<III', W, H, 0))
        f.write(px.astype(np.float16).tobytes())
    print('sky: zenith', rows[0].round(4).tolist(), 'horizon', rows[H // 2].round(4).tolist())


if __name__ == '__main__':
    main(sys.argv[1])
