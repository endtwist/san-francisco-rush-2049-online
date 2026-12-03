"""tools/dress/prepare_assets.py -- turn the dressing's source assets into what the renderer loads (Rush2049-Mac/Resources/dress/,
git-ignored except the JSON and the manifest) and keep Rush2049-Mac/Resources/dress/manifest.json (source, licence, author,
model + prompt for generated art) up to date. Inputs are data only: images are decoded with Pillow, models read with trimesh.

  python3 -I tools/dress/prepare_assets.py --downloads DIR --generated DIR [--purchased DIR]

  road.png    the wet asphalt material packed in one RGBA texture (512²): R albedo detail (the diffuse's luminance), G roughness,
              B / A the tangent-space normal's x / y (GL convention), tiled every 3 m (the source's real size)
  art/<n>.png each sign's art at a power of two (4:1 -> 1024x256, 1:4 -> 256x1024, a 16:9 board cropped to 2:1 -> 1024x512)
  purchased/<product>/...  the owner's purchased downloads (DIR/<product>/): textures at a power of two (at most 2048), glTF/GLB
              models copied with their triangle count; each gets a manifest entry with licence "purchased (owner's licence)"
"""
import argparse
import json
import os
import shutil

from PIL import Image

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'Rush2049-Mac', 'Resources', 'dress')


def pow2(n, most=2048):
    p = 1
    while p * 2 <= n and p * 2 <= most:
        p *= 2
    return p


def road(src, dst):
    d = Image.open(os.path.join(src, 'asphalt_02_diff_1k.png')).convert('L').resize((512, 512), Image.LANCZOS)
    r = Image.open(os.path.join(src, 'asphalt_02_rough_1k.png')).convert('L').resize((512, 512), Image.LANCZOS)
    n = Image.open(os.path.join(src, 'asphalt_02_nor_gl_1k.png')).convert('RGB').resize((512, 512), Image.LANCZOS)
    nr, ng, _ = n.split()
    Image.merge('RGBA', (d, r, nr, ng)).save(dst, optimize=True)


def art(src, dst):
    im = Image.open(src).convert('RGB')
    w, h = im.size
    if os.path.basename(src).startswith('shop_karaoke'):   # its window only (the generated image shows the street around it)
        im = im.crop((int(w * 0.215), int(h * 0.12), int(w * 0.86), int(h * 0.93)))
        w, h = im.size
        im = im.resize((h * 4, h))
        w = h * 4
    a = w / h
    if a > 2.5:
        size = (1024, 256)
    elif a < 1 / 3:
        size = (256, 1024)
    else:   # a board: the middle 2:1
        ch = int(w / 2)
        if ch > h:
            cw = h * 2
            im = im.crop(((w - cw) // 2, 0, (w + cw) // 2, h))
        else:
            im = im.crop((0, (h - ch) // 2, w, (h + ch) // 2))
        size = (1024, 512)
    im.resize(size, Image.LANCZOS).save(dst, optimize=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--downloads', required=True)
    ap.add_argument('--generated', required=True)
    ap.add_argument('--purchased')
    ap.add_argument('--fal-log', default='/tmp/online-look/fal_calls.log')
    a = ap.parse_args()
    os.makedirs(os.path.join(ROOT, 'art'), exist_ok=True)
    manifest_path = os.path.join(ROOT, 'manifest.json')
    manifest = json.load(open(manifest_path)) if os.path.exists(manifest_path) else {'assets': []}
    byname = {x['file']: x for x in manifest['assets']}

    src = os.path.join(a.downloads, 'polyhaven_asphalt_02')
    if os.path.isdir(src):
        road(src, os.path.join(ROOT, 'road.png'))
        byname['road.png'] = {'file': 'road.png', 'source': 'https://polyhaven.com/a/asphalt_02', 'author': 'Rob Tuytel',
                              'licence': 'CC0', 'use': 'wet asphalt material of the dressed stretches (albedo detail, roughness, normal)'}
    prompts = {}
    if os.path.exists(a.fal_log):
        for line in open(a.fal_log):
            e = json.loads(line)
            prompts[e['asset']] = e
    gdir = os.path.join(a.generated, 'signs')
    for f in sorted(os.listdir(gdir)) if os.path.isdir(gdir) else []:
        name = os.path.splitext(f)[0]
        art(os.path.join(gdir, f), os.path.join(ROOT, 'art', name + '.png'))
        e = prompts.get(name, {})
        byname['art/' + name + '.png'] = {'file': 'art/' + name + '.png', 'source': 'generated with fal.ai ' + e.get('model', '?'),
                                          'prompt': e.get('prompt'), 'licence': 'generated for this project (original art)',
                                          'use': 'sign art'}
    if a.purchased and os.path.isdir(a.purchased):
        import trimesh
        for product in sorted(os.listdir(a.purchased)):
            pdir = os.path.join(a.purchased, product)
            if not os.path.isdir(pdir):
                continue
            out = os.path.join(ROOT, 'purchased', product)
            os.makedirs(out, exist_ok=True)
            for dp, _, files in os.walk(pdir):
                for f in files:
                    p = os.path.join(dp, f)
                    ext = f.lower().rsplit('.', 1)[-1]
                    rel = os.path.join('purchased', product, f)
                    entry = {'file': rel, 'source': product + ' (purchased by the owner)', 'licence': "purchased (owner's licence)"}
                    if ext in ('png', 'jpg', 'jpeg', 'tga', 'tif', 'tiff'):
                        im = Image.open(p)
                        im = im.convert('RGBA' if 'A' in im.getbands() else 'RGB')
                        im = im.resize((pow2(im.width), pow2(im.height)), Image.LANCZOS)
                        rel = os.path.splitext(rel)[0] + '.png'
                        im.save(os.path.join(ROOT, rel), optimize=True)
                        entry.update(file=rel, size=list(im.size))
                    elif ext in ('glb', 'gltf'):
                        shutil.copy(p, os.path.join(ROOT, rel))
                        scene = trimesh.load(p, force='scene')
                        entry['triangles'] = int(sum(len(g.faces) for g in scene.geometry.values()))
                    else:
                        continue
                    byname[entry['file']] = entry
    manifest['assets'] = sorted(byname.values(), key=lambda x: x['file'])
    json.dump(manifest, open(manifest_path, 'w'), indent=1)
    print(f"{len(manifest['assets'])} assets in {manifest_path}")


if __name__ == '__main__':
    main()
