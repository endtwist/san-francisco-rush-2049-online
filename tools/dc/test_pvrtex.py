#!/usr/bin/env python3
"""Checks for the PowerVR texture decoder (tools/dc/pvrtex.py).

  python3 tools/dc/test_pvrtex.py [--discs DIR]

Without discs: the twiddle order, the three pixel formats, scan-order and VQ layouts, and the TXHD format word
and flag reading, on made-up textures.
With --discs DIR (or RUSH_DC_DISCS; a folder with a .gdi, or a folder of such folders), on your own discs:
  1. every TXHD texture of every file decodes, except records whose texels would run past the texture pool
     (the PATHEDIT tool's stray records);
  2. the textures the decoder always handled (twiddled or VQ, RGB565 / ARGB4444) decode byte-identical to the
     decoder before ARGB1555 and scan order were added: test_pvrtex_hashes.json holds a sha1 per file, keyed by
     the disc's IP.BIN date and version;
  3. the Dreamcast textures that used to decode as noise are pictures now: smoother than the old decode and with
     the colours the art has (green foliage, a grey lattice); KA_SKY10, KA_SKY11 and CONS128_01, which were
     turned down as noise but always decoded right, stay as they were.
"""
import argparse, hashlib, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np
import pvrtex

failures = 0


def check(ok, message):
    global failures
    print(('PASS ' if ok else 'FAIL ') + message)
    failures += not ok


# ------------------------------------------------------------------ made-up textures

def twiddle_position(x, y):
    """The PowerVR twiddled position of (x, y) in a square: bits interleaved y0 x0 y1 x1 ..."""
    position = 0
    for bit in range(16):
        position |= ((y >> bit) & 1) << (2 * bit) | ((x >> bit) & 1) << (2 * bit + 1)
    return position


def synthetic_checks():
    index = pvrtex.untwiddle_index(8, 8)
    check(all(index[y, x] == twiddle_position(x, y) for y in range(8) for x in range(8)), 'square twiddle order')
    tall = pvrtex.untwiddle_index(4, 8)
    check(tall[4, 0] == 16 and tall[5, 3] == 16 + twiddle_position(3, 1), 'a tall texture is twiddled squares stacked')

    pixel = np.array([0x7C00, 0x83E0, 0x001F, 0xF800, 0x07E0, 0xF00F], np.uint16)
    check(pvrtex.px16(pixel[:3], '1555').tolist() == [[255, 0, 0, 0], [0, 255, 0, 255], [0, 0, 255, 0]], 'ARGB1555 texels')
    check(pvrtex.px16(pixel[3:5], '565').tolist() == [[255, 0, 0, 255], [0, 255, 0, 255]], 'RGB565 texels')
    check(pvrtex.px16(pixel[5:], '4444').tolist() == [[0, 0, 255, 255]], 'ARGB4444 texels')

    w, h = 8, 4
    values = np.arange(w * h, dtype='<u2')
    blob = values.tobytes()
    linear = pvrtex.decode(blob, 0, w, h, '565', vq=False, twiddled=False)
    check((linear[..., 2] == (values.reshape(h, w) & 31) * 255 // 31).all(), 'scan-order texels run row by row')
    twiddled = np.zeros(w * h, '<u2')
    twiddled[pvrtex.untwiddle_index(w, h)] = values.reshape(h, w)
    check((pvrtex.decode(twiddled.tobytes(), 0, w, h, '565', vq=False)[..., 2] == linear[..., 2]).all(),
          'twiddled texels land where the scan-order ones do')

    codebook = np.zeros((256, 4), '<u2')
    codebook[7] = [0x001F, 0x07E0, 0xF800, 0xFFFF]   # (0,0) (0,1) (1,0) (1,1): y runs fastest
    vq = pvrtex.decode(codebook.tobytes() + bytes([7]), 0, 2, 2, '565', vq=True)
    check(vq[0, 0, :3].tolist() == [0, 0, 255] and vq[1, 0, :3].tolist() == [0, 255, 0]
          and vq[0, 1, :3].tolist() == [255, 0, 0], 'a VQ block is a twiddled 2x2 codebook entry')

    def record(fmt, a, b):
        return dict(fmt=fmt, w24=a, w28=b)
    check(pvrtex.txhd_layout(record(0x0202, 0x8028000, 0x6008)) == dict(pixel='1555', vq=True, mip=False, twiddled=True),
          'TXHD 0x0202 is ARGB1555')
    check(pvrtex.txhd_layout(record(0x0002, 0x8008001, 0x4008))['pixel'] == '4444', 'TXHD 0x0002 is ARGB4444')
    check(pvrtex.txhd_layout(record(0x0102, 0x8000000, 0x0))['twiddled'] is False, 'flags B without 0x4000: scan order')
    check(pvrtex.txhd_layout(record(0x0102, 0x8000000, 0x2000))['twiddled'] is True, 'VQ is twiddled whatever 0x4000 says')
    check(pvrtex.txhd_layout(record(0x0102, 0xC000000, 0x8))['twiddled'] is True, 'mip-mapped is twiddled whatever 0x4000 says')


# ------------------------------------------------------------------ the discs

# (set, name, colour check) for the textures that decoded as noise: the art's dominant colours
FOLIAGE = 'green'
NOISE_FIXED = [('TRACK5', 'BUSHTILE', FOLIAGE), ('TRACK2', 'TREE_WALL2B', FOLIAGE), ('TRACK2', 'TREE_WALL3B', FOLIAGE),
               ('TRACK6', 'TREE_WALL2B', FOLIAGE), ('TRACK6', 'TREE_WALL3B', FOLIAGE), ('TRACK1', 'T1_TREE1', FOLIAGE),
               ('TRACK2', 'T1_TREE1', FOLIAGE), ('TRACK4', 'T1_TREE1', FOLIAGE), ('TRACK5', 'T1_TREE1', FOLIAGE),
               ('TRACK3', 'SCOTLATTICE', 'grey')]
ALWAYS_RIGHT = [('TRACK4', 'KA_SKY10'), ('TRACK4', 'KA_SKY11'), ('TRACK6', 'KA_SKY10'), ('TRACK6', 'KA_SKY11'),
                ('TRACK2', 'CONS128_01')]


def smoothness(rgba):
    """Mean over R, G, B of the correlation of each opaque texel with its right and lower opaque neighbours:
    near 1 for a picture, low for texels whose bits are read in the wrong places."""
    colour = rgba[..., :3].astype(np.float64)
    opaque = rgba[..., 3] > 127
    h, w = opaque.shape
    result = []
    for channel in range(3):
        here, there = [], []
        for dy, dx in ((0, 1), (1, 0)):
            pair = opaque[:h - dy, :w - dx] & opaque[dy:, dx:]
            here.append(colour[:h - dy, :w - dx, channel][pair])
            there.append(colour[dy:, dx:, channel][pair])
        a, b = np.concatenate(here), np.concatenate(there)
        result.append(1.0 if a.std() == 0 or b.std() == 0 else np.corrcoef(a, b)[0, 1])
    return float(np.mean(result))


def colours_fit(rgba, kind):
    mean = rgba[..., :3][rgba[..., 3] > 127].astype(np.float64).mean(0)
    if kind == 'green':
        return mean[1] > mean[0] and mean[1] > mean[2]
    return mean.max() - mean.min() < 24   # grey


def legacy_decode(blob, t, end):
    """The decoder before ARGB1555 and scan order: every non-565 texture read as ARGB4444, every layout twiddled."""
    pixel = '565' if (t['fmt'] >> 8) == 1 else '4444'
    return pvrtex.decode(blob, t['off'], t['w'], t['h'], pixel, bool(t['w28'] & pvrtex.VQ_FLAG),
                         bool(t['w24'] & pvrtex.MIPMAP_FLAG), end)


def containers(disc):
    """(file name, decompressed blob, texture records with their end offsets) of every OBJS container on a disc."""
    import dcobjs, lzs
    for name in sorted(disc.files):
        try:
            raw = disc.get(name)
            blob = lzs.decode(raw) if name.endswith('.LZS') else raw
            directory = dcobjs.directory(blob)
            records = dcobjs.textures(blob)
        except Exception:
            continue
        if 'IMAG' not in directory or not records:
            continue
        pool_end = directory['IMAG'][0] + directory['IMAG'][1]
        starts = sorted(set(t['off'] for t in records)) + [pool_end]
        yield name, blob, [(i, t, starts[starts.index(t['off']) + 1]) for i, t in enumerate(records)], pool_end


def disc_dirs(root):
    """The disc folders under root: root itself when it holds a .gdi, else its subfolders that do."""
    def has_gdi(d):
        return any(f.lower().endswith('.gdi') for f in os.listdir(d))
    if has_gdi(root):
        return [root]
    return sorted(os.path.join(root, d) for d in os.listdir(root)
                  if os.path.isdir(os.path.join(root, d)) and has_gdi(os.path.join(root, d)))


def ip_bin(disc):
    """(release date YYYYMMDD, version) from the IP.BIN at the start of the high-density area."""
    s = disc.sector(45000)
    return s[0x50:0x58].decode('ascii', 'replace'), s[0x4A:0x50].decode('ascii', 'replace').strip()


def disc_checks(root):
    from gdfs import Disc
    recorded = json.load(open(os.path.join(HERE, 'test_pvrtex_hashes.json')))
    decoded = stray = matched = 0
    unreadable, mismatched, by_set = [], [], {}
    for folder in disc_dirs(root):
        disc = Disc(folder)
        date, version = ip_bin(disc)
        build = '%s %s' % (date, version)
        expected = recorded.get(build, {})
        for name, blob, records, pool_end in containers(disc):
            digest, count = hashlib.sha1(), 0
            for i, t, end in records:
                if not t['w'] or not t['h']:
                    continue
                try:
                    layout = pvrtex.txhd_layout(t)
                    rgba = pvrtex.decode_txhd(blob, t, end)
                except (ValueError, IndexError) as ex:
                    if t['off'] + t['w'] * t['h'] // 4 > pool_end or (t['fmt'] >> 8) not in pvrtex.PIXEL_FORMATS:
                        stray += 1
                    else:
                        unreadable.append('%s %s %s: %s' % (build, name, t['name'], ex))
                    continue
                decoded += 1
                if layout['twiddled'] and layout['pixel'] != '1555':
                    digest.update(i.to_bytes(4, 'little'))
                    digest.update(rgba.tobytes())
                    count += 1
                if version == 'V1.000' or date == '20000630':
                    by_set.setdefault((date, name.split('.')[0]), {})[t['name']] = (blob, t, end, rgba)
            if name in expected:
                ok = expected[name] == dict(textures=count, sha1=digest.hexdigest()[:16])
                matched += ok
                if not ok:
                    mismatched.append('%s %s' % (build, name))
    check(not unreadable, '%d textures decode on the discs (%d stray records past the pool)%s'
          % (decoded, stray, '' if not unreadable else ': ' + '; '.join(unreadable[:5])))
    total = sum(len(v) for v in recorded.values())
    check(matched == total, 'previously good textures byte-identical: %d of %d files%s'
          % (matched, total, '' if not mismatched else ' (differ: %s)' % ', '.join(mismatched[:5])))

    def find(set_name, texture):
        """The texture from the newest disc that has the set: the Aug 2000 v1.000, else the Aug 1 2000 prototype."""
        for date in ('20000807', '20000630'):
            entry = by_set.get((date, set_name), {}).get(texture)
            if entry:
                return entry
        return None

    for set_name, texture, kind in NOISE_FIXED:
        entry = find(set_name, texture)
        if entry is None:
            check(False, '%s %s is on the discs' % (set_name, texture))
            continue
        blob, t, end, rgba = entry
        old = legacy_decode(blob, t, end).copy()
        old[..., 3] = rgba[..., 3]   # compare the colours over the same texels
        new_s, old_s = smoothness(rgba), smoothness(old)
        check(new_s > 0.55 and new_s > old_s + 0.1 and colours_fit(rgba, kind),
              '%s %s decodes to a picture (ARGB1555): smoothness %.2f, was %.2f; %s' % (set_name, texture, new_s, old_s, kind))
    for set_name, texture in ALWAYS_RIGHT:
        entry = find(set_name, texture)
        if entry is None:
            check(False, '%s %s is on the discs' % (set_name, texture))
            continue
        blob, t, end, rgba = entry
        check(np.array_equal(rgba, legacy_decode(blob, t, end)) and smoothness(rgba) > 0.55,
              '%s %s decodes as before (smoothness %.2f)' % (set_name, texture, smoothness(rgba)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--discs', default=os.environ.get('RUSH_DC_DISCS'))
    args = ap.parse_args()
    synthetic_checks()
    if args.discs:
        disc_checks(args.discs)
    else:
        print('note: disc checks need --discs DIR or RUSH_DC_DISCS (your own Dreamcast discs)')
    print('%d failure(s)' % failures)
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
