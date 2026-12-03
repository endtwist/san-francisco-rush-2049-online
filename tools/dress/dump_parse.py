"""tools/dress/dump_parse.py -- read a RUSH_LOOK_DUMP console log (hle_look.c dump_frame) into the game's world (feet).

Each frame's draw-list positions are (game - eye) * 16 with x negated unless the track is mirrored (HleFrameSpace, hle_forest.c);
the dump prints the eye and that sign before the frame's triangles.
"""
import numpy as np


def parse(path):
    frames = []
    cur = None
    for line in open(path, errors='replace'):
        if line.startswith('[dump] frame'):
            p = line.split()
            cur = {'frame': int(p[2]), 'eye': np.array(list(map(float, p[4:7]))), 'xsign': float(p[8]), 'tris': [], 'keys': []}
            frames.append(cur)
        elif cur is not None and line.startswith('[tri] '):
            p = line.split()
            cur['keys'].append(p[1])
            cur['tris'].append(list(map(float, p[2:11])))
    for f in frames:
        t = np.array(f['tris']).reshape(-1, 3, 3) if f['tris'] else np.zeros((0, 3, 3))
        scale = np.array([f['xsign'], 1.0, 1.0]) / 16.0
        f['tris'] = f['eye'] + t * scale
    return frames
