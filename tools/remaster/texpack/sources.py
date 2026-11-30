#!/usr/bin/env python3
"""Decode the source textures for the texture pack from the user's own disc images.

  sources.py arcade --chd sf2049te.chd --out WORK/sources
  sources.py dc     --discs DIR       --out WORK/sources

Writes one folder per texture set, WORK/sources/<origin>/<set>/<NNN>_<NAME>.png, and an
index.json per origin:

  {"<set>": [{"file": "...png", "name": "AL_BANK1", "w": 128, "h": 128, "format": "...",
              "alpha": true|false, "build": "..."}]}

arcade: every /TRACKS/TRACK<n> and /CARS/CAR<n>/COL<m> texture set of one CHD (FSYS file
system read on demand with chdman; tools/arcade/fsys.py), NCC and plain formats
(tools/arcade/ncc.py).
Both also decode the front-end and HUD sets (FRONT_END_PREFIX, for the screens set).
dc: every Dreamcast GD-ROM under DIR (a folder with a .gdi, or a folder of such folders;
tools/dc/gdfs.py). A level or car file is taken from the newest disc that has it, newest by the
IP.BIN release date, so the Aug 2000 v1.000 white label comes first and the prototypes fill in
the files its trimmed file system lacks. TRACK<n>, DM<n>, STUNT<n>, OBSTACLE1, CAR<n> and the paint jobs CAR<n>PJ<m>,
LZS-decompressed (tools/dc/lzs.py), PowerVR textures (tools/dc/pvrtex.py: twiddled or VQ,
RGB565 / ARGB4444, the top mip level).

Everything written here is derived from the discs: it belongs in the user's own work folder,
never in the repository.
"""
import argparse, json, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'arcade'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'dc'))

import numpy as np
from PIL import Image

# Formats whose texels carry alpha (ncc.FORMAT_NAMES names; the PowerVR ARGB4444).
ARCADE_ALPHA_FORMATS = {'ALPHA_8', 'ALPHA_INTENSITY_44', 'AYIQ_8422', 'ARGB_8332', 'ARGB_1555', 'ARGB_4444',
                        'ALPHA_INTENSITY_88'}


def save_set(out_dir, origin, set_name, items, build=''):
    """items: [(name, rgba uint8 (h, w, 4), format)] -> index rows."""
    d = os.path.join(out_dir, origin, set_name)
    os.makedirs(d, exist_ok=True)
    rows = []
    for i, (name, rgba, fmt, has_alpha) in enumerate(items):
        safe = re.sub(r'[^A-Za-z0-9_.-]', '_', name) or 'unnamed'
        f = '%03d_%s.png' % (i, safe)
        Image.fromarray(rgba, 'RGBA').save(os.path.join(d, f))
        rows.append(dict(file=f, name=name, w=int(rgba.shape[1]), h=int(rgba.shape[0]), format=fmt,
                         alpha=bool(has_alpha and (rgba[..., 3] < 250).any()), build=build))
    return rows


def write_index(out_dir, origin, index):
    p = os.path.join(out_dir, origin, 'index.json')
    old = json.load(open(p)) if os.path.exists(p) else {}
    old.update(index)
    with open(p, 'w') as f:
        json.dump(old, f, indent=1, sort_keys=True)


# ------------------------------------------------------------------ arcade

# Front-end and HUD texture sets (the screens set, texpack.py SCREENS): their set names start with FRONT_END_PREFIX so the
# level and car matching leaves them out. Arcade: /ATTRACT, /SELECT (+ LANG1, English), /HISCORE (+ LANG1), /HUD,
# /STATIC, /EFFECTS. Dreamcast: the menu, HUD and attract containers and the disc's boot-menu texture 0GDTEX.PVR.
FRONT_END_PREFIX = 'FE_'
ARCADE_FRONT_END = re.compile(r'^/(ATTRACT|SELECT|SELECT/LANG1|HISCORE|HISCORE/LANG1|HUD|STATIC|EFFECTS)/(OBJECTS|TEXTURES)\.ROM$')
DC_FRONT_END = re.compile(r'^(ATTRACT|HISCORE|HUD|HUDBATTLE|HUDCOM|HUDLOGO|HUDMULTI|HUDSTUNT|INTERFACE|SELCAR|SELCIRC|SELCOM|'
                          r'SELOPT|SELTRK|TARGETSNOPAK|TARGETST3|VEHICLES|WEAPONS|WINGS)\.(LZS|ROM)$')
DC_PVR_FILES = {'0GDTEX.PVR': 'FE_0GDTEX'}


def arcade(chd, out_dir, cars=True):
    import fsys, ncc
    fs = fsys.Fsys(chd)
    sets = {}
    for full, fid, h in fs.walk():
        if h is None or h.is_dir:
            continue
        u = full.upper()
        m = re.match(r'^/TRACKS/(TRACK\d)/(OBJECTS|TEXTURES)\.ROM$', u)
        if not m and cars:
            m = re.match(r'^/CARS/(CAR\d+/COL\d+)/(OBJECTS|TEXTURES)\.ROM$', u)
        if m:
            sets.setdefault(m.group(1).replace('/', '_'), {})[m.group(2)] = h
            continue
        m = ARCADE_FRONT_END.match(u)
        if m:   # the attract, select, high-score, HUD and effects art: the "screens" target set's sources
            sets.setdefault(FRONT_END_PREFIX + m.group(1).replace('/', '_'), {})[m.group(2)] = h
    index = {}
    edition = os.path.splitext(os.path.basename(chd))[0]
    for set_name in sorted(sets):
        parts = sets[set_name]
        if 'OBJECTS' not in parts or 'TEXTURES' not in parts:
            continue
        objects = fs.read_header_data(parts['OBJECTS'])
        textures = fs.read_header_data(parts['TEXTURES'])
        items = []
        for t in ncc.read_texture_headers(objects):
            try:
                rgba = ncc.decode(t, textures)
            except ValueError:
                continue
            fmt = ncc.FORMAT_NAMES.get(t['format'], str(t['format']))
            items.append((t['name'], rgba, fmt, fmt in ARCADE_ALPHA_FORMATS))
        index[set_name] = save_set(out_dir, 'arcade', set_name, items, edition)
        print('[sources] arcade %s %s: %d textures' % (edition, set_name, len(items)), flush=True)
    write_index(out_dir, 'arcade', index)
    return index


# ------------------------------------------------------------------ Dreamcast

DC_FILE = re.compile(r'^(TRACK[1-6]|DM[1-8]|STUNT[1-4]|OBSTACLE1|CAR\d+(?:PJ\d+)?)\.(LZS|ROM)$')


def disc_dirs(root):
    if any(f.lower().endswith('.gdi') for f in os.listdir(root)):
        return [root]
    return sorted(os.path.join(root, d) for d in os.listdir(root)
                  if os.path.isdir(os.path.join(root, d))
                  and any(f.lower().endswith('.gdi') for f in os.listdir(os.path.join(root, d))))


def ip_bin(disc):
    """(release date YYYYMMDD, version) from the IP.BIN at the start of the high-density area."""
    s = disc.sector(45000)
    return s[0x50:0x58].decode('ascii', 'replace'), s[0x4A:0x50].decode('ascii', 'replace').strip()


def dc_texture_rows(blob):
    """Decode every TXHD texture of a Dreamcast OBJS container -> [(name, rgba, format, alpha)]."""
    import dcobjs, pvrtex
    e = dcobjs.directory(blob)
    tx = dcobjs.textures(blob)
    pool_end = e['IMAG'][0] + e['IMAG'][1]
    starts = sorted(set(t['off'] for t in tx)) + [pool_end]
    out = []
    for t in tx:
        if not t['w'] or not t['h']:
            continue
        end = starts[starts.index(t['off']) + 1]
        mip = bool(t['w24'] & 0x04000000)
        vq = bool(t['w28'] & 0x2000)
        # TXHD format: 0x0102 RGB565 (opaque); 0x0002 and 0x0202 ARGB4444 (cut-outs)
        pixel = '565' if (t['fmt'] >> 8) == 1 else '4444'
        try:
            rgba = pvrtex.decode(blob, t['off'], t['w'], t['h'], pixel, vq, mip, end)
        except (ValueError, IndexError):
            continue
        out.append((t['name'], np.ascontiguousarray(rgba), ('VQ ' if vq else '') + pixel + (' mip' if mip else ''),
                    pixel == '4444'))
    return out


PVRT_PIXEL = {0: '1555', 1: '565', 2: '4444'}
PVRT_TWIDDLED = {1: False, 2: False, 3: True, 4: True}   # data format -> VQ (1, 2: twiddled; 3, 4: VQ)


def pvr_file_rows(raw, name):
    """A stand-alone PowerVR file (optional GBIX chunk, then PVRT: u32 size, u8 pixel format, u8 data format, u16 0,
    u16 w, u16 h, texels) -> [(name, rgba, format, alpha)]; [] for a layout this does not decode."""
    import pvrtex
    off = 0
    if raw[:4] == b'GBIX':
        off = 8 + struct.unpack_from('<I', raw, 4)[0]
    if raw[off:off + 4] != b'PVRT':
        return []
    pixel, data, w, h = raw[off + 8], raw[off + 9], *struct.unpack_from('<HH', raw, off + 12)
    if pixel not in PVRT_PIXEL or data not in PVRT_TWIDDLED:
        return []
    rgba = pvrtex.decode(raw, off + 16, w, h, PVRT_PIXEL[pixel], vq=PVRT_TWIDDLED[data])
    return [(name.split('.')[0], np.ascontiguousarray(rgba), PVRT_PIXEL[pixel], PVRT_PIXEL[pixel] != '565')]


def dreamcast(root, out_dir):
    from gdfs import Disc
    import lzs
    discs = []
    for d in disc_dirs(root):
        try:
            disc = Disc(d)
        except (AssertionError, ValueError, OSError) as ex:
            print('[sources] skip %s: %s' % (d, ex), flush=True)
            continue
        date, ver = ip_bin(disc)
        discs.append((date, ver, os.path.basename(d), disc))
    discs.sort(key=lambda x: (x[0], x[1]), reverse=True)   # newest release first
    taken = {}
    for date, ver, label, disc in discs:
        for name in sorted(disc.files):
            m = DC_FILE.match(name)
            set_name = m.group(1) if m else None
            if not m:
                m = DC_FRONT_END.match(name)
                set_name = FRONT_END_PREFIX + m.group(1) if m else DC_PVR_FILES.get(name)
            if set_name and set_name not in taken:
                taken[set_name] = (date, ver, label, disc, name)
    index = {}
    for set_name in sorted(taken):
        date, ver, label, disc, name = taken[set_name]
        raw = disc.get(name)
        if name.endswith('.PVR'):
            items = pvr_file_rows(raw, name)
        else:
            blob = lzs.decode(raw) if name.endswith('.LZS') else raw
            try:
                items = dc_texture_rows(blob)
            except (ValueError, KeyError):
                continue
        index[set_name] = save_set(out_dir, 'dc', set_name, items, '%s %s (%s)' % (date, ver, label))
        print('[sources] dc %s from %s %s: %d textures' % (set_name, date, ver, len(items)), flush=True)
    write_index(out_dir, 'dc', index)
    return index


def dc_level_blob(root, build, set_name):
    """The decompressed level file <set_name>.LZS/.ROM from the disc sources.py took it from (its index row's build,
    '<date> <version> (<disc folder>)'), under the --dc folder root; None if that disc is not there."""
    from gdfs import Disc
    import lzs
    label = re.search(r'\((.*)\)$', build).group(1)
    for d in [root] + [os.path.join(root, label)]:
        if os.path.basename(os.path.normpath(d)) == label and os.path.isdir(d):
            disc = Disc(d)
            for name in sorted(disc.files):
                if name in (set_name + '.LZS', set_name + '.ROM'):
                    raw = disc.get(name)
                    return lzs.decode(raw) if name.endswith('.LZS') else raw
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    a = sub.add_parser('arcade'); a.add_argument('--chd', required=True); a.add_argument('--out', required=True)
    d = sub.add_parser('dc'); d.add_argument('--discs', required=True); d.add_argument('--out', required=True)
    args = ap.parse_args()
    if args.cmd == 'arcade':
        arcade(args.chd, args.out)
    else:
        dreamcast(args.discs, args.out)


if __name__ == '__main__':
    main()
