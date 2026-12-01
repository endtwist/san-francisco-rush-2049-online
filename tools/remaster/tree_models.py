#!/usr/bin/env python3
"""Model trees for the optional remaster pack, built from the owner's downloaded tree packs.

  tree_models.py --src ~/Downloads/trees [--out PACK_DIR] [--blender PATH] [--only ID[,ID...]]
  tree_models.py --maps-only [--out PACK_DIR]

PACK_DIR defaults to the pack the repository ships, Rush2049-Mac/Resources/pack: the Mac app and the GL hosts use it by default,
and web/build.sh bundles it (rush2049_pack.data, at /res/pack). --maps-only rewrites trees.json from the trees already built
there (the game-texture tables below changed, no model did): no Blender, no SRC.

SRC holds the packs as downloaded (zips and one .blend, CREDITS.md in the output names them). Each zip is extracted into a
new empty folder under a temporary directory; Blender opens or imports the sources headless with --disable-autoexec (nothing
inside a pack is run) and tree_models_blender.py writes each tree. Nothing from SRC is committed: everything goes to
PACK_DIR/models/trees/.

Output, PACK_DIR/models/trees/ (the renderer's model forest, RHLEForestModels.swift):
  <id>/lod0.glb, lod1.glb          the tree, Y up, the trunk's foot at the origin, 1 unit tall; LOD0 within the near budget,
                                   LOD1 simplified (decimated, or the pack's own coarser mesh)
  <id>/<id>_<material>.png         base colour with the cut-out in alpha, transparent texels dilated, foliage <= 512 px and bark
                                   <= 256 px, palette PNG (pngquant); a texture another tree has already: that tree's file
  <id>/impostor_color.png, impostor_normal.png
                                   8 views round the trunk (4 x 2 tiles of 128 px), colour (palette PNG) and the GLB-frame normal
  trees.json                       the models (materials: texture, mean colour, foliage or bark; radius; crown; impostor),
                                   the game's tree textures (tile-0 key) and forest walls mapped to their models
  CREDITS.md                       each pack's file and source; licence fields for the owner to fill in
"""
import argparse, hashlib, json, os, shutil, subprocess, sys, tempfile, zipfile

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))

# The packs: file in SRC, what it is, where it came from (licences: none were included; the owner fills them in).
PACKS = {
    'mmc': dict(file='low-poly-trees-flowers-and-grass(1).zip', source='source/mmc-trees-flowers-grass.fbx',
                title='Low poly trees, flowers and grass (mmc-trees-flowers-grass.fbx)'),
    'pinetrio': dict(file='pine-tree-trio-free-download.zip', source='source/PineTreeTrio.fbx',
                     title='Pine Tree Trio (PineTreeTrio.fbx)'),
    'lowpolyfree': dict(file='low-poly-trees-free.zip', source='source/LowPolyTrees.blend', title='Low Poly Trees (LowPolyTrees.blend)'),
    'christmas': dict(file='christmass_trees_pack.blend', source=None, title='Christmas trees pack (christmass_trees_pack.blend)'),
    'fir': dict(file='4m7qrzwizbnk-fir.zip', source='fir.obj', textures=[''], title='Fir (fir.obj)',
                assign={'New_Material_4__simple_quad_': ['branch.png', True], 'Trunk_bark': ['bark.jpg', False]}),
    'stylizedpine': dict(file='stylized_pinetree.zip', source='source/pinetree.fbx', title='Stylized pine tree (pinetree.fbx)'),
    'palms': dict(file='palm-tree-pack-lowpoly.zip', source='source/PalmLOWPack.zip/PalmLOWPack.fbx',
                  textures=['textures', 'source/PalmLOWPack.zip'], aliases={'trunk': 'trunk1k.png'},
                  title='Palm tree pack, low poly (PalmLOWPack.fbx inside source/PalmLOWPack.zip)'),
    'forestpack': dict(file='low-poly-forest-tree-pack.zip',
                       source='source/LOW POLY FOREST TREE PACK.rar/FOREST_TREE_PACK/SOURCE/Tree_Pack.fbx',
                       textures=['source/LOW POLY FOREST TREE PACK.rar/FOREST_TREE_PACK/TEXTURES/TREES_HIGH_POLY',
                                 'source/LOW POLY FOREST TREE PACK.rar/FOREST_TREE_PACK/TEXTURES/TREES_LOW_POLY'],
                       assign={'Tree_Trunk_01': ['Tree_Trunk_01_Diffuse.png', False], 'Tree_Trunk_02': ['Tree_Trunk_02_Diffuse.png', False]},
                       title='Low poly forest tree pack (Tree_Pack.fbx inside source/LOW POLY FOREST TREE PACK.rar)'),
    'bushpack': dict(file='trees-and-bush-pack-lowpoly.zip', source='source/TreesBushLOW.fbx',
                     title='Trees and bush pack, low poly (TreesBushLOW.fbx): not used (its trees are crossed cards)'),
}

# The trees taken from each pack: id, the source object, the pack's own coarser mesh (if any), triangle budgets.
TREES = {
    'mmc': [
        ('broad_stylized01', 'tree-stylized-01', None),
        ('broad_green04', 'tree-stylized-04-green', None),
        ('broad_autumn_brown05', 'tree-stylized-05-autumn-brown', None),
        ('broad_autumn_yellow03', 'tree-stylized-03-autumn-yellow', None),
        ('broad_dry02', 'tree-stylized-02-dry', None),
    ],
    'pinetrio': [
        ('pine_full', 'pine_tree', None),
        ('pine_round', 'pine_tree.002', None),
        ('pine_sparse', 'pine_tree.001', None),
    ],
    'lowpolyfree': [
        ('cypress_a', 'Tree', None),
        ('cypress_b', 'Tree-1', None),
        ('cypress_c', 'Tree-2', None),
    ],
    'christmas': [   # the pack's LOD1 is our near mesh, its LOD2 our simplified one
        ('fir_1', 'Christmas tree_LOD1', 'Christmas tree_LOD2'),
        ('fir_2', 'Christmas tree_2_LOD1', 'Christmas tree_2_LOD2'),
        ('fir_3', 'Christmas tree_3_LOD1', 'Christmas tree_3_LOD2'),
        ('fir_4', 'Christmas tree_4_LOD1', 'Christmas tree_4_LOD2'),
        ('fir_5', 'Christmas tree_5_LOD1', 'Christmas tree_5_LOD2'),
        ('fir_6', 'Christmas tree_6_LOD1', 'Christmas tree_6_LOD2'),
    ],
    'fir': [('fir_cards', 'fir', None)],
    'stylizedpine': [('pine_stylized', 'Cube', None)],
    'palms': [('palm_a', 'PALMLOW', None), ('palm_b', 'PALMLOW2', None), ('palm_c', 'PALMLOW3', None)],
    'forestpack': [   # four trees whose trunk and branches are separate objects, and eight ready-made far trees (crossed cards)
        ('forest_tall', ['Tree_Trunk_01.001', 'Tree_Branches_01'], None),
        ('forest_mid', ['Tree_Trunk_01.002', 'Tree_Branches_01.002'], None),
        ('forest_small', ['Tree_Trunk_01', 'Tree_Branches_01.001'], None),
        ('forest_autumn', ['Tree_Trunk_02', 'Tree_Branches_02'], None),   # an orange broadleaf
    ] + [(f'forest_far_{k + 1}', 'Background_Tree_Atlas' + ('' if k == 0 else f'.{k:03d}'), None) for k in range(8)],
}
LOD0_TRIS, LOD1_TRIS = 7000, 700
# Fuller crowns: each leaf card scaled about its centre (the broadleaves' crowns are sparse beside the game's dense art).
FOLIAGE_FILL = {'broad_stylized01': 1.4, 'broad_green04': 1.4, 'broad_autumn_brown05': 1.3, 'broad_autumn_yellow03': 1.3,
                'forest_autumn': 1.3, 'fir_5': 1.25, 'fir_6': 1.25}
# Bark materials whose texture carries a cut-out (so they would be taken for foliage) and whose name does not say bark.
BARK_MATERIALS = {'broad_green04': ['tree-04']}
# The shipped textures (the web page downloads the pack): the longer side of a foliage and a bark texture, and an impostor view's tile.
FOLIAGE_PX, BARK_PX, IMPOSTOR_TILE_PX = 512, 256, 128
# pngquant's quality range for the colour textures (palette PNG with alpha: libimagequant's dithered 256 colours); the impostor
# normal maps stay true colour (quantised normals band in the lighting).
QUANTISE_QUALITY = '70-95'

# Game tree textures (tile-0 key, as RHLEForestCatalog) -> models. Keys left out keep the game's cards (no good model):
# umbrella pines DC68FEB75B32EAE2 / 910605771435C1BA, the birches 04C48B7E06843C40 / 934F6F1C0AC1E1AB, the half tree
# 11B56261F8BA69A7 (tracks 1, 2: a split picture, no trunk in it), and stunt 3's cacti 742AA6713F7EB702 / C053E4A2C37776D3 (not in
# the catalog: no cactus model). (AA30779771C63B24 is the gold coin, not a tree.)
# the game's dense layered firs: the densest conifers (the pine trio's wispy branches turn to mist under motion blur close up;
# the Christmas firs filled out)
FIRS = ['forest_mid', 'forest_small', 'fir_cards', 'fir_5', 'fir_6', 'pine_stylized']
SPECIES = {
    'DF104537324CEF21': FIRS, '72D269A74C4B9EEB': FIRS, 'A800C505A3A256D7': FIRS,
    '8B44DF6C1EE7798D': ['pine_sparse'],
    '507FA5BC03278EA3': ['broad_green04'], '3B6DA6709950890D': ['broad_green04'],
    '173F77FCFE18CB4E': ['broad_stylized01'], '74F74F02E76E112B': ['broad_stylized01'],
    '6BD125F20FA15D86': ['broad_stylized01'], '403F415644727DD5': ['broad_stylized01'],
    'A16C85AF7ED681EA': ['broad_green04', 'broad_stylized01'],
    'B5253340A1D833B3': ['broad_autumn_brown05'],
    '97253C1C14F9CA21': ['broad_green04'],
    '737C77ABE8C6D1A4': ['palm_a', 'palm_b', 'palm_c'],
    '751E15ADFD210AE3': ['broad_green04', 'broad_stylized01'],     # track 4's street trees (N64 art only)
    '0389603161FC28EB': ['broad_stylized01', 'broad_green04'],     # track 2's tall broadleaf over the pavement
    '27CA0C8AA8FF80C2': ['cypress_a', 'cypress_b', 'cypress_c'],   # track 3's cypress
    '6928450A9B9B7C24': ['cypress_a', 'cypress_b', 'cypress_c'],   # track 2's and battle 7's cypress
    'E7FD813C8AC981EF': ['broad_autumn_yellow03'],                 # track 1's small yellow flat-topped tree
}
# Forest walls (strip key) -> the trees of their rows.
# conifer walls: the forest pack's tall conifers first (the owner's choice for the walls), with the firs for variety
CONIFER_WALL = ['forest_tall', 'forest_mid', 'forest_small', 'forest_tall', 'forest_mid', 'fir_1', 'fir_2', 'fir_3', 'fir_6']
# their far rows: the forest pack's ready-made far trees
CONIFER_WALL_FAR = [f'forest_far_{k}' for k in (1, 3, 4, 6, 7, 8)]   # (2 and 5 are yellow broadleaves)
WALLS = {
    '18BA175BA2D14107': CONIFER_WALL, '4264D711BA707EF1': CONIFER_WALL, 'A5E1CFEBE70D763D': CONIFER_WALL,
    '958D91694FFC4166': CONIFER_WALL,
    '37FA2D82FB78C85B': CONIFER_WALL, 'C66A8D09260BA875': CONIFER_WALL,   # track 5 and battle 3 (an end piece, a strip)
    '38F27B8E8A824DEA': ['broad_green04', 'broad_stylized01', 'broad_autumn_brown05', 'broad_autumn_yellow03', 'forest_autumn'],
    'D20126E512688591': ['broad_green04', 'broad_stylized01', 'broad_green04'],   # track 2's leafy strip end (green, no autumn)
}
# Forest walls -> the trees of their back row (default: the same as the front rows).
WALLS_FAR = {k: CONIFER_WALL_FAR for k, v in WALLS.items() if v is CONIFER_WALL}


def find_blender(given):
    for p in [given, os.environ.get('BLENDER'), '/Applications/Blender.app/Contents/MacOS/Blender', shutil.which('blender')]:
        if p and os.path.exists(p): return p
    sys.exit('tree_models.py: Blender not found (--blender PATH)')


def dilate(path, rounds=16):
    """Spread the colour of opaque texels into the transparent ones (no dark fringe when filtered); alpha unchanged."""
    im = np.asarray(Image.open(path).convert('RGBA')).astype(np.float32)
    rgb, a = im[..., :3].copy(), im[..., 3]
    known = a >= 128
    if known.all() or not known.any(): return
    for _ in range(rounds):
        acc = np.zeros_like(rgb); cnt = np.zeros(a.shape, np.float32)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            k = np.roll(known, (dy, dx), (0, 1)); c = np.roll(rgb, (dy, dx), (0, 1))
            acc += c * k[..., None]; cnt += k
        grow = (~known) & (cnt > 0)
        rgb[grow] = acc[grow] / cnt[grow][:, None]
        known = known | grow
        if known.all(): break
    rgb[~known] = rgb[known].mean(axis=0)
    Image.fromarray(np.dstack([rgb, a]).clip(0, 255).astype(np.uint8), 'RGBA').save(path)


def shrink(path, longest):
    """Downscale the image so its longer side is at most `longest` (Lanczos); its size afterwards (unchanged when small enough)."""
    im = Image.open(path)
    w, h = im.size
    scale = longest / max(w, h)
    if scale >= 1: return [w, h]
    size = [max(1, round(w * scale)), max(1, round(h * scale))]
    im.convert('RGBA').resize(size, Image.LANCZOS).save(path, optimize=True)
    return size


def quantise(path):
    """A colour texture as a palette PNG (pngquant: 256 colours with alpha, dithered) with 8 bits per index, which both PNG readers
    take (the GL hosts' png_decode reads 8-bit PNGs only). Kept as it was when pngquant cannot reach the quality or the file would
    grow (its exit codes 98 and 99 leave the file untouched)."""
    if Image.open(path).mode == 'P': return
    subprocess.run(['pngquant', '--force', '--skip-if-larger', '--quality', QUANTISE_QUALITY, '--speed', '1', '--strip',
                    '--output', path, path], timeout=300)
    with open(path, 'rb') as f: bit_depth = f.read(25)[24]   # IHDR: a small palette gets 1, 2 or 4 bits from pngquant
    if bit_depth != 8: Image.open(path).save(path, bits=8, optimize=True)


def texels_key(path):
    im = Image.open(path).convert('RGBA')
    return (im.size, hashlib.sha1(im.tobytes()).hexdigest())


def web_textures(out, metas):
    """Every built tree's textures at their shipped size (FOLIAGE_PX, BARK_PX, IMPOSTOR_TILE_PX), the colour ones quantised, and a
    texture with the same texels in several trees (the christmas pack's firs, the forest pack's far atlases) kept once: the others'
    materials name the first one's file by its path in models/trees and their copies are removed. Running it again changes nothing."""
    if not shutil.which('pngquant'): sys.exit('tree_models.py: pngquant not found (brew install pngquant)')
    first_by_texels = {}
    for tid, meta in metas.items():
        for m in meta['materials'].values():
            if '/' in m['texture']:   # already another tree's file
                first_by_texels.setdefault(texels_key(os.path.join(out, m['texture'])), m['texture'])
                continue
            path = os.path.join(out, tid, m['texture'])
            m['size'] = shrink(path, FOLIAGE_PX if m['foliage'] else BARK_PX)
            quantise(path)   # before comparing: a tree rebuilt alone (--only) then matches the quantised first copy
            key = texels_key(path)
            if key in first_by_texels:
                os.remove(path)
                m['texture'] = first_by_texels[key]
            else:
                first_by_texels[key] = f'{tid}/{m["texture"]}'
        imp = meta['impostor']
        for name in ('color', 'normal'):
            shrink(os.path.join(out, tid, imp[name]), IMPOSTOR_TILE_PX * max(imp['grid']))
        imp['tile'] = min(imp['tile'], IMPOSTOR_TILE_PX)
        quantise(os.path.join(out, tid, imp['color']))
        with open(os.path.join(out, tid, 'tree.json'), 'w') as f: json.dump(meta, f, indent=1)


def extract(zip_path, folder):
    """Extract a downloaded zip (or rar, with bsdtar) into `folder` (new and empty), refusing paths that leave it."""
    os.makedirs(folder)
    if zip_path.endswith('.rar'):
        names = subprocess.run(['bsdtar', '-tf', zip_path], capture_output=True, text=True, check=True, timeout=600).stdout.splitlines()
        for n in names:
            if os.path.isabs(n) or '..' in n.split('/'): sys.exit(f'unsafe path in {zip_path}: {n}')
        subprocess.run(['bsdtar', '-xf', zip_path, '-C', folder], check=True, timeout=600)
        return
    with zipfile.ZipFile(zip_path) as z:
        for m in z.infolist():
            target = os.path.realpath(os.path.join(folder, m.filename))
            if not target.startswith(os.path.realpath(folder) + os.sep): sys.exit(f'unsafe path in {zip_path}: {m.filename}')
        z.extractall(folder)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--src')
    ap.add_argument('--out', default=os.path.join(HERE, '..', '..', 'Rush2049-Mac', 'Resources', 'pack'),
                    help='pack folder (writes models/trees/; default: the repository\'s built-in pack)')
    ap.add_argument('--maps-only', action='store_true', help='rewrite trees.json from the built trees (no Blender, no --src)')
    ap.add_argument('--blender')
    ap.add_argument('--only', help='comma-separated tree ids to rebuild')
    args = ap.parse_args()
    if not args.maps_only and not args.src: ap.error('--src is required (or --maps-only)')
    blender = None if args.maps_only else find_blender(args.blender)
    out = os.path.join(os.path.abspath(args.out), 'models', 'trees')
    os.makedirs(out, exist_ok=True)
    only = set(args.only.split(',')) if args.only else None
    with tempfile.TemporaryDirectory(prefix='tree_models_') as tmp:
        for pack, trees in ([] if args.maps_only else TREES.items()):
            todo = [t for t in trees if only is None or t[0] in only]
            if not todo: continue
            info = PACKS[pack]
            src_file = os.path.join(args.src, info['file'])
            if not os.path.exists(src_file): sys.exit(f'tree_models.py: missing {src_file}')
            textures = []
            if src_file.endswith('.zip'):
                folder = os.path.join(tmp, pack)   # a new, empty folder per download (a zip inside it: its own folder too)
                extract(src_file, folder)
                for inner in [p for p in info['source'].split('/') if p.endswith(('.zip', '.rar'))]:
                    nested = os.path.join(folder, info['source'].split(inner)[0] + inner)
                    extract(nested, nested + '.d')
                def resolve(rel):   # an archive inside the download is read from the folder it was extracted to
                    parts = [p + '.d' if p.endswith(('.zip', '.rar')) else p for p in rel.split('/')]
                    return os.path.join(folder, *parts)
                source = resolve(info['source'])
                textures = [resolve(t) for t in info.get('textures', ['textures'])]
            else:
                source = src_file
            job = dict(source=source, textures=textures, aliases=info.get('aliases', {}), assign=info.get('assign', {}), out=out,
                       trees=[dict(id=i, object=o if isinstance(o, list) else [o], lod1_object=l1, lod0_tris=LOD0_TRIS, lod1_tris=LOD1_TRIS,
                                       foliage_fill=FOLIAGE_FILL.get(i, 1.0), bark=BARK_MATERIALS.get(i, [])) for i, o, l1 in todo])
            job_path = os.path.join(tmp, f'{pack}.json')
            json.dump(job, open(job_path, 'w'))
            cmd = [blender, '--background', '--disable-autoexec']
            if source.endswith('.blend'): cmd.append(source)
            cmd += ['--python', os.path.join(HERE, 'tree_models_blender.py'), '--', job_path]
            print('tree_models:', pack, len(todo), 'trees', flush=True)
            r = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, timeout=3600)
            done = [l for l in r.stdout.splitlines() if l.startswith('TREE ')]
            for l in done: print(' ', l)
            if r.returncode != 0 or len(done) != len(todo):
                sys.stderr.write(r.stdout[-4000:] + r.stderr[-4000:])
                sys.exit(f'tree_models.py: Blender failed on {pack}')
    metas = {}
    for pack, trees in TREES.items():
        for tid, _, _ in trees:
            meta_path = os.path.join(out, tid, 'tree.json')
            if not os.path.exists(meta_path): continue
            meta = json.load(open(meta_path))
            meta['pack'] = pack
            if not args.maps_only:   # the built trees' textures are dilated already (and at their shipped size)
                for m in meta['materials'].values():
                    if '/' not in m['texture']: dilate(os.path.join(out, tid, m['texture']))
                dilate(os.path.join(out, tid, meta['impostor']['color']))
            metas[tid] = meta
    if not args.maps_only: web_textures(out, metas)
    models = {}
    for tid, meta in metas.items():
        meta['lods'] = [f'{tid}/lod0.glb', f'{tid}/lod1.glb']
        for m in meta['materials'].values():
            if '/' not in m['texture']: m['texture'] = f'{tid}/{m["texture"]}'   # with a folder: another tree's (web_textures)
        meta['impostor']['color'] = f'{tid}/{meta["impostor"]["color"]}'
        meta['impostor']['normal'] = f'{tid}/{meta["impostor"]["normal"]}'
        models[tid] = meta
    for table in (SPECIES, WALLS, WALLS_FAR):
        for key, ids in table.items():
            missing = [i for i in ids if i not in models]
            if missing: sys.exit(f'tree_models.py: {key} maps to unbuilt models {missing}')
    json.dump(dict(version=1, models=models, trees=SPECIES, walls=WALLS, walls_far=WALLS_FAR), open(os.path.join(out, 'trees.json'), 'w'), indent=1)
    with open(os.path.join(out, 'CREDITS.md'), 'w') as f:
        f.write('# Tree models: sources\n\nBuilt by tools/remaster/tree_models.py from these downloads. No licence files came with '
                'them: fill in each licence before shipping the pack.\n\n')
        for pack, info in PACKS.items():
            used = ', '.join(t[0] for t in TREES.get(pack, [])) or 'none'
            f.write(f'## {info["title"]}\n- File: {info["file"]}\n- Source (URL / store page): \n- Author: \n- Licence: \n'
                    f'- Trees used: {used}\n\n')
    print('tree_models:', len(models), 'trees ->', out)


if __name__ == '__main__':
    main()
