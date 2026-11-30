#!/opt/homebrew/bin/python3.13
"""Export a Dreamcast battle arena (DMn.ROM/.LZS + WORLDS + ROAD + PATH) to the
rebuild's venue formats:

  assets/dc_cut/<out>/meshes/<out>_mesh.json      (Rush2049-Mac/Resources venue mesh schema)
  assets/dc_cut/<out>/meshes/<out>_textures.json  (key -> w,h,cms,cmt,png,...)
  assets/dc_cut/<out>/meshes/<out>_sky_mesh.json  (+ _sky_textures.json) when SKYSKY exists
  assets/dc_cut/<out>/textures/<KEY>.png
  assets/dc_cut/<out>/<out>.glb
  assets/dc_cut/<out>/placements.json, collision.json, ai_path.json, report.json

usage: export_arena.py <build> <DMn> [out_name]     build = feb|apr|aug1
"""
import sys, os, json, hashlib, struct
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(ROOT, 'tools', 'content'))
import numpy as np
from PIL import Image
import dcobjs, pvrtex, dcworlds, road, lzs, dcpath
import glb

RAW = os.path.join(ROOT, 'assets', 'dc_cut', 'raw')

def load(build, name):
    for ext in ('.ROM', '.LZS'):
        p = os.path.join(RAW, build, name + ext)
        if os.path.exists(p):
            d = open(p, 'rb').read()
            return lzs.decode(d) if ext == '.LZS' else d
    return None

def tex_format(t):
    """(pixel, vq, mip) from the TXHD record (pvrtex.txhd_layout)."""
    lay = pvrtex.txhd_layout(t)
    return lay['pixel'], lay['vq'], lay['mip']

def texkey(name, rgba, w, h):
    return hashlib.sha256(b'R2049DCTEX1' + struct.pack('>HH', w, h) + rgba.tobytes()).hexdigest()[:16].upper()

def decode_textures(d):
    e = dcobjs.directory(d); tx = dcobjs.textures(d)
    imgend = e['IMAG'][0] + e['IMAG'][1]
    out = []
    for i, t in enumerate(tx):
        end = tx[i + 1]['off'] if i + 1 < len(tx) else imgend
        pix, vq, mip = tex_format(t)
        rgba = pvrtex.decode_txhd(d, t, end)
        out.append(dict(t, pix=pix, vq=vq, mip=mip, rgba=rgba, key=texkey(t['name'], rgba, t['w'], t['h'])))
    return out

def object_tris(d, obj, texs, pos=(0, 0, 0)):
    strips, _ = dcobjs.parse_stream(d, obj['lods'][0]['off'])
    tris = []; mats = {}
    for s in strips:
        tinfo = texs[s.tex] if s.tex is not None and s.tex < len(texs) else None
        key = tinfo['key'] if tinfo else 'SHADE'
        w, h = (tinfo['w'], tinfo['h']) if tinfo else (1, 1)
        mats.setdefault((key, s.hdr[2]), len(mats))
        for tri in dcobjs.strip_tris(s):
            # rebase huge u/v (exporter quantisation offsets, e.g. u ~ 5.24e6) per triangle
            us = [v[1][0] for v in tri]; vs = [v[1][1] for v in tri]
            du = np.floor(min(us)) if abs(min(us)) > 64 else 0.0
            dv = np.floor(min(vs)) if abs(min(vs)) > 64 else 0.0
            tris.append(dict(
                p=[[v[0][0] + pos[0], v[0][1] + pos[1], v[0][2] + pos[2]] for v in tri],
                c=[[v[2][2], v[2][1], v[2][0], v[2][3]] for v in tri],    # PVR packed ARGB, LE bytes B,G,R,A
                uv=[[round((v[1][0] - du) * 32 * w, 3), round((v[1][1] - dv) * 32 * h, 3)] for v in tri],
                tex=key, m=mats[(key, s.hdr[2])]))
    materials = [dict(tex=k, pvr_mode_word=mw, translucent=False,
                      alpha_cutoff=0.5 if (k != 'SHADE' and any(t['key'] == k and pvrtex.has_alpha(t['pix']) for t in texs)) else None,
                      cull='none', source='DC strip header') for (k, mw) in sorted(mats, key=lambda x: mats[x])]
    return tris, materials, strips

def write_set(od, name, tris, materials, texs, used_keys, meta, instances):
    os.makedirs(os.path.join(od, 'meshes'), exist_ok=True); os.makedirs(os.path.join(od, 'textures'), exist_ok=True)
    man = {}
    for t in texs:
        if t['key'] not in used_keys: continue
        Image.fromarray(t['rgba']).save(os.path.join(od, 'textures', t['key'] + '.png'))
        man[t['key']] = dict(key=t['key'], name=t['name'], w=t['w'], h=t['h'], cms=0, cmt=0,
                             png='textures/%s.png' % t['key'], fmt='DC_' + t['pix'], vq=t['vq'], mip=t['mip'],
                             dc_txhd=dict(fmt=t['fmt'], w24='%08x' % t['w24'], w28='%08x' % t['w28']),
                             sha1=hashlib.sha1(t['rgba'].tobytes()).hexdigest())
    mesh = dict(meta=meta, instances=instances, triangles=tris, materials=materials)
    json.dump(mesh, open(os.path.join(od, 'meshes', name + '_mesh.json'), 'w'), separators=(',', ':'))
    json.dump(man, open(os.path.join(od, 'meshes', name + '_textures.json'), 'w'), indent=1, sort_keys=True)
    return mesh, man

def main(build, lvl, out=None):
    out = out or lvl.lower()
    od = os.path.join(ROOT, 'assets', 'dc_cut', out)
    d = load(build, lvl)
    texs = decode_textures(d)
    objs = dcobjs.objects(d)
    wd = load(build, lvl + 'WORLDS'); w = dcworlds.parse(wd) if wd else None
    place = {o['name']: o for o in (w['objects'] if w else [])}
    tris, mats, instances, sky = [], [], [], None
    rep = dict(build=build, level=lvl, objects=[], textures=[])
    for o in objs:
        strips, _ = dcobjs.parse_stream(d, o['lods'][0]['off'])
        nv = sum(len(s.v) for s in strips)
        if o['name'] == 'SKYSKY':
            t2, m2, _ = object_tris(d, o, texs)
            sky = (t2, m2)
            rep['objects'].append(dict(name=o['name'], placed='camera-relative sky', verts=nv, tris=len(t2)))
            continue
        p = place.get(o['name'])
        pos = p['pos'] if p else (0, 0, 0)
        t2, m2, _ = object_tris(d, o, texs, pos)
        base = len(mats)
        for t in t2: t['m'] += base
        mats += m2; tris += t2
        instances.append(dict(name=o['name'], position=list(pos), radius=o['radius'], triangles=len(t2)))
        rep['objects'].append(dict(name=o['name'], placed=bool(p), position=list(pos), verts=nv, tris=len(t2),
                                   strips=len(strips), lod_dist=[l['dist'] for l in o['lods']]))
    meta = dict(track='DC_' + lvl, units='feet', coordinate_system='x east, y up (ft), z south; origin at track data (same frame as the N64 venues)',
                texture_keys='DC namespace: first 8 bytes of SHA-256("R2049DCTEX1"+u16be w,h+RGBA8 texels); SHADE = untextured',
                materials='DC strip headers (PVR mode word kept verbatim); not references/display-lists-and-textures.md RDP states',
                source='tools/dc/export_arena.py from dc-versions %s %s.ROM (extra content, not ROM-faithful)' % (build, lvl))
    used = {t['tex'] for t in tris}
    mesh, man = write_set(od, out, tris, mats, texs, used, meta, instances)
    if sky:
        smeta = dict(meta, track='DC_' + lvl + '_SKY')
        write_set(od, out + '_sky', sky[0], sky[1], texs, {t['tex'] for t in sky[0]}, smeta, [dict(name='SKYSKY', position=[0, 0, 0], radius=0, triangles=len(sky[0]))])
    gtex = {t['key']: dict(w=t['w'], h=t['h'], rgba=t['rgba'].tobytes(), cms=0, cmt=0) for t in texs if t['key'] in used}
    glb.write_glb(os.path.join(od, out + '.glb'), tris, gtex, 0.3048, name=out)
    # per-object models in object-local coordinates (references/display-lists-and-textures.md substitution naming)
    os.makedirs(os.path.join(od, 'models'), exist_ok=True)
    for o in objs:
        t2, _, _ = object_tris(d, o, texs)
        k2 = {t['tex'] for t in t2}
        glb.write_glb(os.path.join(od, 'models', '%s_LOD0.glb' % o['name']), t2,
                      {t['key']: dict(w=t['w'], h=t['h'], rgba=t['rgba'].tobytes(), cms=0, cmt=0) for t in texs if t['key'] in k2},
                      0.3048, name=o['name'])
    # named texture sheet
    cell = 136; cols = 4; rows = (len(texs) + cols - 1) // cols
    sheet = Image.new('RGBA', (cols * cell, rows * (cell + 14)), (40, 40, 48, 255))
    from PIL import ImageDraw
    dr = ImageDraw.Draw(sheet)
    for i, t in enumerate(texs):
        x, y = (i % cols) * cell, (i // cols) * (cell + 14)
        im = Image.fromarray(t['rgba']); im.thumbnail((128, 128), Image.NEAREST)
        sheet.paste(im, (x + 4, y + 4))
        dr.text((x + 4, y + cell - 4), '%s %dx%d%s' % (t['name'][:14], t['w'], t['h'], ' VQ' if t['vq'] else ''), fill=(255, 255, 255, 255))
    sheet.save(os.path.join(od, 'textures_sheet.png'))
    for t in texs:
        rep['textures'].append(dict(name=t['name'], key=t['key'], w=t['w'], h=t['h'], pix=t['pix'], vq=t['vq'], mip=t['mip'], used=t['key'] in used))
    # placements
    if w:
        json.dump(dict(level=w['level'], big_endian=w['big_endian'], dirs=w['dirs'], objects=w['objects']),
                  open(os.path.join(od, 'placements.json'), 'w'), indent=1)
        rep['pickups'] = [o['name'] for o in w['objects'] if o['name'].startswith('WEPICON')]
    rd = load(build, lvl + 'ROAD')
    if rd:
        r = road.parse(rd)
        json.dump(dict(header=r['header'], verts=r['verts'], polys=r['polys']), open(os.path.join(od, 'collision.json'), 'w'), separators=(',', ':'))
        rep['road'] = r['header']
    for pn in ('PATH', 'PATHBACK'):
        pd = load(build, lvl + pn)
        if pd:
            pp = dcpath.parse(pd)
            json.dump(pp, open(os.path.join(od, 'ai_%s.json' % pn.lower()), 'w'), indent=1)
            rep[pn.lower()] = dict(nodes=len(pp['nodes']), bytes=len(pd), sha1=hashlib.sha1(pd).hexdigest())
    rep['triangles'] = len(tris); rep['sky_triangles'] = len(sky[0]) if sky else 0
    json.dump(rep, open(os.path.join(od, 'report.json'), 'w'), indent=1)
    print(json.dumps({k: rep[k] for k in ('build', 'level', 'triangles', 'sky_triangles')}), len(man), 'textures')
    return od

if __name__ == '__main__':
    main(*sys.argv[1:])
