"""PowerVR texture decoding for the DC Rush 2049 TXHD records.
16-bit pixels: 565 / 1555 / 4444; layouts: twiddled, scan order (stride), VQ (2048-byte codebook of
2x2 twiddled blocks + twiddled index map), optional mip chain stored smallest-first
(top level is the last w*h(/4 for VQ) bytes before the next texture).

txhd_layout() reads the pixel format and layout from a TXHD record (dcobjs.textures):
  - the high byte of the format word is the pixel format: 0 ARGB4444, 1 RGB565, 2 ARGB1555;
  - flags B 0x2000: VQ; flags B 0x4000: twiddled, clear = scan order (front end, HUD, early prototype levels);
  - flags A 0x04000000: mip-mapped.
VQ and mip-mapped textures are twiddled whatever flags B 0x4000 says (the PowerVR has no scan-order VQ or mips)."""
import struct
import numpy as np

def untwiddle_index(w, h):
    """Return array idx[y, x] -> linear twiddled position for a w x h texture."""
    m = min(w, h)
    def tw(n):
        r = 0; b = 0
        while (1 << b) < m:
            r |= ((n >> b) & 1) << (2 * b)
            b += 1
        return r
    tx = np.array([tw(x % m) for x in range(w)], dtype=np.int64)
    ty = np.array([tw(y % m) for y in range(h)], dtype=np.int64)
    base = np.zeros((h, w), dtype=np.int64)
    # blocks of m x m laid out along the longer axis
    if w > h:
        base += (np.arange(w) // m)[None, :] * m * m
    elif h > w:
        base += (np.arange(h) // m)[:, None] * m * m
    return base + (ty[:, None] << 0) * 1 + (tx[None, :] << 1)

def px16(v, fmt):
    v = v.astype(np.uint32)
    if fmt == '565':
        r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31
        return np.stack([r * 255 // 31, g * 255 // 63, b * 255 // 31, np.full_like(v, 255)], -1).astype(np.uint8)
    if fmt == '1555':
        a = (v >> 15) & 1; r = (v >> 10) & 31; g = (v >> 5) & 31; b = v & 31
        return np.stack([r * 255 // 31, g * 255 // 31, b * 255 // 31, a * 255], -1).astype(np.uint8)
    if fmt == '4444':
        a = (v >> 12) & 15; r = (v >> 8) & 15; g = (v >> 4) & 15; b = v & 15
        return np.stack([r * 17, g * 17, b * 17, a * 17], -1).astype(np.uint8)
    raise ValueError(fmt)

def mip_bytes(w, h, vq):
    """Total size of the smaller mip levels (bytes) preceding the top level."""
    tot = 0; s = min(w, h) // 2
    while s >= 1:
        n = s * s
        tot += max(1, n // 4) if vq else n * 2
        s //= 2
    return tot

# TXHD format word, high byte -> pixel format
PIXEL_FORMATS = {0: '4444', 1: '565', 2: '1555'}
VQ_FLAG = 0x2000           # flags B
TWIDDLED_FLAG = 0x4000     # flags B
MIPMAP_FLAG = 0x04000000   # flags A


def txhd_layout(t):
    """{pixel, vq, mip, twiddled} of a dcobjs.textures() record."""
    pixel = PIXEL_FORMATS.get(t['fmt'] >> 8)
    if pixel is None:
        raise ValueError('unknown TXHD pixel format 0x%04X' % t['fmt'])
    vq = bool(t['w28'] & VQ_FLAG)
    mip = bool(t['w24'] & MIPMAP_FLAG)
    return dict(pixel=pixel, vq=vq, mip=mip, twiddled=vq or mip or bool(t['w28'] & TWIDDLED_FLAG))


def has_alpha(pixel):
    return pixel != '565'


def decode_txhd(blob, t, end):
    """Decode a dcobjs.textures() record whose texels end at `end` (the next texture's offset) -> (h, w, 4) RGBA."""
    lay = txhd_layout(t)
    return decode(blob, t['off'], t['w'], t['h'], lay['pixel'], lay['vq'], lay['mip'], end, lay['twiddled'])


def decode(blob, off, w, h, fmt='565', vq=True, mip=False, end=None, twiddled=True):
    """Return (h, w, 4) uint8 RGBA."""
    if vq:
        cb = np.frombuffer(blob, '<u2', 1024, off).reshape(256, 4)
        isz = w * h // 4
        start = (end - isz) if (mip and end) else off + 2048 + (mip_bytes(w, h, True) if mip else 0)
        idx = np.frombuffer(blob, np.uint8, isz, start)
        tw = untwiddle_index(w // 2, h // 2)
        bidx = idx[tw]                       # (h/2, w/2) codebook ids
        ent = cb[bidx]                        # (h/2, w/2, 4) twiddled 2x2: (0,0),(0,1),(1,0),(1,1) as (x,y) y-fast
        out = np.zeros((h, w), np.uint16)
        out[0::2, 0::2] = ent[..., 0]; out[1::2, 0::2] = ent[..., 1]
        out[0::2, 1::2] = ent[..., 2]; out[1::2, 1::2] = ent[..., 3]
        return px16(out, fmt)
    n = w * h
    start = (end - 2 * n) if (mip and end) else off + (mip_bytes(w, h, False) if mip else 0)
    raw = np.frombuffer(blob, '<u2', n, start)
    if not twiddled:
        return px16(raw.reshape(h, w), fmt)
    return px16(raw[untwiddle_index(w, h)], fmt)
