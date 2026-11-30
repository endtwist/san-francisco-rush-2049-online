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

Paint. The N64 paints a car with a 256-colour palette whose ramps 32, 64 and 96 come from three of 32 paint
colours (car_paint_palette_build). The Dreamcast has its default livery and paint jobs CAR<n>PJ1..8, each replacing the
body textures by recoloured copies. car_paint.py turns these into paint maps: which texels of each Dreamcast body texture are
the primary, second or third paint (from how the liveries of one design differ, and where the N64 body paints each slot), with
the Dreamcast shading scaled to the N64's brightness. The renderer composes the texture for the call's own three colours, so
every N64 paint triple shows on the Dreamcast body (RHLEModels.swift "Repaintable models").

Output, PACK_DIR/models/ (the renderer's model library, RHLEModels.swift):
  CAR<n>FRAME1@paint.glb     the Dreamcast body (both N64 LODs); materials with a paint map name it in extras.rhle_paint
  CAR<n>SHEEN@paint.glb      empty: the N64 environment-map shell is the N64 body's shape, so it is not drawn
  CAR<n>HOOD@paint.glb       the Dreamcast hood (the N64 draws the hood in no race view; kept consistent)
  textures/CAR<n>/<NAME>.png        the fixed part of a texture (detail, glass, lights; alpha)
  textures/CAR<n>/<NAME>.paint.png  its paint weights: red, green, blue = primary, second, third
  car_paint.json             per car: the design used, the brightness calibration, the region decisions per texture
"""
import argparse, json, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'dc'))
import numpy as np
from PIL import Image
import dcobjs, gdfs, lzs, pvrtex
import car_paint

UNITS_PER_FOOT = 16.0            # N64 model units
LIVERIES = range(1, 9)           # PJ1..PJ8; PJ9..PJ12 repeat PJ5 on every disc checked
PARTS = ('FRAME1', 'HOOD')       # drawn with the Dreamcast mesh; SHEEN is written empty
PAINT_SUFFIX = '@paint'          # <OBJ>@paint.glb: repainted by the renderer with the call's paint colours

# the N64 paint colours (data 0x801226C0, 32 x RGB): paint_colors, the table car_model_tables_init expands (review previews)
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


def write_glb(path, tris, normals, texture_names, texture_uri, alpha_names, paint_uri=None):
    """One primitive per texture; images are files next to the GLB (texture_uri(name) -> uri). paint_uri(name) -> the uri of the
    texture's paint map or None; a material with one names it in extras.rhle_paint."""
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
            if paint_uri and paint_uri(name):
                material['extras'] = dict(rhle_paint=paint_uri(name))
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


# Dreamcast cars (CAR<n>) that keep the N64 body after the live review of every paint (references/remaster-car-models.md
# "Review"), with the reason. None since PAINT_FIXES: MAGNUM, VENOM, CRUSHER, EURO LX and PANTHER were kept until their art was
# corrected there.
REVIEWED_KEEP_N64 = {}


Fix = car_paint.PaintFix
# Reviewed corrections per Dreamcast car (car_paint.PaintFix): where its art differs from the N64's in ways the automatic rules
# read wrong. Rects are in texels of the default livery's texture (size given); heights in N64 model units.
PAINT_FIXES = {
    4: [   # MAGNUM
        Fix('C4_TAIL', 'the rear band and its lines run straight across the tail, around the light pods', rect=(0, 5, 64, 32),
            size=(64, 32), n64=True, fill_along='rows'),
        Fix('C4_TAIL', 'the round tail-light pods stand where the N64 has its red fins: drawn as the Dreamcast lights',
            rect=(6, 5, 27, 27), size=(64, 32), hue=(330, 60), min_chroma=25, unpainted=True),
        Fix('C4_TAIL', 'the pods\' highlights', rect=(6, 5, 27, 27), size=(64, 32), min_lightness=65, unpainted=True),
        Fix('C4_SIDE05', 'the band and its lines around the side vent, as the N64 draws them', n64=True),
        Fix('C4_SIDE06', 'the band\'s end behind the side vent', n64=True),
    ],
    10: [  # VENOM: the N64 paints the rear face from the top of the tail lights (height 34.5) down in its third colour
        Fix('C10_B1', 'the rear face up to the top of the tail lights: third colour, one straight edge', below=34.5, slot='third'),
        Fix('C10_B1', 'the rear face above the tail lights: body colour', above=34.5, slot='primary'),
        Fix('C10_B2', 'the centre of the rear face up to the top of the tail lights: third colour', below=34.5, slot='third'),
        Fix('C10_B2', 'the centre of the rear face above the tail lights: body colour', above=34.5, slot='primary'),
        Fix('C10_BRAKELIGHT', 'the tail lights: no paint', unpainted=True),
        Fix('C10_B3', 'the exhaust tips: chrome, no paint', rect=(40, 4, 64, 18), size=(64, 32), min_lightness=20, unpainted=True),
    ],
    11: [  # CRUSHER
        Fix('C11_COVER', 'the truck bed: the N64\'s black, with the Dreamcast liner\'s grain', colour='n64'),
        Fix('C11_FRONT', 'the windshield: dark glass, no paint showing through', rect=(0, 36, 122, 128), size=(128, 128),
            max_lightness=22, colour=(None, 0, 0)),
        Fix('C11_SIDE02', 'the rear bumper corners: the N64\'s second colour, like its lower body', rect=(64, 0, 124, 20),
            size=(128, 128), slot='second'),
    ],
    12: [  # EURO LX: the rear panel (bumper, its top, the boot face) in C12A_SIDE's lower left quarter
        Fix('C12A_SIDE', 'the rear panel in the N64\'s bands: second-colour bumper, body-colour strip, third-colour boot face; the '
            'Dreamcast\'s dotted decal on the boot face stays in the boot\'s colour', rect=(0, 256, 256, 512), size=(512, 512),
            n64=True, fill_along='rows'),
        Fix('C12A_SIDE', 'the number plate', rect=(84, 300, 170, 340), size=(512, 512), unpainted=True),
        Fix('C12A_SIDE', 'the plate lamps and the boot emblem: chrome', rect=(60, 300, 200, 470), size=(512, 512), min_lightness=70,
            unpainted=True),
        Fix('C12A_SIDE', 'the tail-light bar across the boot', rect=(30, 470, 230, 500), size=(512, 512), hue=(330, 60),
            min_chroma=30, unpainted=True),
    ],
    13: [  # PANTHER: the tail-light cluster sits in C13_BACK (lights at the left, the grille to the right)
        Fix('C13_BACK', 'the grille between the tail lights: neutral dark grey, as the N64\'s', rect=(18, 48, 128, 88), size=(128, 128),
            max_chroma=25, colour=(None, 0, 0)),
        Fix('C13_BACK', 'the outer tail light: amber, as the N64\'s', rect=(18, 48, 47, 86), size=(128, 128), hue=(30, 110),
            min_chroma=15, unpainted=True),
        Fix('C13_BACK', 'the inner tail light: the N64\'s bright red', rect=(45, 54, 72, 82), size=(128, 128), hue=(320, 70),
            min_chroma=12, colour=(42, 66, 50)),
        Fix('C13_BACK', 'the outlets under the bumper: neutral, not the default livery\'s blue', unpainted_only=True,
            hue=(200, 330), colour=(None, 0, 0)),
        Fix('C13_TOP', 'the engine-cover and rear windows: the N64\'s dark grey glass, not blue', unpainted_only=True,
            max_lightness=40, hue=(200, 330), colour=(None, 0, 0)),
        Fix('C13_SIDE', 'the side windows and windshield: dark grey glass', unpainted_only=True, max_lightness=40, hue=(200, 330),
            colour=(None, 0, 0)),
    ],
}


def liveries_of(containers):
    """{livery: {base texture name: rgba}}: 'base' (the default textures) and each paint job PJ<k>, whose <NAME>_<COLOUR> textures
    replace <NAME>. Paint jobs with the same textures as another are dropped."""
    base = {k: rgba for k, (rgba, _) in decode_textures(containers['base']).items()}
    out, seen = {'base': base}, {tuple(sorted(base))}
    for k in LIVERIES:
        if k not in containers:
            continue
        swap, names = dict(base), []
        for name, (rgba, _) in decode_textures(containers[k]).items():
            base_name = name.rsplit('_', 1)[0]
            if base_name in base and rgba.shape == base[base_name].shape:
                swap[base_name] = rgba
                names.append(name)
        if tuple(sorted(names)) not in seen:
            seen.add(tuple(sorted(names)))
            out['PJ%d' % k] = swap
    return out


def build_car(n, containers, models_dir):
    """Write the repaintable body of Dreamcast car n (N64 car n - 1): textures, paint maps and the @paint GLBs. Returns its report."""
    base = containers['base']
    textures = decode_textures(base)
    names = list(textures)                 # strip texture index -> name (TXHD order)
    alpha = {k for k, (_, a) in textures.items() if a}
    tex_dir = os.path.join(models_dir, 'textures', 'CAR%d' % n)
    os.makedirs(tex_dir, exist_ok=True)
    meshes = {part: object_triangles(base, 'CAR%d%s' % (n, part)) for part in PARTS}
    paint = car_paint.CarPaint(liveries_of(containers), names, meshes['FRAME1'], car_paint.N64Body(n - 1), PAINT_FIXES.get(n, ()))
    painted = set()
    for name in names:
        if name in paint.maps:
            fixed, weights = paint.maps[name]
            Image.fromarray(fixed, 'RGBA').save(os.path.join(tex_dir, name + '.png'))
            if weights.any():
                Image.fromarray(weights, 'RGB').save(os.path.join(tex_dir, name + '.paint.png'))
                painted.add(name)
        else:
            Image.fromarray(textures[name][0], 'RGBA').save(os.path.join(tex_dir, name + '.png'))
    uri = lambda name: 'textures/CAR%d/%s.png' % (n, name)
    paint_uri = lambda name: 'textures/CAR%d/%s.paint.png' % (n, name) if name in painted else None
    for part in PARTS:
        if meshes[part]:
            write_glb(os.path.join(models_dir, 'CAR%d%s%s.glb' % (n, part, PAINT_SUFFIX)), meshes[part], smooth_normals(meshes[part]),
                      names, uri, alpha, paint_uri)
    write_glb(os.path.join(models_dir, 'CAR%dSHEEN%s.glb' % (n, PAINT_SUFFIX)), [], [], names, uri, alpha)
    summary = {}
    for name, decisions in paint.report.items():
        counts = {}
        for d in decisions:
            if 'fix' in d:                 # a reviewed correction (PAINT_FIXES): listed by what it is for
                counts.setdefault('fixes', []).append(d)
                continue
            key = 'baked' if d['baked'] else d['slot']
            counts[key] = counts.get(key, 0) + d['texels']
        summary[name] = counts
    return dict(car=n, n64_car_index=n - 1, triangles={p: len(t) for p, t in meshes.items()},
                texels=sum(r.shape[0] * r.shape[1] for r, _ in textures.values()), design=paint.family,
                main_design=max(paint.family.values(), key=lambda g: sum(paint.family[k] == g for k in paint.family)),
                calibration=paint.calibration, textures=summary)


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
    ap.add_argument('--all-cars', action='store_true', help='also write the cars REVIEWED_KEEP_N64 keeps (for review runs)')
    args = ap.parse_args()
    models_dir = os.path.join(args.out, 'models')
    os.makedirs(models_dir, exist_ok=True)
    for old in os.listdir(models_dir):
        if re.match(r'CAR\d+(FRAME1|HOOD|SHEEN)@paint[\d-]*\.glb$', old) or old == 'car_liveries.json':
            os.remove(os.path.join(models_dir, old))
    reports = []
    files = DreamcastCarFiles(args.dc)
    for n in parse_cars(args.cars):
        containers = files.car(n)
        if 'base' not in containers:
            print('CAR%d: not on this disc' % n)
            continue
        if n in REVIEWED_KEEP_N64 and not args.all_cars:
            print('CAR%d: N64 body kept (%s)' % (n, REVIEWED_KEEP_N64[n]))
            reports.append(dict(car=n, n64_car_index=n - 1, kept_n64=REVIEWED_KEEP_N64[n]))
            continue
        r = build_car(n, containers, models_dir)
        print('CAR%d: body %d triangles, %d texels, design %s, brightness %s' % (n, r['triangles']['FRAME1'], r['texels'], '+'.join(r['main_design']),
              ', '.join('%s x%.2f' % (k, v['scale']) for k, v in r['calibration'].items() if v['texels'])))
        reports.append(r)
    with open(os.path.join(models_dir, 'car_paint.json'), 'w') as f:
        json.dump(reports, f, indent=1)


if __name__ == '__main__':
    main()
