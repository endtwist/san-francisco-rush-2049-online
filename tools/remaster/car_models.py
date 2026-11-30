#!/usr/bin/env python3
"""Higher-detail car bodies for the optional remaster pack, built from the user's own Dreamcast disc.

  car_models.py --dc DISC_DIR --out PACK_DIR [--cars 1-13] [--max-hue 30]

DISC_DIR is a Dreamcast Rush 2049 disc image folder (.gdi + tracks) or a folder of them; each file comes from
the newest disc that has it. The full paint-job set is on the Aug 1 2000 prototype; the v1.000 retail disc
holds the same bytes for the files it has. tools/remaster/build_pack.sh --dc runs this step. Nothing here
contains disc data: everything written goes to PACK_DIR, which is never committed.

Why the Dreamcast cars. The Dreamcast car files (CAR<n>.LZS, n = 1..13) hold the same objects as the N64
car resources (CAR<n>FRAME1, HOOD, SHEEN, TRIM, BRAKE, HULK), in feet with the N64 axes: x 16 is the N64
model unit (1/16 ft), and the bodies match the N64 bounds to a unit or two. They carry 4 to 16 times
the texels. The 13 cars line up with the N64's 13 one for one (CAR<n> = car index n - 1), so wheels,
lights and collision stay where the N64 puts them. The arcade cabinets have only 11 cars, a different
wheel set and liveries with the colours baked in.

Paint. The N64 paints a car with a 256-colour palette whose ramps 32, 64 and 96 come from three of 32
paint colours (car_paint_palette_build). A Dreamcast car has its default livery and paint jobs
CAR<n>PJ1..8 (PJ9..12 repeat PJ5), each replacing the body textures by recoloured copies (<NAME>_<COLOUR>).
For each N64 paint colour k (the body's primary colour, the palette's entry 32) the livery with the
nearest hue is chosen (colour_distance); a paint more than --max-hue degrees from every livery, a dark, dull or pastel paint, a grey
paint with no grey livery of its brightness, and the liveries the review found to read as another colour (REVIEWED_MISMATCH) keep
the N64 body (no file is written for that paint).

Output, PACK_DIR/models/ (the renderer's model library, RHLEModels.swift):
  CAR<n>FRAME1@paint<k>-<s>-<t>.glb  the Dreamcast body in the livery chosen for primary paint k, for each second and third
                              colour s, t that the livery's own colours read as (livery_paint_set): stripes and trim show,
                              so a paint job whose stripes the livery does not have keeps the N64 body (both N64 LODs)
  CAR<n>SHEEN@paint<k>-<s>-<t>.glb    empty: the N64 environment-map shell is the N64 body's shape, so it is not drawn
  CAR<n>HOOD@paint<k>-<s>-<t>.glb     the Dreamcast hood (the N64 draws the hood in no race view; kept consistent)
  textures/CAR<n>/<NAME>.png  the textures, shared by the GLBs (image uri relative to the GLB)
  car_liveries.json           the paint -> livery mapping with the colours and hue distances
"""
import argparse, colorsys, io, json, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'dc'))
import numpy as np
from PIL import Image
import dcobjs, gdfs, lzs, pvrtex

UNITS_PER_FOOT = 16.0            # N64 model units
LIVERIES = range(1, 9)           # PJ1..PJ8; PJ9..PJ12 repeat PJ5 on every disc checked
PARTS = ('FRAME1', 'HOOD')       # drawn with the Dreamcast mesh; SHEEN is written empty

# the N64 paint colours (data 0x801226C0, 32 x RGB): paint_colors, the table car_model_tables_init expands
N64_PAINT = ['f0f0f0', 'aaaaaa', '5a5a5a', '282828', 'dd4156', 'e60000', '8c0000', '540000', '240000', 'c4d6df',
             '6fa0e3', '1b38e5', '081b70', '040e38', '58bb5b', '00a92f', '008224', '005a2a', '3ec1bf', '296855',
             '1b5653', 'e525d0', 'b74ce5', '8313d9', '660fa9', '440a71', 'f0d41d', 'e4be3b', 'e08e1a', '8a6449',
             'c8b4ca', '504136']


class DreamcastCarFiles:
    """The car files of one Dreamcast disc folder (.gdi + tracks) or of a folder of such folders: each file comes from the newest
    disc (IP.BIN release date) that has it, so the v1.000 retail disc comes first and the Aug 1 prototype fills in the paint jobs
    its trimmed dump lacks (the bytes are the same where both have a file)."""

    def __init__(self, root):
        sys.path.insert(0, os.path.join(HERE, 'texpack'))
        from sources import disc_dirs, ip_bin
        discs = []
        for d in disc_dirs(root):
            disc = gdfs.Disc(d)
            discs.append((ip_bin(disc), disc))
        discs.sort(key=lambda x: x[0], reverse=True)
        self.files = {}
        for _, disc in discs:
            for path in disc.files:
                base = path.split('/')[-1].split(';')[0]
                self.files.setdefault(base, (disc, path))

    def car(self, n):
        """CAR<n> and its paint jobs: {'base': bytes, 1: bytes, ...} (decompressed OBJS containers)."""
        out = {}
        for key, fname in [('base', 'CAR%d.LZS' % n)] + [(k, 'CAR%dPJ%d.LZS' % (n, k)) for k in LIVERIES]:
            if fname in self.files:
                disc, path = self.files[fname]
                out[key] = lzs.decode(disc.get(path))
        return out


def decode_textures(container):
    """{name: (rgba (h, w, 4) uint8, has_alpha)} of an OBJS container's TXHD/IMAG."""
    tex = dcobjs.textures(container)
    imag = dcobjs.directory(container)['IMAG']
    out = {}
    for i, t in enumerate(tex):
        pix = '565' if t['fmt'] & 0x100 else '4444'
        end = tex[i + 1]['off'] if i + 1 < len(tex) else imag[0] + imag[1]
        rgba = pvrtex.decode(container, t['off'], t['w'], t['h'], pix, bool(t['w28'] & 0x2000), bool(t['w24'] & 0x04000000), end)
        out[t['name']] = (rgba, pix == '4444')
    return out


def object_triangles(container, name):
    """Triangles of object `name` (LOD 0): list of (positions (3,3), uv (3,2), colour (3,4), texture index or None)."""
    obj = [o for o in dcobjs.objects(container) if o['name'] == name]
    if not obj or not obj[0]['lods']:
        return []
    strips, _ = dcobjs.parse_stream(container, obj[0]['lods'][0]['off'], strict=False)
    tris = []
    for strip in strips:
        for tri in dcobjs.strip_tris(strip):
            uv = np.array([v[1] for v in tri], np.float64)
            for axis in (0, 1):            # the exporter's large U/V offsets (about 5.24e6) come off per triangle
                low = uv[:, axis].min()
                if abs(low) > 64:
                    uv[:, axis] -= np.floor(low)
            tris.append((np.array([v[0] for v in tri], np.float64) * UNITS_PER_FOOT, uv,
                         np.array([[v[2][2], v[2][1], v[2][0], v[2][3]] for v in tri], np.float64) / 255.0, strip.tex))
    return tris


def smooth_normals(tris):
    """Per-corner normals averaged over the corners that share a position (the body is lit by the game's lights)."""
    acc = {}
    faces = []
    for p, _, _, _ in tris:
        n = np.cross(p[1] - p[0], p[2] - p[0])
        faces.append(n)
        for q in p:
            key = tuple(np.round(q, 3))
            acc[key] = acc.get(key, 0) + n
    out = []
    for (p, _, _, _), fn in zip(tris, faces):
        ns = []
        for q in p:
            n = acc[tuple(np.round(q, 3))]
            n = n if np.linalg.norm(n) > 1e-9 else fn
            ns.append(n / max(np.linalg.norm(n), 1e-9))
        out.append(np.array(ns))
    return out


def write_glb(path, tris, normals, texture_names, texture_uri, alpha_names):
    """One primitive per texture; images are files next to the GLB (texture_uri(name) -> uri)."""
    chunks, views, accessors, primitives, materials, images, textures = [], [], [], [], [], [], []

    def view(data, target):
        offset = sum(len(c) for c in chunks)
        chunks.append(data + b'\0' * (-len(data) % 4))
        views.append(dict(buffer=0, byteOffset=offset, byteLength=len(data), target=target))
        return len(views) - 1

    groups = {}
    for i, t in enumerate(tris):
        groups.setdefault(t[3], []).append(i)
    for tex, idx in sorted(groups.items(), key=lambda g: -1 if g[0] is None else g[0]):
        pos = np.concatenate([tris[i][0] for i in idx]).astype('<f4')
        nrm = np.concatenate([normals[i] for i in idx]).astype('<f4')
        uv = np.concatenate([tris[i][1] for i in idx]).astype('<f4')
        col = np.concatenate([tris[i][2] for i in idx]).astype('<f4')
        first = len(accessors)
        accessors.append(dict(bufferView=view(pos.tobytes(), 34962), componentType=5126, count=len(pos), type='VEC3',
                              min=pos.min(0).tolist(), max=pos.max(0).tolist()))
        accessors.append(dict(bufferView=view(nrm.tobytes(), 34962), componentType=5126, count=len(nrm), type='VEC3'))
        accessors.append(dict(bufferView=view(uv.tobytes(), 34962), componentType=5126, count=len(uv), type='VEC2'))
        accessors.append(dict(bufferView=view(col.tobytes(), 34962), componentType=5126, count=len(col), type='VEC4'))
        material = dict(name='untextured', pbrMetallicRoughness=dict())
        if tex is not None and tex < len(texture_names):
            name = texture_names[tex]
            images.append(dict(uri=texture_uri(name)))
            textures.append(dict(source=len(images) - 1, sampler=0))
            material = dict(name=name, pbrMetallicRoughness=dict(baseColorTexture=dict(index=len(textures) - 1)),
                            alphaMode='MASK' if name in alpha_names else 'OPAQUE')
        materials.append(material)
        primitives.append(dict(attributes=dict(POSITION=first, NORMAL=first + 1, TEXCOORD_0=first + 2, COLOR_0=first + 3),
                               material=len(materials) - 1, mode=4))
    binary = b''.join(chunks)
    gltf = dict(asset=dict(version='2.0', generator='tools/remaster/car_models.py'), scene=0, scenes=[dict(nodes=[0])],
                nodes=[dict(mesh=0)], meshes=[dict(primitives=primitives)], accessors=accessors, bufferViews=views,
                buffers=[dict(byteLength=len(binary))], materials=materials, images=images, textures=textures,
                samplers=[dict(magFilter=9729, minFilter=9729, wrapS=10497, wrapT=10497)])
    if not primitives:                     # an empty model: the object is drawn as nothing
        gltf = dict(asset=gltf['asset'], scene=0, scenes=[dict(nodes=[])], nodes=[])
    js = json.dumps(gltf, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4)
    with open(path, 'wb') as f:
        total = 12 + 8 + len(js) + (8 + len(binary) if binary else 0)
        f.write(struct.pack('<III', 0x46546C67, 2, total) + struct.pack('<II', len(js), 0x4E4F534A) + js)
        if binary:
            f.write(struct.pack('<II', len(binary), 0x004E4942) + binary)


def dominant_colour(images):
    """Median RGB of the saturated, not-dark texels (the paint), or of all texels when the livery is grey."""
    px = np.concatenate([a.reshape(-1, 4)[:, :3] for a in images]).astype(float)
    hi, lo = px.max(1), px.min(1)
    paint = px[((hi - lo) / np.maximum(hi, 1) > 0.35) & (hi > 40)]
    if len(paint) < 0.05 * len(px):
        paint = px
    return np.median(paint, 0)


def nearest_paint(rgb):
    """The N64 paint index a texel colour reads as (colour_distance rules; the brightest-matching grey for neutral texels), or None."""
    best = None
    for k, hexrgb in enumerate(N64_PAINT):
        prgb = [int(hexrgb[i:i + 2], 16) for i in (0, 2, 4)]
        ph, ps, pv = hsv(prgb)
        lh, ls, lv = hsv(rgb)
        if ps < 0.25 or pv < 0.12:          # grey paint: neutral texels by brightness
            score = abs(pv - lv) if (ls < 0.25 or lv < 0.12) else None
        else:
            d = colour_distance(prgb, rgb) if ls >= 0.5 and lv >= 0.12 else None
            score = None if d is None or d > 20 else d / 360.0 + abs(pv - lv) * 0.5
        if score is not None and (best is None or score < best[0]):
            best = (score, k)
    return None if best is None else best[1]


def livery_paint_set(images, share=0.08):
    """The N64 paints that cover at least `share` of a livery's painted texels (bright enough to read: value > 0.15). The trim
    colours of an N64 paint job (its second and third) are allowed with this livery only when they are in this set."""
    px = np.concatenate([a.reshape(-1, 4)[:, :3] for a in images]).astype(float)
    px = px[px.max(1) > 38]
    if len(px) > 4000:
        px = px[np.linspace(0, len(px) - 1, 4000).astype(int)]
    counts = {}
    for rgb in px:
        k = nearest_paint(rgb)
        if k is not None:
            counts[k] = counts.get(k, 0) + 1
    return {k for k, c in counts.items() if c >= share * len(px)}


def hsv(rgb):
    return colorsys.rgb_to_hsv(*(np.asarray(rgb, float) / 255.0))


def colour_distance(paint_rgb, livery_rgb):
    """Hue distance in degrees between a paint and a livery, or None when the livery cannot stand for the paint.

    The Dreamcast liveries are vivid, so a chromatic paint takes one only when it is vivid too (saturation >= 0.52 and value >= 0.5:
    the dark, dull and pastel N64 paints read as another colour next to them, by eye in the review sheets). A grey paint takes a grey
    livery of about the same brightness (value within 0.25: white is not chrome-black). A livery whose paint texels are below
    saturation 0.5 (black, chrome, gunmetal) counts as grey: MAGNUM's black PJ8 read as teal by hue alone."""
    ph, ps, pv = hsv(paint_rgb)
    lh, ls, lv = hsv(livery_rgb)
    paint_grey, livery_grey = ps < 0.25 or pv < 0.12, ls < 0.5 or lv < 0.12
    if paint_grey or livery_grey:
        return 0.0 if paint_grey and livery_grey and abs(pv - lv) <= 0.25 else None
    if ps < 0.52 or pv < 0.5:
        return None
    d = abs(ph - lh) * 360.0
    return min(d, 360.0 - d)


# (Dreamcast car, livery) pairs that read as another colour than the N64 paint in the live review sheets although the hue matches:
# the livery paints only stripes or trim and leaves the body white or black.
REVIEWED_MISMATCH = {
    (1, 'PJ5'), (1, 'base'),
}


def build_car(n, containers, models_dir, max_hue):
    base = containers['base']
    textures = decode_textures(base)
    names = list(textures)                 # strip texture index -> name (TXHD order)
    alpha = {k for k, (_, a) in textures.items() if a}
    tex_dir = os.path.join(models_dir, 'textures', 'CAR%d' % n)
    os.makedirs(tex_dir, exist_ok=True)

    liveries = {}                          # livery -> {base texture name: (file name, rgba)}
    liveries['base'] = {k: (k, rgba) for k, (rgba, _) in textures.items()}
    for k in LIVERIES:
        if k not in containers:
            continue
        swap = dict(liveries['base'])
        for name, (rgba, a) in decode_textures(containers[k]).items():
            base_name = name.rsplit('_', 1)[0]
            if base_name in textures:
                swap[base_name] = (name, rgba)
                if a:
                    alpha.add(name)
        liveries['PJ%d' % k] = swap
    # paint jobs that repeat another's textures are one livery
    unique, seen = {}, {}
    for key, swap in liveries.items():
        sig = tuple(sorted(f for f, _ in swap.values()))
        if sig not in seen:
            seen[sig] = key
            unique[key] = swap
    painted = sorted({b for key, swap in unique.items() if key != 'base' for b, (f, _) in swap.items() if f != b})
    colour = {key: dominant_colour([swap[b][1] for b in painted] or [r for _, r in swap.values()]) for key, swap in unique.items()}

    written = set()
    for swap in unique.values():
        for f, rgba in swap.values():
            if f not in written:
                Image.fromarray(rgba, 'RGBA').save(os.path.join(tex_dir, f + '.png'))
                written.add(f)

    meshes = {part: object_triangles(base, 'CAR%d%s' % (n, part)) for part in PARTS}
    normals = {part: smooth_normals(t) for part, t in meshes.items()}
    report = dict(car=n, n64_car_index=n - 1, triangles={p: len(t) for p, t in meshes.items()},
                  texels=sum(r.shape[0] * r.shape[1] for r, _ in textures.values()),
                  liveries={k: '#%02x%02x%02x' % tuple(int(c) for c in colour[k]) for k in unique}, paints={})
    # the N64 paints each livery's own colours read as (its stripes and trim): the second and third colours a swap allows
    livery_paints = {key: livery_paint_set([swap[b][1] for b in painted] or [r for _, r in swap.values()]) for key, swap in unique.items()}
    report['livery_paints'] = {key: sorted(v) for key, v in livery_paints.items()}
    for k, hexrgb in enumerate(N64_PAINT):
        rgb = [int(hexrgb[i:i + 2], 16) for i in (0, 2, 4)]
        scored = [(d, key) for key in unique if (n, key) not in REVIEWED_MISMATCH
                  for d in [colour_distance(rgb, colour[key])] if d is not None]
        best = min(scored) if scored else None
        if best is None or best[0] > max_hue:
            report['paints'][k] = dict(n64='#' + hexrgb, livery=None,
                                       note='no livery within %d degrees: the N64 body is kept' % max_hue)
            continue
        distance, key = best
        trims = livery_paints[key]
        report['paints'][k] = dict(n64='#' + hexrgb, livery=key, hue_distance=round(distance, 1), trim_paints=sorted(trims))
        swap = unique[key]
        uri = lambda name: 'textures/CAR%d/%s.png' % (n, swap[name][0] if name in swap else name)
        for second in trims:
            for third in trims:
                suffix = '@paint%d-%d-%d.glb' % (k, second, third)
                for part in PARTS:
                    if meshes[part]:
                        write_glb(os.path.join(models_dir, 'CAR%d%s%s' % (n, part, suffix)), meshes[part], normals[part], names, uri, alpha)
                write_glb(os.path.join(models_dir, 'CAR%dSHEEN%s' % (n, suffix)), [], [], names, uri, alpha)
    return report


def parse_cars(spec):
    cars = []
    for part in spec.split(','):
        a, _, b = part.partition('-')
        cars += list(range(int(a), int(b or a) + 1))
    return cars


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--dc', required=True, help='Dreamcast disc folder (.gdi + tracks), or a folder of them')
    ap.add_argument('--out', required=True, help='pack folder; models/ is written in it')
    ap.add_argument('--cars', default='1-13', help='Dreamcast car numbers (1-13 = N64 cars 0-12)')
    ap.add_argument('--max-hue', type=float, default=30.0, help='largest hue distance (degrees) of a paint to its livery')
    args = ap.parse_args()
    models_dir = os.path.join(args.out, 'models')
    os.makedirs(models_dir, exist_ok=True)
    for old in os.listdir(models_dir):
        if re.match(r'CAR\d+(FRAME1|HOOD|SHEEN)@paint[\d-]+\.glb$', old):
            os.remove(os.path.join(models_dir, old))
    reports = []
    files = DreamcastCarFiles(args.dc)
    for n in parse_cars(args.cars):
        containers = files.car(n)
        if 'base' not in containers:
            print('CAR%d: not on this disc' % n)
            continue
        r = build_car(n, containers, models_dir, args.max_hue)
        kept = [k for k, p in r['paints'].items() if p['livery'] is None]
        print('CAR%d: body %d triangles, %d texels, %d liveries; N64 paints kept: %s' %
              (n, r['triangles']['FRAME1'], r['texels'], len(r['liveries']), kept or 'none'))
        reports.append(r)
    with open(os.path.join(models_dir, 'car_liveries.json'), 'w') as f:
        json.dump(reports, f, indent=1)


if __name__ == '__main__':
    main()
