#!/usr/bin/env python3
"""tools/remaster/ui_blender/ui_models.py -- the front end's UI models (resource 54) as triangle lists, for Blender.

  ui_models.py [--res Rush2049-Mac/Resources/data/res/054_fe_menu_art.bin] --out DIR [NAME ...]

Resource 54 (fe_menu_art) is an OBJS container (references/rom-and-resources.md "Parsing containers") whose OBHD chunk holds
the menus' models: AB_BUTTONG1 (the A / B ball), ARROW_FGG1 / ARROW_BGG1, BUTTONG1 and BUTTON_S0G1..S8G1 (the pills, 80..240
units wide), CURSORG1 (the spinning coin), BAR_*. Each has one level: an F3DEX2 stream (references/display-lists-and-textures.md
"Model display lists") of G_VTX / G_TRI1 / G_TRI2 with the vertex pool before it, in the container's own offsets (the file is
the resource as loaded, before res_slot_fixup makes them absolute).

For each model, DIR/<NAME>.json: {"name", "radius", "triangles": [{"p": [[x, y, z] x3] (model units), "st": [[s, t] x3] (texels:
the stored s10.5 / 32), "rgba": [[r, g, b, a] x3], "tex": TXLD offset bound with DE (null: the caller's texture)}]}.
The output is the game's geometry: write it outside git (the caller's scratch folder).
"""
import argparse, json, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', '..'))
RES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res', '054_fe_menu_art.bin')


def chunks(d):
    off, n = struct.unpack('>II', d[:8])
    off &= 0x7FFFFFFF
    out = {}
    for i in range(n):
        k, o, c = struct.unpack('>4sII', d[off + 12 * i:off + 12 * i + 12])
        out[k.decode()] = (o & 0x7FFFFFFF, c)
    return out


def records(d):
    ob, n = chunks(d)['OBHD']
    for i in range(n):
        r = d[ob + 88 * i:ob + 88 * i + 88]
        name = r[:16].split(b'\0')[0].decode()
        radius = struct.unpack('>f', r[0x10:0x14])[0]
        levels = struct.unpack('>h', r[0x16:0x18])[0]
        dl, pool = struct.unpack('>II', r[0x20:0x28])
        yield name, radius, levels, dl & 0xFFFFFF, pool & 0xFFFFFF


def stream(d, dl):
    """the triangles of one model stream: the F3DEX2 vertex buffer simulated"""
    vb = [None] * 64
    tex = None
    tris = []
    p = dl
    while True:
        w0, w1 = struct.unpack('>II', d[p:p + 8])
        p += 8
        op = w0 >> 24
        if op == 0x01:                       # G_VTX
            n = (w0 >> 12) & 0xFF
            v0 = ((w0 >> 1) & 0x7F) - n
            a = w1 & 0xFFFFFF
            for k in range(n):
                x, y, z, _flag, s, t = struct.unpack('>hhhHhh', d[a + 16 * k:a + 16 * k + 12])
                vb[v0 + k] = ((x, y, z), (s / 32.0, t / 32.0), tuple(d[a + 16 * k + 12:a + 16 * k + 16]))
        elif op in (0x05, 0x06):            # G_TRI1, G_TRI2
            idx = [((w0 >> 16) & 0xFF, (w0 >> 8) & 0xFF, w0 & 0xFF)]
            if op == 0x06:
                idx.append(((w1 >> 16) & 0xFF, (w1 >> 8) & 0xFF, w1 & 0xFF))
            for tri in idx:
                vs = [vb[i // 2] for i in tri]
                tris.append({'p': [v[0] for v in vs], 'st': [v[1] for v in vs], 'rgba': [v[2] for v in vs], 'tex': tex})
        elif op == 0xDE:                     # a texture-load list, called
            tex = w1 & 0xFFFFFF
        elif op == 0xDF:
            break
    return tris


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--res', default=RES)
    ap.add_argument('--out', required=True)
    ap.add_argument('names', nargs='*')
    a = ap.parse_args()
    d = open(a.res, 'rb').read()
    os.makedirs(a.out, exist_ok=True)
    for name, radius, levels, dl, pool in records(d):
        if a.names and name not in a.names:
            continue
        tris = stream(d, dl)
        ps = [v for t in tris for v in t['p']]
        lo = [min(v[i] for v in ps) for i in range(3)]
        hi = [max(v[i] for v in ps) for i in range(3)]
        json.dump({'name': name, 'radius': radius, 'levels': levels, 'triangles': tris},
                  open(os.path.join(a.out, name + '.json'), 'w'))
        print(f'{name}: {len(tris)} triangles, bounds {lo} .. {hi}')


if __name__ == '__main__':
    main()
