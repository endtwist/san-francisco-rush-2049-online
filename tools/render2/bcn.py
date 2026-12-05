"""tools/render2/bcn.py -- block compression for render2's textures (BC1, BC3, BC4, BC5) and the KTX2 container, in numpy.

  python3 -I tools/render2/bcn.py IN.png OUT.ktx2 --format bc1|bc3|bc4|bc5 [--srgb] [--max N]      (one image; mips made here)
  import bcn; bcn.write_ktx2(path, rgba_float_or_u8, 'bc1', srgb=True)                              (from the exporter)

The encoders: per 4 x 4 block, the endpoints on the block's principal axis (its colours' mean and the axis of their largest
spread, the projections' extremes), then two rounds of least squares on the chosen indices (the endpoints that best fit the
texels for those indices), every block at once. BC4 (one channel) the same in one dimension with eight levels. BC3 is BC4 alpha
then a 4-colour BC1 block; BC5 two BC4 blocks (R, G). Mips: 2 x 2 box filter in linear light (sRGB textures decoded first; a
normal map's x, y renormalised), each level encoded.

KTX2 (Khronos KTX 2.0): the identifier, the header (vkFormat, block-compressed: typeSize 1, pixelDepth 0, one face, the level
count), the level index (largest first in the index, smallest first in the file, each 8-byte aligned), a basic data format
descriptor, no key/values; supercompression 3 (zlib, deflate per level) when --zlib (render2's web fetch inflates it in the
browser: render2/web/r2_library.js).
"""
import os
import struct
import sys
import zlib

import numpy as np

VK = {('bc1', False): 133, ('bc1', True): 134, ('bc3', False): 137, ('bc3', True): 138, ('bc4', False): 139, ('bc5', False): 141}
BLOCK_BYTES = {'bc1': 8, 'bc3': 16, 'bc4': 8, 'bc5': 16}


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055)


def blocks(img):
    """(h, w, c) -> (h/4 * w/4, 16, c), row-major blocks, row-major texels within each"""
    h, w, c = img.shape
    return img.reshape(h // 4, 4, w // 4, 4, c).transpose(0, 2, 1, 3, 4).reshape(-1, 16, c)


def pad4(img):
    h, w = img.shape[:2]
    H, W = (h + 3) // 4 * 4, (w + 3) // 4 * 4
    if (H, W) == (h, w):
        return img
    return np.pad(img, ((0, H - h), (0, W - w), (0, 0)), mode='edge')


# ---------------------------------------------------------------- BC1
def _q565(c):
    """float rgb 0..1 (n, 3) -> (u16 code, the colour it decodes to)"""
    r = np.clip(np.rint(c[:, 0] * 31), 0, 31).astype(np.int32)
    g = np.clip(np.rint(c[:, 1] * 63), 0, 63).astype(np.int32)
    b = np.clip(np.rint(c[:, 2] * 31), 0, 31).astype(np.int32)
    code = (r << 11) | (g << 5) | b
    dec = np.stack([(r << 3 | r >> 2) / 255.0, (g << 2 | g >> 4) / 255.0, (b << 3 | b >> 2) / 255.0], -1)
    return code, dec


def _bc1_indices(px, e0, e1):
    pal = np.stack([e0, e1, (2 * e0 + e1) / 3, (e0 + 2 * e1) / 3], 1)          # (n, 4, 3)
    d = ((px[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)                  # (n, 16, 4)
    return np.argmin(d, -1)


def bc1_encode(px, rounds=2):
    """px (n, 16, 3) float 0..1 (the encoding's own space: sRGB values for an sRGB texture) -> (n, 8) uint8"""
    n = px.shape[0]
    mean = px.mean(1, keepdims=True)
    d = px - mean
    cov = np.einsum('nki,nkj->nij', d, d)
    axis = np.ones((n, 3)) / np.sqrt(3)
    for _ in range(6):   # power iteration
        axis = np.einsum('nij,nj->ni', cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-12)
    t = np.einsum('nki,ni->nk', d, axis)
    e0 = mean[:, 0] + axis * t.max(1, keepdims=True)
    e1 = mean[:, 0] + axis * t.min(1, keepdims=True)
    e0, e1 = np.clip(e0, 0, 1), np.clip(e1, 0, 1)
    w = np.array([1.0, 0.0, 2 / 3, 1 / 3])
    for _ in range(rounds):
        _, q0 = _q565(e0)
        _, q1 = _q565(e1)
        idx = _bc1_indices(px, q0, q1)
        a = w[idx]                       # weight of e0 per texel
        b = 1 - a
        aa, bb, ab = (a * a).sum(1), (b * b).sum(1), (a * b).sum(1)
        ax, bx = np.einsum('nk,nkc->nc', a, px), np.einsum('nk,nkc->nc', b, px)
        det = aa * bb - ab * ab
        ok = np.abs(det) > 1e-8
        sdet = np.where(ok, det, 1.0)
        n0 = (ax * bb[:, None] - bx * ab[:, None]) / sdet[:, None]
        n1 = (bx * aa[:, None] - ax * ab[:, None]) / sdet[:, None]
        e0 = np.where(ok[:, None], np.clip(n0, 0, 1), e0)
        e1 = np.where(ok[:, None], np.clip(n1, 0, 1), e1)
    c0, q0 = _q565(e0)
    c1, q1 = _q565(e1)
    swap = c0 < c1
    c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    q0, q1 = np.where(swap[:, None], q1, q0), np.where(swap[:, None], q0, q1)
    idx = _bc1_indices(px, q0, q1)
    idx = np.where((c0 == c1)[:, None], 0, idx)
    bits = (idx.astype(np.uint64) << (2 * np.arange(16, dtype=np.uint64))).sum(1)
    out = np.empty((n, 8), np.uint8)
    out[:, 0], out[:, 1] = c0 & 255, c0 >> 8
    out[:, 2], out[:, 3] = c1 & 255, c1 >> 8
    for k in range(4):
        out[:, 4 + k] = (bits >> np.uint64(8 * k)) & np.uint64(255)
    return out


# ---------------------------------------------------------------- BC4
def bc4_encode(v, rounds=2):
    """v (n, 16) float 0..1 -> (n, 8) uint8 (8-level mode: a0 > a1)"""
    n = v.shape[0]
    a0, a1 = v.max(1), v.min(1)
    lv = np.array([1, 0, 6 / 7, 5 / 7, 4 / 7, 3 / 7, 2 / 7, 1 / 7])   # weight of a0 for index 0..7
    for r in range(rounds + 1):
        q0 = np.clip(np.rint(a0 * 255), 0, 255)
        q1 = np.clip(np.rint(a1 * 255), 0, 255)
        same = q0 <= q1
        q0 = np.where(same, np.minimum(q1 + 1, 255), q0)
        q1 = np.where(same & (q0 == 255) & (q1 == 255), 254, q1)
        pal = (q0[:, None] * lv + q1[:, None] * (1 - lv)) / 255.0
        pal = np.floor(pal * 255 + 0.5) / 255.0
        idx = np.argmin(np.abs(v[:, :, None] - pal[:, None, :]), -1)
        if r == rounds:
            break
        a = lv[idx]
        b = 1 - a
        aa, bb, ab = (a * a).sum(1), (b * b).sum(1), (a * b).sum(1)
        ax, bx = (a * v).sum(1), (b * v).sum(1)
        det = aa * bb - ab * ab
        ok = np.abs(det) > 1e-8
        sdet = np.where(ok, det, 1.0)
        a0 = np.where(ok, np.clip((ax * bb - bx * ab) / sdet, 0, 1), a0)
        a1 = np.where(ok, np.clip((bx * aa - ax * ab) / sdet, 0, 1), a1)
        swap = a0 < a1
        a0, a1 = np.where(swap, a1, a0), np.where(swap, a0, a1)
    bits = (idx.astype(np.uint64) << (3 * np.arange(16, dtype=np.uint64))).sum(1)
    out = np.empty((n, 8), np.uint8)
    out[:, 0], out[:, 1] = q0.astype(np.uint8), q1.astype(np.uint8)
    for k in range(6):
        out[:, 2 + k] = (bits >> np.uint64(8 * k)) & np.uint64(255)
    return out


def encode_level(img, fmt, chunk=65536):
    """img (h, w, c) float 0..1 in the encoding's space -> bytes of the level's blocks"""
    b = blocks(pad4(img))
    parts = []
    for s in range(0, b.shape[0], chunk):
        x = b[s:s + chunk].astype(np.float64)
        if fmt == 'bc1':
            parts.append(bc1_encode(x[..., :3]))
        elif fmt == 'bc3':
            parts.append(np.concatenate([bc4_encode(x[..., 3]), bc1_encode(x[..., :3])], 1))
        elif fmt == 'bc4':
            parts.append(bc4_encode(x[..., 0]))
        elif fmt == 'bc5':
            parts.append(np.concatenate([bc4_encode(x[..., 0]), bc4_encode(x[..., 1])], 1))
    return np.concatenate(parts, 0).tobytes()


def mip_chain(img, srgb=False, normal=False, max_levels=99):
    """img (h, w, c) float 0..1 (sRGB-encoded if srgb) -> [level 0, 1, ...] down to 1 x 1, in the same encoding"""
    lin = img.astype(np.float32)
    if srgb:
        lin = lin.copy()
        lin[..., :3] = srgb_to_linear(lin[..., :3])
    levels = [img.astype(np.float32)]
    cur = lin
    while max(cur.shape[:2]) > 1 and len(levels) < max_levels:
        h, w = cur.shape[:2]
        if h % 2:
            cur = np.concatenate([cur, cur[-1:]], 0)
        if w % 2:
            cur = np.concatenate([cur, cur[:, -1:]], 1)
        cur = 0.25 * (cur[0::2, 0::2] + cur[1::2, 0::2] + cur[0::2, 1::2] + cur[1::2, 1::2])
        if h == 1:
            cur = cur[:1]
        if w == 1:
            cur = cur[:, :1]
        out = cur.copy()
        if normal:
            v = out[..., :2] * 2 - 1
            z = np.sqrt(np.clip(1 - (v ** 2).sum(-1), 0, 1))
            ln = np.sqrt((v ** 2).sum(-1) + z * z)
            out[..., :2] = (v / np.maximum(ln, 1e-6)[..., None]) * 0.5 + 0.5
        if srgb:
            out[..., :3] = linear_to_srgb(out[..., :3])
        levels.append(out)
    return levels


def _dfd(fmt, srgb):
    model = {'bc1': 128, 'bc3': 130, 'bc4': 131, 'bc5': 132}[fmt]
    transfer = 2 if srgb else 1
    samples = {'bc1': [(0, 63, 0)], 'bc3': [(0, 63, 15), (64, 63, 0)], 'bc4': [(0, 63, 0)], 'bc5': [(0, 63, 0), (64, 63, 1)]}[fmt]
    nb = 24 + 16 * len(samples)
    body = struct.pack('<IHH', 0, 2, nb)                       # vendor 0 / type 0, version 2, block size
    body += struct.pack('<BBBB', model, 1, transfer, 0)        # model, primaries BT709, transfer, flags (straight alpha)
    body += struct.pack('<BBBB', 3, 3, 0, 0)                   # texel block 4 x 4 (dimension - 1)
    body += struct.pack('<8B', BLOCK_BYTES[fmt], 0, 0, 0, 0, 0, 0, 0)
    for off, length, ch in samples:
        body += struct.pack('<HBB', off, length, ch) + struct.pack('<4B', 0, 0, 0, 0) + struct.pack('<II', 0, 0xFFFFFFFF)
    return struct.pack('<I', 4 + len(body)) + body


def write_ktx2(path, img, fmt, srgb=False, normal=False, deflate=True, max_levels=99):
    """img (h, w, c) uint8 or float 0..1 in the encoding's space (sRGB values for srgb): its mips encoded and written as KTX2.
    -> (bytes on disk, GPU bytes of every level)"""
    if img.dtype == np.uint8:
        img = img.astype(np.float32) / 255.0
    if img.ndim == 2:
        img = img[..., None]
    c = img.shape[2]
    if fmt in ('bc1', 'bc3') and c < 4:
        img = np.concatenate([img] + [img[..., -1:]] * (3 - c) + [np.ones(img.shape[:2] + (1,), np.float32)], -1) if c < 3 else \
            np.concatenate([img, np.ones(img.shape[:2] + (1,), np.float32)], -1)
    if fmt == 'bc5' and c < 2:
        img = np.concatenate([img, img], -1)
    levels = mip_chain(img, srgb=srgb, normal=normal, max_levels=max_levels)
    datas = [encode_level(lv, fmt) for lv in levels]
    gpu = sum(len(d) for d in datas)
    comp = [zlib.compress(d, 9) if deflate else d for d in datas]
    h, w = img.shape[:2]
    n = len(levels)
    header_len = 12 + 17 * 4 + 3 * 8 * n
    dfd = _dfd(fmt, srgb)
    dfd_off = header_len
    off = dfd_off + len(dfd)
    # the levels: the smallest first in the file, 8-byte aligned
    body = b''
    index = [None] * n
    pos = off
    for i in reversed(range(n)):
        pad = (-pos) % 8
        body += b'\0' * pad
        pos += pad
        index[i] = (pos, len(comp[i]), len(datas[i]))
        body += comp[i]
        pos += len(comp[i])
    out = b'\xabKTX 20\xbb\r\n\x1a\n'
    out += struct.pack('<IIIIIIIII', VK[(fmt, srgb)], 1, w, h, 0, 0, 1, n, 3 if deflate else 0)
    out += struct.pack('<IIII', dfd_off, len(dfd), 0, 0)
    out += struct.pack('<QQ', 0, 0)
    for o, ln, un in index:
        out += struct.pack('<QQQ', o, ln, un)
    assert len(out) == header_len
    out += dfd + body
    with open(path, 'wb') as f:
        f.write(out)
    return len(out), gpu


def decode_bc1_block_rgb(b):
    """(test) one 8-byte BC1 block -> (16, 3) 0..1"""
    c0, c1 = b[0] | b[1] << 8, b[2] | b[3] << 8
    f = lambda c: np.array([((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31]) / 255.0
    e0, e1 = f(c0), f(c1)
    pal = [e0, e1, (2 * e0 + e1) / 3, (e0 + 2 * e1) / 3] if c0 > c1 else [e0, e1, (e0 + e1) / 2, np.zeros(3)]
    bits = int.from_bytes(bytes(b[4:8]), 'little')
    return np.array([pal[(bits >> (2 * i)) & 3] for i in range(16)])


if __name__ == '__main__':
    from PIL import Image
    a = sys.argv[1:]
    src, dst = a[0], a[1]
    fmt = a[a.index('--format') + 1]
    im = Image.open(src)
    if '--max' in a:
        m = int(a[a.index('--max') + 1])
        if max(im.size) > m:
            k = m / max(im.size)
            im = im.resize((max(4, int(im.size[0] * k)), max(4, int(im.size[1] * k))), Image.LANCZOS)
    arr = np.asarray(im.convert('RGBA'), np.float32) / 255.0
    disk, gpu = write_ktx2(dst, arr, fmt, srgb='--srgb' in a, normal='--normal' in a, deflate='--raw' not in a)
    print(f'{dst}: {im.size[0]}x{im.size[1]} {fmt} disk {disk} gpu {gpu}')
