"""tools/contact/flicker.py -- how much of a held-still render2 picture flickers (tools/contact/flicker.mjs's frames).

  python3 -I tools/contact/flicker.py DIR OUT.json [--skip 4] [--label NAME]

Per held field (DIR/f<field>_<k>.png): frames after the first SKIP (the temporal filter settling) compared pixel by pixel: a pixel
flickers when its luminance swings more than 24 / 255 between frames with nothing moving. Counted over the lower half (the road, the
cars' wheels) and the whole frame; DIR/flicker_<field>.png shows them in red over the picture.
"""
import glob
import json
import os
import re
import sys

import numpy as np
from PIL import Image


def main():
    d, outp = sys.argv[1], sys.argv[2]
    skip = int(sys.argv[sys.argv.index('--skip') + 1]) if '--skip' in sys.argv else 4
    label = sys.argv[sys.argv.index('--label') + 1] if '--label' in sys.argv else ''
    by = {}
    for p in sorted(glob.glob(os.path.join(d, 'f*_*.png'))):
        m = re.match(r'f(\d+)_(\d+)\.png', os.path.basename(p))
        by.setdefault(int(m.group(1)), []).append(p)
    res = {'label': label, 'threshold_255': 24, 'fields': {}}
    for f, ps in sorted(by.items()):
        ims = [np.asarray(Image.open(p).convert('RGB'), np.float32) / 255 for p in ps[skip:]]
        if len(ims) < 3:
            continue
        L = np.stack([im @ np.array([0.2126, 0.7152, 0.0722], np.float32) for im in ims])
        swing = L.max(0) - L.min(0)
        flick = swing > 24 / 255
        h = flick.shape[0]
        res['fields'][f] = {'frames': len(ims), 'flicker_lower_half': float(flick[h // 2:].mean()), 'flicker_whole': float(flick.mean()),
                            'pixels_lower_half': int(flick[h // 2:].sum())}
        vis = (ims[-1] * 0.6 * 255).astype(np.uint8)
        vis[flick] = [255, 0, 0]
        Image.fromarray(vis).save(os.path.join(d, f'flicker_{f}.png'))
        print(f'[flicker] {label} field {f}: {len(ims)} frames, flickering pixels lower half {flick[h // 2:].mean() * 100:.3f} %, whole {flick.mean() * 100:.3f} %')
    json.dump(res, open(outp, 'w'), indent=1)


if __name__ == '__main__':
    main()
