"""The N64 side of the screens set by name: the texture records of the game's own resources, the keys the renderer gives
them, and the animation tables that say which records are frames of one effect.

The front-end, HUD and effects art lives in resources 54-81 (references/rom-and-resources.md "Resource ids"), each an
OBJS container (tools/census/objs.py) whose TXHD records are named textures:
  {name[16], u16 w, u16 h, u16 format, u16 palette, u32 image offset in IMAG, ...}
format = texel size << 8 | kind: kind 0 RGBA, 2 colour-indexed with an RGBA16 palette, 3 colour-indexed with an IA16
palette, 4 intensity, 7 intensity-alpha; texel size 0 4-bit, 1 8-bit, 2 16-bit, 3 32-bit. PLHD records hold the palettes
{name[16], u16 colours - 1, u16 flags, u32 offset in IMAG}. Rows are stored top to bottom as the RDP samples them.

A screens key (tools/content/screens/screens_textures.json) is named by finding its texels in a record (any
sub-rectangle: the game loads big pictures in strips) and confirming that the record's texel values at that place give
the key itself (texture_key: the hash game/render/rdl_tmem.c computes). A key whose texels match only up to the palette
(a car in another paint) is named with 'palette': 'other'.

Everything here reads Rush2049-Mac/Resources/data: the repository's own extracted game data, no disc.
"""
import hashlib, os, re, struct, sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
RES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res')
GAME_DATA = os.path.join(ROOT, 'Rush2049-Mac', 'Resources', 'data', 'code', 'gamecode', 'data_8010FD80.bin')
GAME_DATA_BASE = 0x8010FD80
sys.path.insert(0, os.path.join(ROOT, 'tools', 'census'))
import objs

# the resources the screens draw from: front end 54-60, HUD and effects 61-81, the track prop catalogs 82-87 (the
# attract and results screens show track props) and the cars 88-100 (car select, the attract demo)
SCREEN_RESOURCES = tuple(range(54, 101))
KIND_RGBA, KIND_CI_RGBA, KIND_CI_IA, KIND_I, KIND_IA = 0, 2, 3, 4, 7
KEY_MAGIC = b'R2049TEX1'


def c5(v):
    """A 5-bit colour channel widened to 8 bits as the renderer does (rdl_tmem.c c5)."""
    v = v & 31
    return (v << 3) | (v >> 2)


class Record:
    """One TXHD texture record of a resource."""

    def __init__(self, resource, stem, blob, header, palettes):
        self.resource, self.stem, self.blob = resource, stem, blob
        self.name = header['name']
        self.w, self.h = header['w'], header['h']
        self.kind, self.size = header['flags'] & 0xFF, header['flags'] >> 8
        self.bits = 4 << self.size
        self.offset = header['off']
        self.palette = palettes[header['pal']] if header['pal'] < len(palettes) else None
        self._rgba = {}

    @property
    def indexed(self):
        return self.kind in (KIND_CI_RGBA, KIND_CI_IA) and self.bits <= 8

    def values(self):
        """(h, w) texel values as the RDP samples them: an index, I or IA byte, a u16 or a u32 per texel."""
        row_bytes = self.w * self.bits // 8
        raw = np.frombuffer(self.blob, np.uint8, row_bytes * self.h, self.offset).reshape(self.h, row_bytes)
        if self.bits == 4:
            return np.stack([raw >> 4, raw & 15], -1).reshape(self.h, self.w).astype(np.uint32)
        if self.bits == 8:
            return raw.astype(np.uint32)
        if self.bits == 16:
            return (raw[:, 0::2].astype(np.uint32) << 8) | raw[:, 1::2]
        r = raw.reshape(self.h, self.w, 4).astype(np.uint32)
        return (r[..., 0] << 24) | (r[..., 1] << 16) | (r[..., 2] << 8) | r[..., 3]

    def palette_entries(self, count):
        """The record's palette as `count` u16 entries (a shorter palette is padded with 0)."""
        if self.palette is None:
            return [0] * count
        n = min(self.palette['n'], count)
        e = list(struct.unpack_from('>%dH' % n, self.blob, self.palette['off']))
        return e + [0] * (count - n)

    def rgba(self, params=None):
        """(h, w, 4) uint8: the texels decoded with the renderer's conversions (rdl_tmem.c tex_decode), as the record's
        own kind says or as a draw's params do (the game draws some indexed records as IA8, the smoke)."""
        kind = self.kind if params is None else draw_kind(params)
        if kind not in self._rgba:
            palette = self.palette_entries(256) if kind in (KIND_CI_RGBA, KIND_CI_IA) and self.bits <= 8 else None
            self._rgba[kind] = to_rgba(self.values(), kind, self.bits, palette)
        return self._rgba[kind]


def draw_kind(params):
    """The record kind a draw's params decode as: the TLUT type for indexed texels, else the format."""
    if params['tlut'] and params['siz'] <= 1:
        return KIND_CI_IA if params['tlut'] == 3 else KIND_CI_RGBA
    return {0: KIND_RGBA, 3: KIND_IA, 4: KIND_I}.get(params['fmt'], KIND_RGBA)


def to_rgba(v, kind, bits, palette=None):
    out = np.zeros(v.shape + (4,), np.uint8)
    if palette is not None:
        e = np.asarray(palette, np.uint32)[np.minimum(v, len(palette) - 1)]
        if kind == KIND_CI_IA:
            out[..., 0] = out[..., 1] = out[..., 2] = e >> 8
            out[..., 3] = e & 255
        else:
            out[..., 0], out[..., 1], out[..., 2] = c5(e >> 11), c5(e >> 6), c5(e >> 1)
            out[..., 3] = np.where(e & 1, 255, 0)
    elif bits == 32:
        for i in range(4):
            out[..., i] = (v >> (24 - 8 * i)) & 255
    elif bits == 16 and kind == KIND_RGBA:
        out[..., 0], out[..., 1], out[..., 2] = c5(v >> 11), c5(v >> 6), c5(v >> 1)
        out[..., 3] = np.where(v & 1, 255, 0)
    elif kind == KIND_I:
        out[...] = (v * 17 if bits == 4 else v)[..., None]
    elif bits == 16:   # IA16
        out[..., 0] = out[..., 1] = out[..., 2] = v >> 8
        out[..., 3] = v & 255
    elif bits == 8:    # IA8 (and an indexed kind without its palette)
        out[..., 0] = out[..., 1] = out[..., 2] = (v >> 4) * 17
        out[..., 3] = (v & 15) * 17
    else:              # IA4
        out[..., 0] = out[..., 1] = out[..., 2] = (v >> 1) * 255 // 7
        out[..., 3] = np.where(v & 1, 255, 0)
    return out


def read_file(path):
    with open(path, 'rb') as f:
        return f.read()


def resource_file(resource):
    for f in sorted(os.listdir(RES)):
        if f.startswith('%03d_' % resource) and f.endswith('.bin'):
            return os.path.join(RES, f)
    return None


def records(resources=SCREEN_RESOURCES, cache={}):
    """[Record] of the given resources, in resource and record order."""
    out = []
    for r in resources:
        if r not in cache:
            path = resource_file(r)
            cache[r] = []
            if path:
                blob = read_file(path)
                try:
                    headers, palettes = objs.textures(blob)
                except (ValueError, KeyError, struct.error):
                    headers, palettes = [], []
                stem = os.path.basename(path)[4:-4]
                cache[r] = [Record(r, stem, blob, h, palettes) for h in headers if h['w'] and h['h']]
        out += cache[r]
    return out


def find_record(resource, name):
    return next((r for r in records((resource,)) if r.name == name), None)


# ------------------------------------------------------------------ texture keys

def texture_key(params, values, palette=None):
    """The renderer's key (rdl_tmem.c tex_decode, tools/content/texkey.c) of texel values drawn with params
    {fmt, siz, w, h, mode_s, mode_t, tlut}; palette: the TLUT entries (16 for 4-bit texels, 256 for 8-bit) when tlut."""
    head = struct.pack('>BBHHBBB', params['fmt'], params['siz'], params['w'], params['h'], params['mode_s'],
                       params['mode_t'], params['tlut'])
    width = 1 if params['siz'] <= 1 else 2 if params['siz'] == 2 else 4
    body = np.ascontiguousarray(values).astype('>u%d' % width).tobytes()
    tail = b''
    if params['tlut']:
        tail = struct.pack('>H', len(palette)) + struct.pack('>%dH' % len(palette), *palette)
    return hashlib.sha256(KEY_MAGIC + head + body + tail).hexdigest()[:16].upper()


def key_at(record, params, x, y):
    """The key of the params-sized tile of `record` at texel (x, y), the record's own palette in the TLUT."""
    v = record.values()[y:y + params['h'], x:x + params['w']]
    if v.shape != (params['h'], params['w']):
        return None
    palette = record.palette_entries(16 if params['siz'] == 0 else 256) if params['tlut'] else None
    return texture_key(params, v, palette)


def tile_rgba(record, params, x, y):
    return record.rgba(params)[y:y + params['h'], x:x + params['w']]


# ------------------------------------------------------------------ naming the keys

def find_exact(big, small):
    """(x, y) of the first place `small` (h, w, 4 uint8) sits in `big` texel for texel, else None."""
    H, W = big.shape[:2]
    h, w = small.shape[:2]
    if h > H or w > W:
        return None
    B = np.ascontiguousarray(big).view(np.uint32).reshape(H, W)
    S = np.ascontiguousarray(small).view(np.uint32).reshape(h, w)
    first = S[0].tobytes()
    for y in range(H - h + 1):
        row = B[y].tobytes()
        i = row.find(first)
        while i >= 0:
            if i % 4 == 0 and i // 4 + w <= W and np.array_equal(B[y:y + h, i // 4:i // 4 + w], S):
                return i // 4, y
            i = row.find(first, i + 1)
    return None


def canonical_labels(a):
    """Each value replaced by the order of its first appearance: equal for two arrays that differ only by a relabelling."""
    flat = a.reshape(-1)
    _, first, inverse = np.unique(flat, return_index=True, return_inverse=True)
    rank = np.argsort(np.argsort(first))
    return rank[inverse].reshape(a.shape)


def find_other_palette(record, key_rgba, params):
    """(x, y) where the record's colour indices have the key's pattern of colours (one colour per index and back): the
    same texture with another palette, as the cars' paints. Only for indexed keys with at least 3 colours."""
    if not record.indexed or not params['tlut'] or record.bits != (4 << params['siz']):
        return None
    h, w = key_rgba.shape[:2]
    pattern = canonical_labels(np.ascontiguousarray(key_rgba).view(np.uint32).reshape(h, w))
    if pattern.max() < 2:
        return None
    v = record.values()
    H, W = v.shape
    step = 1 if W - w <= 16 else max(1, w // 2)
    for y in range(H - h + 1):
        for x in range(0, W - w + 1, step):
            if np.array_equal(canonical_labels(v[y:y + h, x:x + w]), pattern):
                return x, y
    return None


def name_key(key, key_rgba, params, candidates=None):
    """{'resource', 'record', 'x', 'y', 'palette': 'own' | 'other'} for a screens key, or None. The own-palette name is
    taken only where the record's texels there give the key itself."""
    candidates = candidates if candidates is not None else records()
    for r in candidates:
        if r.bits != 4 << params['siz']:
            continue
        at = find_exact(r.rgba(params), key_rgba)
        if at and key_at(r, params, *at) == key:
            return dict(resource=r.resource, record=r.name, x=at[0], y=at[1], palette='own')
    for r in candidates:
        at = find_other_palette(r, key_rgba, params)
        if at:
            return dict(resource=r.resource, record=r.name, x=at[0], y=at[1], palette='other')
    return None


# ------------------------------------------------------------------ the game's animation tables

def game_word(address):
    return struct.unpack_from('>I', game_data(), address - GAME_DATA_BASE)[0]


def game_string(address):
    d = game_data()
    o = address - GAME_DATA_BASE
    return d[o:d.index(b'\0', o)].decode('ascii', 'replace')


def game_data(cache=[]):
    if not cache:
        cache.append(read_file(GAME_DATA))
    return cache[0]


VENUE_PTR_TABLE = 0x8011AF90   # venue_ptr_table (game/native/native_layout.c)
SCENE_NAMES_FIRST = 39         # venue_ids_init_and_spawn NAMES_SCENE: texframes[157 + i] = scene name i


def texframe_object(index):
    """The OBJS object name the game looks up into texframes[index] (157 <= index < 216: the scene table)."""
    return game_string(game_word(VENUE_PTR_TABLE + 4 * (SCENE_NAMES_FIRST + index - 157)))


def object_textures(resource):
    """{object name: [TXHD record names in display-list order]}: the textures each object of a resource binds (its
    display lists' G_SETTIMG addresses, through the texture-load lists they call)."""
    blob = read_file(resource_file(resource))
    directory = objs.directory(blob)
    headers, _ = objs.textures(blob)
    by_offset = {}
    for h in headers:
        by_offset.setdefault(h['off'], h['name'])
    image0 = directory['IMAG'][0]
    start, count = directory['OBHD']
    out = {}
    for k in range(count):
        rec = blob[start + 0x58 * k:start + 0x58 * (k + 1)]
        name = rec[:16].split(b'\0')[0].decode('ascii', 'replace')
        found = []

        def walk(address, depth):
            a = address & 0xFFFFFF
            while a + 8 <= len(blob):
                w0, w1 = struct.unpack_from('>II', blob, a)
                op = w0 >> 24
                if op == 0xFD:
                    tex = by_offset.get((w1 & 0xFFFFFF) + image0)
                    if tex and tex not in found:
                        found.append(tex)
                elif op == 0xDE and depth < 6:
                    walk(w1, depth + 1)
                    if (w0 >> 16) & 0xFF == 1:   # a branch, not a call
                        return
                elif op == 0xDF:
                    return
                a += 8

        for dl in struct.unpack_from('>II', rec, 0x20):
            if dl:
                walk(dl, 0)
        out[name] = found
    return out


def texframes_textures(resource, first, count):
    """The texture of each object texframes[first .. first + count - 1] names, in frame order."""
    textures = object_textures(resource)
    return [textures[texframe_object(i)][0] for i in range(first, first + count)]


def animations():
    """The effects that step through texture frames, from the game's own tables: {effect: (resource, [record names in
    frame order])}.
      explosion   game/objects/explosion_flipbook_update.c: texframes[164 + count], count 0..29 (objects NEXPLOSIONG1-30)
      smoke       game/hud/car_effect_entities_update.c and game/crash/crash_effect.c: texframes[196 + frame], 8 frames
      splash      game/hud/car_effect_entities_update.c and game/physics/car_wheel_fx_spawn.c: texframes[205 + frame], 8
      fire        game/physics/effect_entity_pool_init.c fire_texture_names (FIREGEN05, 03, 01, 07, 10)
      sparks      game/audio/car_model_tables_init.c effect_texture_names SPARK01-06
      shield ripple game/battle/src/battle_core.c icon_sprite_names WFX_SHLDRIP01-05"""
    return {
        'explosion': (61, texframes_textures(61, 164, 30)),
        'smoke': (61, texframes_textures(61, 196, 8)),
        'splash': (62, texframes_textures(62, 205, 8)),
        'fire': (61, ['FIREGEN05', 'FIREGEN03', 'FIREGEN01', 'FIREGEN07', 'FIREGEN10']),
        'sparks': (62, ['SPARK%02d' % i for i in range(1, 7)]),
        'shield ripple': (76, ['WFX_SHLDRIP%02d' % i for i in range(1, 6)]),
    }


def stem(name):
    """A record name without the piece suffix the N64 splits a wide picture into (BACKGROUND_A, BACKGROUND2_B ->
    BACKGROUND): the Dreamcast keeps such a picture whole under the stem."""
    return re.sub(r'2?_[AB]$', '', name)
