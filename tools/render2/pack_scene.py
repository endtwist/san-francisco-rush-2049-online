"""tools/render2/pack_scene.py -- a rebuilt stretch's export (tools/rebuild/export_v2.py) as a render2 scene folder.

  Blender --background --factory-startup --python tools/render2/pack_scene.py -- EXPORT_DIR OUT_DIR [--lut LUT.r2lut]

Copies the glTF (+ .bin, textures/), the GI's RGBM tiles and fog.json; converts sky/sky.exr into sky.r2hdr (render2's HDR image:
'R2HF', width, height, 0, then RGBA half floats, row 0 the top); takes the export's reflection probes (probes/*.exr, Cycles equirects, as .r2hdr; render2 captures its own where a scene has none); writes render2.json (render2/src/r2_assets.c) and the review cameras
(tools/render2/cameras.py). Blender runs it for its EXR reader.
"""
import json
import os
import shutil
import struct
import subprocess
import sys

import bpy
import numpy as np

argv = sys.argv[sys.argv.index('--') + 1:]
SRC, OUT = argv[0], argv[1]
LUT = argv[argv.index('--lut') + 1] if '--lut' in argv else None
HERE = os.path.dirname(os.path.abspath(__file__))
PROBE_RADIUS_M = 95.0   # the export's probes stand ~110 m apart along the street: overlapping influence


def exr_to_r2hdr(src, dst):
    img = bpy.data.images.load(src)
    w, h = img.size
    px = np.array(img.pixels[:], np.float32).reshape(h, w, 4)[::-1]   # Blender's rows are bottom first
    px[:, :, 3] = 1.0
    with open(dst, 'wb') as f:
        f.write(b'R2HF')
        f.write(struct.pack('<III', w, h, 0))
        f.write(px.astype(np.float16).tobytes())
    return w, h


def main():
    os.makedirs(OUT, exist_ok=True)
    for name in ('track4_stretch.gltf', 'track4_stretch.bin', 'fog.json'):
        shutil.copy2(os.path.join(SRC, name), os.path.join(OUT, name))
    if os.path.isdir(os.path.join(OUT, 'textures')):
        shutil.rmtree(os.path.join(OUT, 'textures'))
    shutil.copytree(os.path.join(SRC, 'textures'), os.path.join(OUT, 'textures'))
    tiles = []
    if os.path.isdir(os.path.join(SRC, 'gi')):
        os.makedirs(os.path.join(OUT, 'gi'), exist_ok=True)
        for k in range(4):
            t = f'gi/gi_rgbm_{k}.png'
            if os.path.exists(os.path.join(SRC, t)):
                shutil.copy2(os.path.join(SRC, t), os.path.join(OUT, t))
                tiles.append(t)
    w, h = exr_to_r2hdr(os.path.join(SRC, 'sky', 'sky.exr'), os.path.join(OUT, 'sky.r2hdr'))
    probes, probe_images = [], []
    pj = os.path.join(SRC, 'probes', 'probes.json')
    if os.path.exists(pj):
        for k, p in enumerate(json.load(open(pj))['probes']):
            probes.append([round(v, 3) for v in p['position_gltf_m']] + [PROBE_RADIUS_M])
            exr = os.path.join(SRC, 'probes', p['file'])
            if os.path.exists(exr):
                exr_to_r2hdr(exr, os.path.join(OUT, f'probe_{k}.r2hdr'))
                probe_images.append(f'probe_{k}.r2hdr')
    manifest = {'note': 'render2 scene (tools/render2/pack_scene.py from ' + SRC + ')', 'model': 'track4_stretch.gltf', 'sky': 'sky.r2hdr',
                'sky_intensity': 1.0, 'fog': 'fog.json', 'probes': probes, 'exposure_ev': 1.2, 'light_radius': 0.25}
    if probe_images and len(probe_images) == len(probes):
        manifest['probe_images'] = probe_images   # Cycles' own probes (equirect, as the sky): render2 uses them instead of capturing
    if tiles and len(tiles) == 4:
        manifest['lightmap'] = tiles
    if LUT:
        shutil.copy2(LUT, os.path.join(OUT, 'agx_punchy.r2lut'))
        manifest['lut'] = 'agx_punchy.r2lut'
    json.dump(manifest, open(os.path.join(OUT, 'render2.json'), 'w'), indent=1)
    subprocess.run([sys.executable, '-I', os.path.join(HERE, 'cameras.py'), os.path.join(OUT, 'cameras.json')], check=True, stdout=subprocess.DEVNULL)
    print('render2 scene', OUT, 'sky', w, h, 'probes', len(probes), 'lightmap tiles', len(tiles))


main()
