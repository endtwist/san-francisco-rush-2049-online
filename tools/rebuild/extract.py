"""tools/rebuild/extract.py -- the rebuilt stretch's layout from a RUSH_LOOK_DUMP=N RUSH_LOOK_DUMP_ALL=1 console log (hle_look.c
dump_frame): every distinct world triangle the camera's frames drew between two look frames, in the game's world (feet), with its
draw's texture key, depth write, decal flag, forest kind (hle_forest.c: 1 tree, 2 forest wall) and texel uvs; each texture's texels (hle_material.c); and the camera path (eye, heading).

  python3 -I tools/rebuild/extract.py LOG --frames 150:1000 --out layout.npz

The draw list's positions are (game - eye) * 16 with x negated unless the track is mirrored (tools/dress/dump_parse.py); the dump
prints positions to 1/16 ft, so one triangle seen from two frames converts to the same game position within 1/16 ft: triangles are
deduplicated on their vertices rounded to 1/4 ft.
"""
import argparse

import numpy as np


def parse(path, f0, f1):
    cams, tris, meta, uvs, texels = [], [], [], [], {}
    seen = set()
    cur = None
    for line in open(path, errors='replace'):
        if line.startswith('[texel] '):
            p = line.split()
            texels.setdefault(int(p[1], 16), (int(p[2]), int(p[3]), p[4] if len(p) > 4 else ''))
            continue
        if line.startswith('[dump] frame'):
            p = line.split()
            fr = int(p[2])
            cur = None
            if f0 <= fr <= f1:
                cur = (np.array(list(map(float, p[4:7]))), float(p[8]))
                cams.append([fr] + list(map(float, p[4:7])) + list(map(float, p[10:13])) + [float(p[8])])
            continue
        if cur is None:
            continue
        if line.startswith('[tri2] '):
            p = line.split()
            key, zupd, decal, kind = int(p[1], 16), int(p[2]), int(p[3]), int(p[4])
            v = p[5:14]
            uv = list(map(float, p[14:20])) if len(p) >= 20 else [0.0] * 6
        elif line.startswith('[tri] '):
            p = line.split()
            key, zupd, decal, kind = int(p[1], 16), 1, 0, 0
            v = p[2:11]
            uv = [0.0] * 6
        else:
            continue
        if len(v) < 9:
            continue
        t = np.array(list(map(float, v))).reshape(3, 3) * np.array([cur[1], 1, 1]) / 16.0 + cur[0]
        sig = (key,) + tuple(np.round(t * 4).astype(int).ravel())
        if sig in seen:
            continue
        seen.add(sig)
        tris.append(t)
        meta.append((key, zupd, decal, kind))
        uvs.append(uv)
    return np.array(cams), np.array(tris), np.array(meta, dtype=np.uint64), np.array(uvs).reshape(-1, 3, 2), texels


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--frames', default='0:100000')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    f0, f1 = map(int, a.frames.split(':'))
    cams, tris, meta, uvs, texels = parse(a.log, f0, f1)
    tk = np.array(list(texels.keys()), dtype=np.uint64)
    tw = np.array([texels[k][0] for k in texels]); th = np.array([texels[k][1] for k in texels])
    tx = np.array([texels[k][2] for k in texels])
    np.savez_compressed(a.out, cams=cams, tris=tris, meta=meta, uvs=uvs, texkeys=tk, texw=tw, texh=th, texhex=tx)
    print(f'{len(cams)} frames, {len(tris)} triangles, {len(set(meta[:, 0].tolist()))} texture keys')


if __name__ == '__main__':
    main()
