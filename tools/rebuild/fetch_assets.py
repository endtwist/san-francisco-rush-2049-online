"""tools/rebuild/fetch_assets.py -- download the rebuilt stretch's source art (CC0 only) from the libraries' official sites.

  python3 -I tools/rebuild/fetch_assets.py [--out DIR]   (default $REBUILD_ASSETS or $REBUILD_ROOT/assets/download)

Every asset is listed in tools/rebuild/manifest.json (id, source URL, licence, author, what it is used for); this script reads that
list, asks the library's API for the files and downloads them, nothing else. Downloads are data: images are only decoded (Pillow,
Blender's image loader) and models only imported as glTF into a fresh Blender scene, never opened as .blend or executed.
Fonts: the google/fonts repository on GitHub (SIL Open Font License 1.1). Licences: Poly Haven (https://polyhaven.com/license: "Our assets are all licensed as CC0") and ambientCG
(https://docs.ambientcg.com/license/: "All ambientCG assets are provided under the Creative Commons CC0 1.0 Universal License").
"""
import argparse
import json
import os
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
LANE = os.environ.get('REBUILD_ROOT') or os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'rebuild-assets')   # (common.LANE)
UA = {'User-Agent': 'asset-fetch/1.0'}
TEXTURE_MAPS = {'Diffuse': 'diff', 'nor_gl': 'nor_gl', 'Rough': 'rough', 'AO': 'ao', 'Displacement': 'disp'}


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=120) as r:
        return r.read()


def fetch(url, path):
    if os.path.exists(path) and os.path.getsize(path) > 0:
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    data = get(url)
    with open(path + '.part', 'wb') as f:
        f.write(data)
    os.replace(path + '.part', path)
    print('  ' + os.path.basename(path), len(data))


def polyhaven(a, out):
    files = json.loads(get('https://api.polyhaven.com/files/' + a['id']))
    info = json.loads(get('https://api.polyhaven.com/info/' + a['id']))
    a['author'] = ', '.join(info.get('authors', {}).keys())
    d = os.path.join(out, a['id'])
    res = a.get('res', '2k')
    if a['kind'] == 'texture':
        for key, short in TEXTURE_MAPS.items():
            if key in files and res in files[key]:
                fetch(files[key][res]['jpg']['url'], os.path.join(d, f"{a['id']}_{short}_{res}.jpg"))
    else:
        g = files['gltf'][res]['gltf']
        fetch(g['url'], os.path.join(d, os.path.basename(g['url'])))
        for rel, inc in g.get('include', {}).items():
            fetch(inc['url'], os.path.join(d, rel))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.environ.get('REBUILD_ASSETS') or os.path.join(LANE, 'assets', 'download'))
    ap.add_argument('--only', default='')
    args = ap.parse_args()
    man_path = os.path.join(HERE, 'manifest.json')
    man = json.load(open(man_path))
    for a in man['assets']:
        if args.only and a['id'] not in args.only.split(','):
            continue
        print(a['id'])
        if a['source'] == 'polyhaven':
            polyhaven(a, args.out)
        elif a['source'] == 'googlefonts':   # the google/fonts repository (OFL fonts; the font is only rendered into sign art)
            fetch(a['url'], os.path.join(args.out, 'fonts', a['id']))
        else:
            sys.exit('unknown source ' + a['source'])
    json.dump(man, open(man_path, 'w'), indent=1)


if __name__ == '__main__':
    main()
