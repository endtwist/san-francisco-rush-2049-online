"""tools/rebuild/oneframe_facade2.py -- phase 1b's buildings (for oneframe.py phase1b): every facade key in the stretch, from its own
spec (tools/rebuild/oneframe_specs.py) or, for the pieces that are not buildings (signs, ground, hedges, props), as what they are.

Over phase 1 (oneframe_facade.build_struct):
  - each face's outside is the building's outside: the game's drivable ground on one side, else away from the building's own middle
    (its pieces joined by shared corners), else the camera's side; everything but the intended relief stays behind the face's plane
  - the rooms behind the windows end before the building's other walls (a ray back from each window's corners against the original's
    own pieces), so no room stands out past a corner or through a side wall
  - canted bays at their real depth (to 0.9 m), each face its own window, sills, panelled spandrels, a capped and bracketed top, a
    bulging corbelled foot with scroll brackets; a bay the piece's edge cuts is built as the half (or part) of it on this piece,
    closed at the cut
  - openings a piece's edge cuts are built as the part on this piece (a door's half on each of its two pieces)
  - a mirrored tile is laid as the game lays it (the tile upright when the game draws it upright, whichever way its v runs)
  - new elements (see oneframe_specs): arches, raised panels, rivets, quoins, friezes, lit bands and collars, lamps with their light,
    marker lights, box and fascia signs (our own), canopies, awnings, fire-escape balconies, planters, steel struts, open webs
"""
import colorsys
import json
import math
import os
import random

import bmesh
import bpy
import numpy as np
from mathutils import Vector

import oneframe_facade as F
from oneframe_facade import (DEPTH, FRAME, Mesh, clip, convex_hull, inside, face_groups, region, srgb2lin, LUM, PROJ,
                             _quad, _quad_uv, _wall_cells, ribbon_elements, ashlar_elements, tex_mean)
import oneframe_specs as SP

STRUCT = SP.STRUCT
BAY_MAX = 0.9
STRIP_MAX = 0.6
WALL, GLASS, LIT0, FRAMEM, TRIM, GARAGE, DOOR = 0, 1, 2, 5, 6, 7, 8
ROOM0, ROOMSIDE, ROOMDARK, PANE = 9, 12, 13, 14
STEEL, PLANT, SIGNM, BODY, BLIND, GLOW0 = 15, 16, 17, 18, 19, 20
GROUND_BOUND = ('garage', 'door', 'shop', 'bay', 'canopy', 'awning', 'balcony', 'planter', 'lamp')
ROOM_DEPTH = {'win': 1.8, 'shop': 3.2, 'door': 1.2, 'ribbon': 2.6, 'arch': 1.8}
LIT_MORE = 0.3
GLOW_KINDS = ('glowband', 'lamp', 'beacon')
RELIEF = ('mural', 'box', 'pilaster', 'frame', 'column', 'panels', 'rivets', 'quoins', 'frieze', 'glowband', 'lamp', 'beacon', 'signbox',
          'signband', 'canopy', 'awning', 'balcony', 'planter', 'strut', 'studs')
OPENINGS = ('win', 'door', 'garage', 'shop', 'louvre', 'arch', 'void', 'ribbon')


# ------------------------------------------------------------------ materials
def _emit(name, rgb, strength, base=0.2):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (*[float(x) * base for x in rgb], 1)
    b.inputs['Emission Color'].default_value = (*[float(x) for x in rgb], 1)
    b.inputs['Emission Strength'].default_value = strength
    b.inputs['Roughness'].default_value = 0.3
    return m


# (phase 1g) the walls that still read near-black at night (the audit: 50c6, 34e3, 616c, 8b83's B107, b171's B113, c360's B133, ea16,
# 2c83, ca5a): a higher floor in the texture's own hue
# (phase 1h: 8b83 out of it -- GL draws its walls dark navy, at its texels' value (identify/8b8345bfae5d6daa.png, fields 1378 and
# 1498); the floor read them pale grey-blue. 616c out of it: its spec keeps its black wall black.)
HUE_FLOOR = {0x50c6bc2ae14c4b7e, 0x7e8693591d8c0e69, 0x34e389b39cea1786, 0xb171acf1d4ecd7ed,
             0xea1640eaf3aaad87, 0x2c834e2e79643014, 0xca5a7d5f82036f7f}
# (phase 1h: a key GL draws in another key's texels. 7e86 and 50c6 are one index image (the same texel CRC, 98D2D263) under two
# palettes; the dump pairs 7e86's with the maroon TLUT, but GL draws every 7e86 piece in 50c6's teal (identify/7e86: fields 1366,
# 1381, 1396), so its colours are read from 50c6's texels.)
# (phase 1h lane 5: c360 likewise. c360, 24bf, 68a1 and 6eec are one index image (6654A168) under four palettes; GL draws c360's
# B133 (n64_c360b1a8164d6808_000, the near building over the chevron wall at fields 1381-1402) dark brown with warm yellow lights,
# which is 24bf's palette (its texels' median (24,16,8) and lights (231,215,148)), not the dump's green (8,24,16); it is out of
# HUE_FLOOR, at its texels' own dark value.)
# (phase 1h lane 7: 7e86 out of it. GL draws the Dreamcast pack, and the pack's own 7e86 is the teal-green GL shows at field 1387
# (pack median (22,33,38); x the street's warm light, green), where 50c6's pack texture reads grey-brown.)
DRAWN_AS = {0xc360b1a8164d6808: 0x24bf94243e9083f5}
HUE_FLOOR_WALL = 0.05
GL_TINT_ON = os.environ.get('GL_TINT', '1') != '0'
NIGHT_WALL, NIGHT_TRIM = 0.024, 0.03   # linear luminance: the night floors of an SF building's wall and trim (phase 1f)


_GL_TINT = {}


def gl_tint(key):
    """(phase 1h lane 7) the colour the game lights a texture's pieces with: its triangles' vertex colours (SHADE, which the combiner
    multiplies into the texel: tools/content/meshes/track4_mesh.json), the median of the lit ones (any channel >= 150) / 255. The SF
    buildings' is the street's warm light (1, 0.88, 0.70); the glass towers' their own (b198 cyan, c8a0 blue). (1, 1, 1) where under a
    quarter of the vertices are lit or the key has no triangles there"""
    if not _GL_TINT:
        here = os.path.dirname(os.path.abspath(__file__))
        j = json.load(open(os.path.join(here, '..', 'content', 'meshes', 'track4_mesh.json')))
        acc = {}
        for t in j['triangles']:
            if t['tex'] != 'SHADE':
                acc.setdefault(int(t['tex'], 16), []).extend(c[:3] for c in t['c'])
        for k, v in acc.items():
            a_ = np.asarray(v, np.float32)
            m_ = a_.max(1) >= 150
            _GL_TINT[k] = np.median(a_[m_], 0) / 255 if m_.mean() >= 0.25 else np.ones(3, np.float32)
        _GL_TINT[-1] = np.ones(3, np.float32)
    if key in GL_TINT_OVERRIDE:
        return np.asarray(GL_TINT_OVERRIDE[key], np.float32)
    return _GL_TINT.get(DRAWN_AS.get(key, key), _GL_TINT.get(key, np.ones(3, np.float32)))


# (phase 1h lane 8: ca5a's vertex colours are pure cyan (0, 255, 255) -- multiplied in, its olive steel read flat green with a green
# lamp at 1387/1429, where GL draws it grey (60,61,46): the GL renderer does not draw that cyan into it. Its texels' own colour)
GL_TINT_OVERRIDE = {0xca5a7d5f82036f7f: (1.0, 1.0, 1.0)}


def _floor(lin, f):
    l_ = float(lin @ np.array([0.2126, 0.7152, 0.0722]))
    return lin * (f / l_) if l_ < f and l_ > 1e-5 else (np.maximum(lin, f) if l_ <= 1e-5 else lin)


def paint(name, rgb, rough=0.42, bump=0.08):
    """a painted surface, well kept: the colour, a satin sheen, the faintest brush and wear in its bump (no grime)"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (*[float(x) for x in rgb], 1)
    b.inputs['Roughness'].default_value = rough
    tc = nt.nodes.new('ShaderNodeTexCoord')
    nz = nt.nodes.new('ShaderNodeTexNoise'); nz.inputs['Scale'].default_value = 18.0; nz.inputs['Detail'].default_value = 4.0
    nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
    bp = nt.nodes.new('ShaderNodeBump'); bp.inputs['Strength'].default_value = bump; bp.inputs['Distance'].default_value = 0.002
    nt.links.new(nz.outputs['Fac'], bp.inputs['Height'])
    nt.links.new(bp.outputs['Normal'], b.inputs['Normal'])
    return m


def siding(name, rgb, course=0.15):
    """horizontal painted wood siding (rustic / shiplap): courses `course` m high, each board's shadowed lap at its foot, a little
    variation board to board and faint wear"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    tc = nt.nodes.new('ShaderNodeTexCoord')
    sep = nt.nodes.new('ShaderNodeSeparateXYZ')
    nt.links.new(tc.outputs['Object'], sep.inputs[0])
    sc_ = nt.nodes.new('ShaderNodeMath'); sc_.operation = 'MULTIPLY'; sc_.inputs[1].default_value = 1.0 / course
    nt.links.new(sep.outputs['Z'], sc_.inputs[0])
    fr = nt.nodes.new('ShaderNodeMath'); fr.operation = 'FRACT'
    nt.links.new(sc_.outputs[0], fr.inputs[0])
    lap = nt.nodes.new('ShaderNodeMapRange')   # (the board's face rising from its lap: a ramp, sharp at the joint)
    lap.inputs['From Min'].default_value, lap.inputs['From Max'].default_value = 0.0, 0.18
    nt.links.new(fr.outputs[0], lap.inputs['Value'])
    bp = nt.nodes.new('ShaderNodeBump'); bp.inputs['Strength'].default_value = 0.6; bp.inputs['Distance'].default_value = 0.01
    nt.links.new(lap.outputs['Result'], bp.inputs['Height'])
    nt.links.new(bp.outputs['Normal'], b.inputs['Normal'])
    fl = nt.nodes.new('ShaderNodeMath'); fl.operation = 'FLOOR'
    nt.links.new(sc_.outputs[0], fl.inputs[0])
    wn = nt.nodes.new('ShaderNodeTexWhiteNoise'); wn.noise_dimensions = '1D'
    nt.links.new(fl.outputs[0], wn.inputs['W'])
    vr_ = nt.nodes.new('ShaderNodeMapRange'); vr_.inputs['To Min'].default_value, vr_.inputs['To Max'].default_value = 0.92, 1.04
    nt.links.new(wn.outputs['Value'], vr_.inputs['Value'])
    mx = nt.nodes.new('ShaderNodeMix'); mx.data_type = 'RGBA'; mx.blend_type = 'MULTIPLY'; mx.inputs['Factor'].default_value = 1.0
    mx.inputs['A'].default_value = (*[float(x) for x in rgb], 1)
    cb = nt.nodes.new('ShaderNodeCombineColor')
    for ch in ('Red', 'Green', 'Blue'):
        nt.links.new(vr_.outputs['Result'], cb.inputs[ch])
    nt.links.new(cb.outputs['Color'], mx.inputs['B'])
    nt.links.new(mx.outputs['Result'], b.inputs['Base Color'])
    b.inputs['Roughness'].default_value = 0.55
    return m


def surface(name, rgb, kind='concrete', seed=0, streaks=0.25, pour=0.0, fade=False):
    """a wall with no repeat anywhere: its colour (the texture's) varied by world-space noise at three scales, moved per building;
    weathering as San Francisco's concrete and stucco weather -- runoff streaks, long and vertical, of random width and length,
    darker drips with cleaner washed bands between them (`streaks`: how strong); pour lines every `pour` m (cast concrete) or a fine
    trowelled grain (stucco) in its bump"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    rnd = random.Random(seed)
    tc = nt.nodes.new('ShaderNodeTexCoord')
    mp = nt.nodes.new('ShaderNodeMapping')
    mp.inputs['Location'].default_value = (rnd.uniform(-500, 500), rnd.uniform(-500, 500), rnd.uniform(-500, 500))
    nt.links.new(tc.outputs['Object'], mp.inputs['Vector'])

    def noise(scale, detail=3.0, stretch=None):
        v = mp.outputs['Vector']
        if stretch:
            sm = nt.nodes.new('ShaderNodeVectorMath'); sm.operation = 'MULTIPLY'; sm.inputs[1].default_value = stretch
            nt.links.new(v, sm.inputs[0])
            v = sm.outputs[0]
        nz = nt.nodes.new('ShaderNodeTexNoise')
        nz.inputs['Scale'].default_value = scale
        nz.inputs['Detail'].default_value = detail
        nt.links.new(v, nz.inputs['Vector'])
        return nz.outputs['Fac']

    def mr(x, a, b_, c, d):
        r = nt.nodes.new('ShaderNodeMapRange')
        r.inputs['From Min'].default_value, r.inputs['From Max'].default_value = a, b_
        r.inputs['To Min'].default_value, r.inputs['To Max'].default_value = c, d
        nt.links.new(x, r.inputs['Value'])
        return r.outputs['Result']

    def mul(x, y):
        n_ = nt.nodes.new('ShaderNodeMath'); n_.operation = 'MULTIPLY'
        nt.links.new(x, n_.inputs[0])
        if isinstance(y, float):
            n_.inputs[1].default_value = y
        else:
            nt.links.new(y, n_.inputs[1])
        return n_.outputs[0]
    f = mul(mr(noise(0.35, 2.0), 0.3, 0.7, 0.93, 1.06), mr(noise(2.5, 3.0), 0.35, 0.65, 0.96, 1.04))
    if streaks > 0 and fade:   # (runoff from under a coping: dark, long, densest at the wall's head and fading down it -- the
        # wall's height share from the object's own box, its head at the top)
        st_ = noise(1.4, 5.0, (3.2, 3.2, 0.1))
        st2 = noise(2.5, 2.0, (4.0, 4.0, 0.15))
        gen = nt.nodes.new('ShaderNodeSeparateXYZ')
        nt.links.new(tc.outputs['Generated'], gen.inputs[0])
        fd = mr(gen.outputs['Z'], -0.1, 0.75, 0.0, 1.0)
        lenv = mr(st2, 0.3, 0.7, 0.0, 1.0)   # (each streak's own length: where this is low it stops higher up)
        reach = mul(fd, mr(lenv, 0.0, 1.0, 0.7, 1.6))
        dark = mul(mr(st_, 0.42, 0.56, 0.0, 1.0), mr(reach, 0.15, 0.9, 0.0, 1.0))
        f = mul(f, mr(dark, 0.0, 1.0, 1.0, 1.0 - 0.85 * min(1.0, streaks)))
        wash = mr(st_, 0.2, 0.35, 1.0 + 0.1 * streaks, 1.0)
        f = mul(f, wash)
    elif streaks > 0:   # (runoff: noise stretched 25x down the wall; dark drips where it is high, washed bands where it is low)
        st_ = noise(1.2, 4.0, (6.0, 6.0, 0.24))
        drip = mr(st_, 0.55, 0.75, 1.0, 1.0 - 0.45 * streaks)
        wash = mr(st_, 0.25, 0.4, 1.0 + 0.12 * streaks, 1.0)
        f = mul(f, mul(drip, wash))
    if pour > 0:   # (pour lines: a thin darker line every `pour` m up the wall)
        sep = nt.nodes.new('ShaderNodeSeparateXYZ')
        nt.links.new(tc.outputs['Object'], sep.inputs[0])
        fr = nt.nodes.new('ShaderNodeMath'); fr.operation = 'FRACT'
        nt.links.new(mul(sep.outputs['Z'], 1.0 / pour), fr.inputs[0])
        f = mul(f, mr(fr.outputs[0], 0.0, 0.025, 0.8, 1.0))
    cm = nt.nodes.new('ShaderNodeMix'); cm.data_type = 'RGBA'; cm.blend_type = 'MULTIPLY'; cm.inputs['Factor'].default_value = 1.0
    cm.inputs['A'].default_value = (*[float(x) for x in rgb], 1)
    cb = nt.nodes.new('ShaderNodeCombineColor')
    for ch in ('Red', 'Green', 'Blue'):
        nt.links.new(f, cb.inputs[ch])
    nt.links.new(cb.outputs['Color'], cm.inputs['B'])
    nt.links.new(cm.outputs['Result'], b.inputs['Base Color'])
    bp = nt.nodes.new('ShaderNodeBump'); bp.inputs['Strength'].default_value = 0.12 if kind == 'stucco' else 0.2
    bp.inputs['Distance'].default_value = 0.004
    nt.links.new(noise(30.0 if kind == 'stucco' else 12.0, 5.0), bp.inputs['Height'])
    nt.links.new(bp.outputs['Normal'], b.inputs['Normal'])
    b.inputs['Roughness'].default_value = 0.85 if kind == 'concrete' else 0.7
    return m


CREAM = np.array([0.34, 0.31, 0.23])   # (linear: the cream the city paints its trim, at its value under a night street's light)


def trim_paint(trim_l, wall_l):
    """the trim's paint: the texture's own trim colour wherever the texture gives the trim a colour of its own (dark trim stays dark);
    cream only where it gives none -- the trim the wall's own colour, indistinguishable from it"""
    t, w = np.asarray(trim_l, np.float64), np.asarray(wall_l, np.float64)
    lum = lambda c: float(c @ np.array([0.2126, 0.7152, 0.0722]))
    chroma = lambda c: c / max(lum(c), 1e-4)
    if abs(lum(t) - lum(w)) < 0.15 * max(lum(w), 1e-3) and np.abs(chroma(t) - chroma(w)).max() < 0.25:
        return CREAM
    return _floor(t, 0.01)


def glow_elements(els):
    return [i for i, el in enumerate(els) if el[0] in GLOW_KINDS]


SIGNS = None


def sign_for(rgb, aspect, salt):
    """one of our own signs (gen_art: art2/sign_NN, signs.json) for a sign the original has there: of its shape (wide or tall), its
    glow nearest the original's colour"""
    global SIGNS
    if SIGNS is None:
        SIGNS = json.load(open(os.path.join(SIGN_DIR, 'signs.json')))['signs']
    tall = aspect < 0.8
    cand = [s for s in SIGNS if bool(s.get('vertical')) == tall] or SIGNS
    c = np.asarray(rgb, np.float64)
    c = c / max(c.max(), 1e-3)
    cand.sort(key=lambda s: (float(np.abs(np.asarray(s['glow']) - c).sum()), (hash(s['name']) ^ salt) & 7))
    s = cand[salt % min(3, len(cand))]
    path = os.path.join(SIGN_DIR, s['name'] + '.png')
    if not os.path.exists(path):
        path = os.path.join(SIGN_DIR, s['name'] + '.jpg')
    return s, path


SIGN_DIR = ''


def sign_material(name, path, glow, strength=2.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    t = nt.nodes.new('ShaderNodeTexImage')
    t.image = bpy.data.images.load(path, check_existing=True)
    t.extension = 'CLIP'
    # (our sign's art over its dark ground: the letters lit, the ground a dark painted panel)
    mx = nt.nodes.new('ShaderNodeMix'); mx.data_type = 'RGBA'
    mx.inputs['A'].default_value = (0.02, 0.02, 0.025, 1)
    nt.links.new(t.outputs['Alpha'], mx.inputs['Factor'])
    nt.links.new(t.outputs['Color'], mx.inputs['B'])
    nt.links.new(mx.outputs['Result'], b.inputs['Base Color'])
    nt.links.new(mx.outputs['Result'], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = strength
    b.inputs['Roughness'].default_value = 0.35
    return m


def grime(m, streaks=0.25, seed=0):
    """non-repeating world-space weathering over an image-based material's colour (its CC0 image repeats every tile; this does
    not): broad patches of soiling (noise at 4 m) and runoff streaks (noise stretched 25x down the wall), multiplied in"""
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    lk = [l for l in nt.links if l.to_socket == b.inputs['Base Color']]
    if not lk:
        return
    src = lk[0].from_socket
    tc = nt.nodes.new('ShaderNodeTexCoord')
    # (the image's own repeat broken: its lookup warped by a slow world-space noise, a fraction of a tile, so no two tiles match)
    for mp0 in [n_ for n_ in nt.nodes if n_.type == 'MAPPING']:
        tile = 1.0 / max(mp0.inputs['Scale'].default_value[0], 1e-6)
        wn = nt.nodes.new('ShaderNodeTexNoise')
        wn.inputs['Scale'].default_value = 0.6 / tile
        wn.inputs['Detail'].default_value = 1.0
        nt.links.new(tc.outputs['Object'], wn.inputs['Vector'])
        sub = nt.nodes.new('ShaderNodeVectorMath'); sub.operation = 'SUBTRACT'
        nt.links.new(wn.outputs['Color'], sub.inputs[0]); sub.inputs[1].default_value = (0.5, 0.5, 0.5)
        sc_ = nt.nodes.new('ShaderNodeVectorMath'); sc_.operation = 'SCALE'
        nt.links.new(sub.outputs[0], sc_.inputs[0]); sc_.inputs['Scale'].default_value = 0.9 * tile
        add = nt.nodes.new('ShaderNodeVectorMath'); add.operation = 'ADD'
        nt.links.new(tc.outputs['Object'], add.inputs[0]); nt.links.new(sc_.outputs[0], add.inputs[1])
        nt.links.new(add.outputs[0], mp0.inputs['Vector'])

    def noise(scale, stretch, detail):
        mp = nt.nodes.new('ShaderNodeMapping')
        mp.inputs['Location'].default_value = (seed * 0.137 % 50, seed * 0.071 % 50, 0)
        mp.inputs['Scale'].default_value = stretch
        nt.links.new(tc.outputs['Object'], mp.inputs['Vector'])
        nz = nt.nodes.new('ShaderNodeTexNoise')
        nz.inputs['Scale'].default_value = scale
        nz.inputs['Detail'].default_value = detail
        nt.links.new(mp.outputs['Vector'], nz.inputs['Vector'])
        return nz
    patch = noise(0.25, (1, 1, 1), 4.0)
    strk = noise(1.2, (1, 1, 1 / 25.0), 3.0)
    ramp = lambda a, b_, lo, hi: (lambda r: (setattr(r.color_ramp.elements[0], 'position', a), setattr(r.color_ramp.elements[1], 'position', b_),
                                             setattr(r.color_ramp.elements[0], 'color', (lo, lo, lo, 1)), setattr(r.color_ramp.elements[1], 'color', (hi, hi, hi, 1)), r)[-1])(nt.nodes.new('ShaderNodeValToRGB'))
    r1 = ramp(0.35, 0.7, 0.78, 1.0)
    r2 = ramp(0.5, 0.75, 1.0, 1.0 - 0.5 * streaks)
    nt.links.new(patch.outputs['Fac'], r1.inputs['Fac'])
    nt.links.new(strk.outputs['Fac'], r2.inputs['Fac'])
    m1 = nt.nodes.new('ShaderNodeMix'); m1.data_type = 'RGBA'; m1.blend_type = 'MULTIPLY'; m1.inputs['Factor'].default_value = 1.0
    m2 = nt.nodes.new('ShaderNodeMix'); m2.data_type = 'RGBA'; m2.blend_type = 'MULTIPLY'; m2.inputs['Factor'].default_value = 1.0
    nt.links.new(src, m1.inputs['A']); nt.links.new(r1.outputs['Color'], m1.inputs['B'])
    nt.links.new(m1.outputs['Result'], m2.inputs['A']); nt.links.new(r2.outputs['Color'], m2.inputs['B'])
    nt.links.new(m2.outputs['Result'], b.inputs['Base Color'])


def metal_panels(name, rgb, seam_x=2.4, seam_z=1.2, seed=0):
    """a 2049 structure's body: dark brushed metal in panels -- thin dark seams every seam_x across and seam_z up (world space, no
    image, nothing repeats), a faint brushed grain, each panel a touch lighter or darker than its neighbours"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    tc = nt.nodes.new('ShaderNodeTexCoord')
    sep = nt.nodes.new('ShaderNodeSeparateXYZ')
    nt.links.new(tc.outputs['Object'], sep.inputs[0])

    def op(kind, a, b_=None):
        n_ = nt.nodes.new('ShaderNodeMath'); n_.operation = kind
        for i, x in enumerate((a, b_)):
            if x is None:
                continue
            if isinstance(x, float):
                n_.inputs[i].default_value = x
            else:
                nt.links.new(x, n_.inputs[i])
        return n_.outputs[0]
    hx = op('ADD', sep.outputs['X'], sep.outputs['Y'])
    fz = op('FRACT', op('MULTIPLY', sep.outputs['Z'], 1.0 / seam_z))
    fx = op('FRACT', op('MULTIPLY', hx, 1.0 / seam_x))
    edge = lambda f: op('MULTIPLY', op('GREATER_THAN', f, 0.012), op('LESS_THAN', f, 0.988))
    seam = op('MULTIPLY', edge(fz), edge(fx))   # (1 on a panel, 0 in a seam)
    cell = nt.nodes.new('ShaderNodeTexWhiteNoise'); cell.noise_dimensions = '3D'
    fl = nt.nodes.new('ShaderNodeVectorMath'); fl.operation = 'FLOOR'
    sc_ = nt.nodes.new('ShaderNodeVectorMath'); sc_.operation = 'DIVIDE'; sc_.inputs[1].default_value = (seam_x, seam_x, seam_z)
    nt.links.new(tc.outputs['Object'], sc_.inputs[0]); nt.links.new(sc_.outputs[0], fl.inputs[0]); nt.links.new(fl.outputs[0], cell.inputs['Vector'])
    var = op('ADD', op('MULTIPLY', cell.outputs['Value'], 0.25), 0.88)
    f = op('MULTIPLY', var, op('ADD', op('MULTIPLY', seam, 0.75), 0.25))
    cm = nt.nodes.new('ShaderNodeMix'); cm.data_type = 'RGBA'; cm.blend_type = 'MULTIPLY'; cm.inputs['Factor'].default_value = 1.0
    cm.inputs['A'].default_value = (*[float(x) for x in rgb], 1)
    cb = nt.nodes.new('ShaderNodeCombineColor')
    for ch in ('Red', 'Green', 'Blue'):
        nt.links.new(f, cb.inputs[ch])
    nt.links.new(cb.outputs['Color'], cm.inputs['B'])
    nt.links.new(cm.outputs['Result'], b.inputs['Base Color'])
    b.inputs['Metallic'].default_value = 0.75
    gr = nt.nodes.new('ShaderNodeTexNoise'); gr.inputs['Scale'].default_value = 40.0
    mp = nt.nodes.new('ShaderNodeMapping'); mp.inputs['Scale'].default_value = (1.0, 1.0, 30.0)
    nt.links.new(tc.outputs['Object'], mp.inputs['Vector']); nt.links.new(mp.outputs['Vector'], gr.inputs['Vector'])
    rr = nt.nodes.new('ShaderNodeMapRange'); rr.inputs['To Min'].default_value, rr.inputs['To Max'].default_value = 0.28, 0.42
    nt.links.new(gr.outputs['Fac'], rr.inputs['Value']); nt.links.new(rr.outputs['Result'], b.inputs['Roughness'])
    bp = nt.nodes.new('ShaderNodeBump'); bp.inputs['Strength'].default_value = 0.35; bp.inputs['Distance'].default_value = 0.004
    nt.links.new(seam, bp.inputs['Height']); nt.links.new(bp.outputs['Normal'], b.inputs['Normal'])
    return m


def office_glass(name, lit_rgb, tint=(0.008, 0.01, 0.02), strength=1.4):
    """a 2049 tower's glazing: dark tinted glass, a grid of office windows behind it lit at random in the texture's own light colour
    (no rooms modelled: no curtains, nothing domestic)"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (*tint, 1)
    b.inputs['Metallic'].default_value = 0.6
    b.inputs['Roughness'].default_value = 0.06
    tc = nt.nodes.new('ShaderNodeTexCoord')
    br = nt.nodes.new('ShaderNodeTexBrick')
    br.inputs['Scale'].default_value = 1.0
    br.inputs['Mortar Size'].default_value = 0.22
    br.inputs['Brick Width'].default_value = 1.2
    br.inputs['Row Height'].default_value = 0.9
    br.offset = 0.0
    br.inputs['Color1'].default_value = (1, 1, 1, 1); br.inputs['Color2'].default_value = (0, 0, 0, 1)
    br.inputs['Mortar'].default_value = (0, 0, 0, 1)
    mp = nt.nodes.new('ShaderNodeMapping'); mp.inputs['Rotation'].default_value = (math.pi / 2, 0, 0)
    nt.links.new(tc.outputs['Object'], mp.inputs['Vector']); nt.links.new(mp.outputs['Vector'], br.inputs['Vector'])
    on = nt.nodes.new('ShaderNodeMath'); on.operation = 'GREATER_THAN'; on.inputs[1].default_value = 0.72
    nt.links.new(br.outputs['Color'], on.inputs[0])
    mx = nt.nodes.new('ShaderNodeMix'); mx.data_type = 'RGBA'; mx.inputs['A'].default_value = (0, 0, 0, 1)
    mx.inputs['B'].default_value = (*[float(x) for x in lit_rgb], 1)
    nt.links.new(on.outputs[0], mx.inputs['Factor'])
    nt.links.new(mx.outputs['Result'], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = strength
    return m


def collar_glass(name, rgb):
    """a collar's glass skin: thin glass tinted in the collar's hue -- the lit band behind it shows through coloured, the street's
    lights catch its face (a Fresnel mix of clear tinted transmission and a sharp gloss)"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    for nd in list(nt.nodes):
        if nd.type != 'OUTPUT_MATERIAL':
            nt.nodes.remove(nd)
    out = next(nd for nd in nt.nodes if nd.type == 'OUTPUT_MATERIAL')
    tr = nt.nodes.new('ShaderNodeBsdfTransparent')
    tr.inputs['Color'].default_value = (*[float(0.1 + 0.9 * x) for x in rgb], 1)
    gl = nt.nodes.new('ShaderNodeBsdfGlossy')
    gl.inputs['Roughness'].default_value = 0.08
    gl.inputs['Color'].default_value = (*[float(0.12 + 0.3 * x) for x in rgb], 1)   # (a dark gloss: the sky's and the fill's
    # reflection must not wash the band's violet out to lavender)
    fr = nt.nodes.new('ShaderNodeFresnel')
    fr.inputs['IOR'].default_value = 1.5
    mx = nt.nodes.new('ShaderNodeMixShader')
    nt.links.new(fr.outputs[0], mx.inputs['Fac'])
    nt.links.new(tr.outputs[0], mx.inputs[1])
    nt.links.new(gl.outputs[0], mx.inputs[2])
    nt.links.new(mx.outputs[0], out.inputs['Surface'])
    return m


def struct_materials(key, tex, st, pbr, art, tex_dir):
    """phase 1's materials (wall, glass, lit, frame, trim, garage, door, rooms) with the colour floors, metals and roughness the
    spec asks for; then steel, foliage, the building's own sign, the bay's body (the wall's siding), one lit material per lit element"""
    h, w = tex.shape[:2]
    med = lambda px: np.median(region(tex, *px), 0) if px else None
    els = st.get('elements', [])
    if st.get('ribbons'):
        rgb = tex[..., :3].reshape(-1, 3)
        lum = rgb @ LUM
        wall_c = np.median(rgb[lum < np.percentile(lum, 40)], 0)
        trim_c = np.median(rgb[lum > np.percentile(lum, 85)], 0)
    else:
        wall_c = med(st['wall_px'])
        if st.get('trim_pct'):
            px = region(tex, *st['trim_px'])
            l_ = px @ LUM
            trim_c = np.median(px[l_ >= np.percentile(l_, st['trim_pct'])], 0)
        else:
            trim_c = med(st['trim_px'])
        if st.get('ashlar'):
            wall_c = trim_c * 0.55
    if st.get('wall_mode'):   # (the wall's colour: its texels' commonest colour that is not the painted black between them)
        px = region(tex, *st['wall_px'])
        px = px[(px @ LUM) > 0.03]
        vals, cnt = np.unique(np.round(px, 3), axis=0, return_counts=True)
        wall_c = vals[np.argmax(cnt)] if len(vals) else wall_c
    gt_ = gl_tint(int(key, 16)) if GL_TINT_ON else np.ones(3)   # (lane 7: lit as the game lights it -- texel x its vertex colour)
    wall_c, trim_c = np.asarray(wall_c)[:3] * gt_, np.asarray(trim_c)[:3] * gt_
    wf, tf = st.get('floors', (0.006, 0.02))
    wl0 = srgb2lin(wall_c) * np.asarray(st.get('wall_bias', (1.0, 1.0, 1.0)))
    wall_l, trim_l = _floor(wl0, wf), _floor(srgb2lin(trim_c), tf)
    if not st.get('tower2049') and not st.get('wall_black'):
        # (phase 1f: an SF building's wall and trim kept readable by night under the street's light and the wash, in the texture's
        # own hue -- a dark painted wall (8b83's navy, 7e86's maroon, 50c6's teal) lifted to NIGHT_WALL's luminance, its trim to
        # NIGHT_TRIM; a lighter wall or trim is left as it is. The bay houses read at 0.031-0.036.)
        wall_l, trim_l = _floor(wall_l, NIGHT_WALL), _floor(trim_l, NIGHT_TRIM)
    if int(key, 16) in HUE_FLOOR:
        # (phase 1g: the near-black walls the audit could not read at night -- lifted further, in the texture's own hue)
        wall_l, trim_l = _floor(wall_l, HUE_FLOOR_WALL), _floor(trim_l, HUE_FLOOR_WALL * 1.25)
    if st.get('keep_contrast'):
        # (phase 1h lane 4: the texture's trim-to-wall contrast kept through the night floors -- 8b83's cornice and sill greys (41-66)
        # are 3x its navy wall's luminance; floored to NIGHT_WALL, the wall overtook the trim and every bay frame read black (B107))
        L_ = np.array([0.2126, 0.7152, 0.0722])
        ratio = float(srgb2lin(trim_c) @ L_) / max(float(wl0 @ L_), 1e-5)
        if ratio > 1.0:
            trim_l = _floor(trim_l, float(wall_l @ L_) * ratio)
    tint = lambda lin, tid: tuple(float(x) for x in (np.clip(lin / np.maximum(tex_mean(f'{art}/{tid}_albedo.png'), 1e-3), 0, 4) if tid else lin))
    tid, tile = st['wall_tex']
    painted = not st.get('ribbons') and not st.get('ashlar') and not st.get('trim_metal') and st.get('paint', True)
    seed = int(key[:6], 16)
    if tid == 'distressed_painted_planks' and painted:   # (wood siding, painted)
        wall = siding(f'of_fac1b_{key}_wall', _floor(wall_l, wf))
    elif tid in ('painted_plaster_wall', 'concrete_wall_003', 'beige_wall_001'):   # (stucco, cast concrete, stone: no image, no repeat)
        wall = surface(f'of_fac1b_{key}_wall', _floor(wall_l, wf), 'stucco' if tid == 'painted_plaster_wall' else 'concrete', seed,
                       st.get('streaks', 0.25), st.get('pour', 0.0), st.get('streak_fade', False))
    else:
        wall = pbr(f'of_fac1b_{key}_wall', tid, tile, tint(wall_l, tid), st.get('wall_rough', 0.75), st.get('wall_metal', 0.0))
        grime(wall, st.get('streaks', 0.25), seed)
    tid2, tile2 = st['trim_tex']
    tp = np.asarray(st['trim_paint']) if st.get('trim_paint') else trim_paint(trim_l, wall_l)
    if st.get('trim_from_tex'):   # (phase 1e: the trim in the texture's own trim tone -- the bay houses' lighter teal or green over
        # their darker wall: its commonest texel lighter than the wall that carries a hue, below the lit glass's value (68a1 and c360
        # 394239, 24bf 423939, 6eec 424239: the same palette entry in each colourway, on the frames, sills and cornice) -- at the
        # value the trim reads at under the street's light, kept in its hue and saturation)
        rgb_ = tex[..., :3].reshape(-1, 3)
        l_ = rgb_ @ LUM
        ch_ = rgb_.max(1) - rgb_.min(1)
        cand = rgb_[(l_ > 0.2) & (l_ < 0.39) & (ch_ > 0.025)]
        if len(cand):
            vals, cnt = np.unique(np.round(cand, 3), axis=0, return_counts=True)
            tl_ = srgb2lin(vals[np.argmax(cnt)])
            tp = tl_ * (st['trim_from_tex'] / max(float(tl_ @ LUM), 1e-4))
            # (phase 1h lane 8: lit as the game lights it, like the wall -- the texel's teal under the street's warm vertex light is
            # GL's dark brown; untinted at 0.19 the trim read white-cream: the reviewer's "white-trimmed Victorians")
            tp = tp * (gl_tint(int(key, 16)) if GL_TINT_ON else 1.0)
    if painted:   # (SF trim: painted, kept)
        trim = paint(f'of_fac1b_{key}_trim', tp, st.get('trim_rough', 0.42))
        trim_l = tp
    else:
        trim = pbr(f'of_fac1b_{key}_trim', tid2, tile2, tint(trim_l, tid2), 0.55, st.get('trim_metal', 0.0))
    glass = bpy.data.materials.new(f'of_fac1b_{key}_glass')
    glass.use_nodes = True
    b = glass.node_tree.nodes['Principled BSDF']
    dk = (tex[..., :3] @ LUM) < 0.12
    gl = srgb2lin(np.median(tex[..., :3][dk], 0)) if dk.any() else np.array([0.01, 0.012, 0.02])
    b.inputs['Base Color'].default_value = (*[float(x) * 0.6 + 0.004 for x in gl], 1)
    b.inputs['Roughness'].default_value = 0.04
    b.inputs['Metallic'].default_value = 0.6
    if st.get('glass_px'):   # (glazing the texture paints in a colour of its own, lit: that colour, glowing softly through it)
        gc = srgb2lin(np.median(region(tex, *st['glass_px']), 0))
        b.inputs['Base Color'].default_value = (*[float(x) * 0.5 for x in gc], 1)
        b.inputs['Metallic'].default_value = 0.3
        b.inputs['Emission Color'].default_value = (*[float(x) for x in gc], 1)
        b.inputs['Emission Strength'].default_value = 0.8
    out = [wall, glass]
    lum = tex[..., :3] @ LUM
    lits = tex[..., :3][lum > 0.45]
    if st.get('ribbons'):
        g_ = tex[..., :3][((tex[..., 2] - tex[..., 0] > 0.08) | (tex[..., 1] - tex[..., 0] > 0.12)) & (lum > 0.25)]
        lits = g_ if len(g_) else lits
    lc = srgb2lin(lits.mean(0) * gt_) if len(lits) else np.array([1.0, 0.8, 0.55])
    for k_, (mul, warm, s) in enumerate(((1.0, 0.0, 3.0 * F.GLOW), (0.9, 0.2, 2.2 * F.GLOW), (0.75, -0.05, 1.5 * F.GLOW))):
        c = np.clip(lc / max(lc.max(), 1e-3) * mul + np.array([warm, warm * 0.4, -warm]), 0, 1)
        out.append(_emit(f'of_fac1b_{key}_lit{k_}', c, s, 0.3))
    frame = (paint(f'of_fac1b_{key}_frame', trim_l, 0.35) if painted else
             pbr(f'of_fac1b_{key}_frame', None, 1, tuple(float(x) for x in (trim_l if not st.get('ribbons') else (0.03, 0.03, 0.035))), 0.45, 0.0 if not st.get('ribbons') else 0.8))
    if st.get('wall_metal', 0) > 0.6:   # (a steel door's leaf: the wall's steel)
        garage = pbr(f'of_fac1b_{key}_garage', st['wall_tex'][0], st['wall_tex'][1], tint(wall_l, st['wall_tex'][0]), 0.45, st['wall_metal'])
    elif painted and st.get('garage_lift'):   # (a panelled garage door painted a lighter shade of the wall, as the trim frames it)
        garage = paint(f'of_fac1b_{key}_garage', _floor(np.asarray(wall_l) * st['garage_lift'], 0.06), 0.45)
    elif painted:   # (a panelled wood garage door, painted the wall's darker accent; the front door a deep shade of it, glossy)
        garage = paint(f'of_fac1b_{key}_garage', _floor(np.asarray(wall_l) * 0.7, 0.02), 0.45)
    else:
        garage = pbr(f'of_fac1b_{key}_garage', 'painted_metal_shutter', 2.0, tint(_floor(trim_l * 0.8, 0.02), 'painted_metal_shutter'), 0.55)
    door = paint(f'of_fac1b_{key}_door', _floor(np.asarray(wall_l) * 0.45, 0.012), 0.25) if painted else pbr(f'of_fac1b_{key}_door', 'black_painted_planks', 1.2, (1.0, 1.0, 1.0), 0.5)
    out += [frame, trim, garage, door]
    rms = F.room_materials(key + '_1b', lc, tex_dir)
    # (a room shows only through its window: a camera ray must have passed the pane, which lets light straight through as a
    # refraction of index 1, to see it; from anywhere else -- a gap at a shell's open side -- the room is not there)
    for m in rms[:5]:
        nt = m.node_tree
        mixn = next(x for x in nt.nodes if x.type == 'MIX_SHADER' and x.inputs['Fac'].links and x.inputs['Fac'].links[0].from_node.type == 'NEW_GEOMETRY')
        geo = mixn.inputs['Fac'].links[0].from_node
        lp = nt.nodes.new('ShaderNodeLightPath')
        lt_ = nt.nodes.new('ShaderNodeMath'); lt_.operation = 'LESS_THAN'; lt_.inputs[1].default_value = 0.5
        nt.links.new(lp.outputs['Transmission Depth'], lt_.inputs[0])
        mxn = nt.nodes.new('ShaderNodeMath'); mxn.operation = 'MAXIMUM'
        nt.links.new(geo.outputs['Backfacing'], mxn.inputs[0])
        nt.links.new(lt_.outputs[0], mxn.inputs[1])
        nt.links.new(mxn.outputs[0], mixn.inputs['Fac'])
    pane = rms[5]
    nt = pane.node_tree
    tr = next(x for x in nt.nodes if x.type == 'BSDF_TRANSPARENT')
    rf = nt.nodes.new('ShaderNodeBsdfRefraction')
    rf.inputs['IOR'].default_value = 1.0
    rf.inputs['Roughness'].default_value = 0.0
    for l_ in list(tr.outputs[0].links):
        nt.links.new(rf.outputs[0], l_.to_socket)
    nt.nodes.remove(tr)
    out += rms
    steel = pbr(f'of_fac1b_{key}_steel', 'metal_plate', 1.0, (0.12, 0.12, 0.13), 0.45, 0.85)
    plant = pbr(f'of_fac1b_{key}_plant', 'foliage', 0.8, (0.6, 0.9, 0.5), 0.8)
    # (the building's own sign: ours, in the colour of the original's at that place)
    sgn = [el for el in els if el[0] in ('signbox', 'signband')]
    if sgn:
        el = sgn[0]
        px = region(tex, el[1], el[2], el[3], el[4])
        l_ = px @ LUM
        c = srgb2lin(np.median(px[l_ >= np.percentile(l_, 70)], 0))
        _, path = sign_for(c, (el[2] - el[1]) / max(1e-3, (el[4] - el[3])) * 4, int(key[:4], 16))
        sm = sign_material(f'of_fac1b_{key}_sign', path, c)
    else:
        sm = steel
    body = wall
    blind = bpy.data.materials.new(f'of_fac1b_{key}_blind')   # (a lit room's drawn blind at the glass)
    blind.use_nodes = True
    nt = blind.node_tree
    bb = nt.nodes['Principled BSDF']
    ti = nt.nodes.new('ShaderNodeTexImage')
    ti.image = F._interiors(tex_dir)[0]
    tc = nt.nodes.new('ShaderNodeTexCoord')
    mp = nt.nodes.new('ShaderNodeMapping'); mp.inputs['Scale'].default_value = (0.6, 0.6, 0.6)
    nt.links.new(tc.outputs['Object'], mp.inputs['Vector'])
    nt.links.new(mp.outputs['Vector'], ti.inputs['Vector'])
    c_ = np.clip(lc / max(float(lc.max()), 1e-3), 0.35, 1.0)
    mx_ = nt.nodes.new('ShaderNodeMix'); mx_.data_type = 'RGBA'; mx_.blend_type = 'MULTIPLY'; mx_.inputs['Factor'].default_value = 0.85
    mx_.inputs['B'].default_value = (*[float(x) for x in c_], 1)
    nt.links.new(ti.outputs['Color'], mx_.inputs['A'])
    nt.links.new(mx_.outputs['Result'], bb.inputs['Base Color'])
    nt.links.new(mx_.outputs['Result'], bb.inputs['Emission Color'])
    bb.inputs['Emission Strength'].default_value = 2.2
    out += [steel, plant, sm, body, blind]
    if any(el[0] == 'mural' for el in els):   # (the original's own mural art on the wall: its texels upscaled, matte paint)
        out_m = art_material(f'of_fac1b_{key}_mural', original_art(int(key, 16), tex), 0.8, 0.0)
    else:
        out_m = None
    for i in glow_elements(els):
        el = els[i]
        px = region(tex, el[1], el[2], el[3], el[4])
        l_ = px @ LUM
        c = srgb2lin(np.median(px[l_ >= np.percentile(l_, 60)], 0))
        c = np.clip(c / max(float(c.max()), 1e-3), 0, 1)
        out.append(_emit(f'of_fac1b_{key}_glow{i}', c, {'glowband': 1.1, 'lamp': 12.0, 'beacon': 8.0}[el[0]]))
    if out_m is not None:
        out.append(out_m)
    if st.get('tower2049'):   # (the game's 2049 structures: a metal panel body, office glazing; no SF vocabulary)
        out[WALL] = metal_panels(f'of_fac1d_{key}_metal', _floor(srgb2lin(wall_c), st.get('metal_floor', 0.03)), seed=seed)
        out[BODY] = out[WALL]
        # (phase 1e: the glazing dark, no random offices: the lit ones are built only where the texture's own texels are lit, in
        # their colour -- office_lights)
        gt = (0.008, 0.01, 0.02)
        if st.get('ribbons'):   # (the glazing the texture paints in a colour of its own -- 1699's blue, c8a0's green: that glass's tint)
            l_ = tex[..., :3] @ LUM
            mid = tex[..., :3][(l_ > np.percentile(l_, 40)) & (l_ < np.percentile(l_, 90))]
            if len(mid):
                gt = tuple(float(x) * 0.35 for x in srgb2lin(np.median(mid, 0)))
        out.append(office_glass(f'of_fac1d_{key}_office', np.clip(lc / max(float(lc.max()), 1e-3), 0, 1), tint=gt, strength=0.0))
        if st.get('ribbons'):   # (its coloured glass reads at night as the texture paints it: a faint glow of that colour)
            bo = out[-1].node_tree.nodes['Principled BSDF']
            for nd in list(bo.inputs['Emission Color'].links):
                out[-1].node_tree.links.remove(nd)
            gc_ = np.array(gt) / max(float(max(gt)), 1e-4)
            bo.inputs['Emission Color'].default_value = (*[float(x) for x in gc_], 1)
            bo.inputs['Emission Strength'].default_value = 0.12
        hues = []
        for i in glow_elements(els):   # (the collars in the texture's own hue, saturated: violet or cyan, lit behind tinted glass)
            el = els[i]
            px = region(tex, el[1], el[2], el[3], el[4])
            px = px[(px @ LUM) >= np.percentile(px @ LUM, 50)]
            hh, ss_, vv = colorsys.rgb_to_hsv(*[float(x) for x in np.median(px, 0)])
            hues.append(hh)
            m_ = out[GLOW0 + glow_elements(els).index(i)]
            if el[0] == 'glowband':
                hh = (hh + st.get('collar_hue_shift', 0.0)) % 1.0
                c = np.array(colorsys.hsv_to_rgb(hh, st.get('collar_sat', 0.82), 1.0)) ** 2.2
                bb_ = m_.node_tree.nodes['Principled BSDF']
                bb_.inputs['Emission Color'].default_value = (*[float(x) for x in c], 1)
                bb_.inputs['Base Color'].default_value = (*[float(x) * 0.2 for x in c], 1)
                bb_.inputs['Emission Strength'].default_value = st.get('collar_glow', 2.4)
        hh = (float(np.median(hues)) if hues else 0.68) + st.get('collar_hue_shift', 0.0)
        out.append(collar_glass(f'of_fac1e_{key}_collarglass', np.array(colorsys.hsv_to_rgb(hh % 1.0, st.get('collar_glass_sat', 0.6), 1.0)) ** 2.2))
        # (the offices the texture shows lit: two levels, its bright texels and its dim ones, in their own hue)
        lit_px = tex[..., :3][(tex[..., :3] @ LUM) > st.get('office_dim', 0.2)]
        oc = srgb2lin(np.median(lit_px, 0)) if len(lit_px) else np.array([0.6, 0.6, 0.8])
        oc = np.clip(oc / max(float(oc.max()), 1e-3), 0, 1)
        out.append(_emit(f'of_fac1e_{key}_officelit', oc, 2.2 * F.GLOW, 0.2))
        out.append(_emit(f'of_fac1e_{key}_officedim', oc, 0.35 * F.GLOW, 0.1))
    return out, ('ribbons' if st.get('ribbons') else 'struct'), wall_c


# ------------------------------------------------------------------ geometry helpers
def face_groups2(ob):
    """oneframe_facade.face_groups, with the groups of one wall joined: the original's triangles of one plane whose uv mappings
    differ only by the texel snapping of its uv (a wall split into strips that way would cut every window across a strip's
    edge); each joined group's uv re-read in its first group's mapping. Each group lists the face_groups it holds ('old')."""
    gs = face_groups(ob)
    out = []
    for i, g in enumerate(gs):
        for h in out:
            if (h['n'].dot(g['n']) > 0.999 and abs((g['O'] - h['O']).dot(h['n'])) < 0.05
                    and (g['T'] - h['T']).length < 0.02 * h['T'].length + 1e-6 and (g['B'] - h['B']).length < 0.02 * h['B'].length + 1e-6
                    and (g['O'] - h['O']).length < 0.3):
                T, B = h['T'], h['B']
                tt, tb, bb = T.dot(T), T.dot(B), B.dot(B)
                det = tt * bb - tb * tb
                for (u, v) in g['uv']:
                    q = g['O'] + g['T'] * u + g['B'] * v - h['O']
                    a, b = q.dot(T), q.dot(B)
                    h['uv'].append(((a * bb - b * tb) / det, (b * tt - a * tb) / det))
                h['old'].append(i)
                break
        else:
            out.append({'O': g['O'], 'T': g['T'], 'B': g['B'], 'n': g['n'], 'uv': list(g['uv']), 'old': [i]})
    wpts = lambda h: [h['O'] + h['T'] * u + h['B'] * v for (u, v) in h['uv']]
    cen = lambda ps: sum(ps, Vector()) / max(1, len(ps))
    # (the original's doubled layers: a second copy of a face in its own plane and place with a slightly different uv mapping -- the
    # game draws the triangle twice; one face is built, not two in each other)
    keep = []
    for h in out:
        ph = wpts(h)
        for k in keep:
            pk = wpts(k)
            if (h['n'].dot(k['n']) > 0.995 and abs((h['O'] - k['O']).dot(k['n'])) < 0.1 and (cen(ph) - cen(pk)).length < 0.3
                    and abs(max((p - cen(ph)).length for p in ph) - max((p - cen(pk)).length for p in pk)) < 0.3):
                k['old'] += h['old']
                break
        else:
            keep.append(h)
    out = keep
    # (one quad of the original's drawn as two triangles with two uv mappings -- a face that is not quite flat, or a trapezoid laid
    # with a square of texture: the two halves joined into one face, its mapping the least-squares fit of both, so an element
    # spanning the quad is built across it, not dropped at each half's diagonal)
    merged = True
    while merged:
        merged = False
        for a in range(len(out)):
            for b in range(a + 1, len(out)):
                ga, gb = out[a], out[b]
                if ga['n'].dot(gb['n']) < 0.8:
                    continue
                pa, pb = wpts(ga), wpts(gb)
                shared = 0
                for (ua, pA) in zip(ga['uv'], pa):
                    for (ub, pB) in zip(gb['uv'], pb):
                        if abs(ua[0] - ub[0]) < 2e-3 and abs(ua[1] - ub[1]) < 2e-3 and (pA - pB).length < 0.05:
                            shared += 1
                            break
                if shared < 2:
                    continue
                uvs = list(ga['uv']) + list(gb['uv'])
                P = pa + pb
                A = np.array([[1.0, u, v] for (u, v) in uvs])
                X, *_ = np.linalg.lstsq(A, np.array([[p.x, p.y, p.z] for p in P]), rcond=None)
                O, T, B = Vector(X[0]), Vector(X[1]), Vector(X[2])
                nn = T.cross(B)
                if nn.length < 1e-9:
                    continue
                nn.normalize()
                if nn.dot(ga['n'] + gb['n']) < 0:
                    nn = -nn
                out[a] = {'O': O, 'T': T, 'B': B, 'n': nn, 'uv': uvs, 'old': ga['old'] + gb['old']}
                del out[b]
                merged = True
                break
            if merged:
                break
    return out


def tile_rows(j, Bz, H):
    """spec row -> the face's v in tile j, where the game draws that row (even tiles as stored, odd mirrored); and whether the game
    draws the tile upright (row 0 at its foot). An upside-down tile keeps its windows, bands and relief where the game shows them
    (each built upright), but not what stands on the ground (garages, doors, bays, canopies...)"""
    upright = (Bz < 0) != (j % 2 == 1)
    if j % 2 == 0:
        return (lambda r, j=j: j + 1 - r / H), upright
    return (lambda r, j=j: j + r / H), upright


def _seg_clip(pa, pb, umin, umax):
    """the part of a plan segment (u, d) within umin..umax, or None"""
    (ua, da), (ub, db) = pa, pb
    if abs(ub - ua) < 1e-9:
        return (pa, pb) if umin - 1e-6 <= ua <= umax + 1e-6 else None
    t0, t1 = (umin - ua) / (ub - ua), (umax - ua) / (ub - ua)
    lo, hi = max(0.0, min(t0, t1)), min(1.0, max(t0, t1))
    if hi - lo < 1e-4:
        return None
    lerp = lambda t: (ua + (ub - ua) * t, da + (db - da) * t)
    return lerp(lo), lerp(hi), lo, hi


def sphere(M, c, r, mi, seg=8, ring=4, n=None):
    """a rivet's head: the front half of a sphere (low, seg x ring), its flat side on the wall (n: its outward axis)"""
    n = n or Vector((0, 0, 1))
    a = n.orthogonal().normalized()
    b = n.cross(a)
    pts = lambda i, k: c + (a * math.cos(2 * math.pi * i / seg) + b * math.sin(2 * math.pi * i / seg)) * r * math.cos(math.pi / 2 * k / ring) + n * r * 0.8 * math.sin(math.pi / 2 * k / ring)
    for k in range(ring):
        for i in range(seg):
            q = [pts(i, k), pts(i + 1, k), pts(i + 1, k + 1), pts(i, k + 1)]
            if k == ring - 1:
                q = q[:3]
            _quad(M, q, (sum(q, Vector()) / len(q)) - c, mi)


def tapered(M, top_c, bot_c, ex, n, w, d_top, d_bot, mi):
    """a bracket (a console): a block from top_c down to bot_c on the wall, d_top deep at the top, d_bot at the foot"""
    hw = ex * (w / 2)
    q = [top_c - hw, top_c + hw, bot_c + hw, bot_c - hw]
    f = [top_c - hw + n * d_top, top_c + hw + n * d_top, bot_c + hw + n * d_bot, bot_c - hw + n * d_bot]
    _quad(M, f, n, mi)
    _quad(M, [q[0], q[3], f[3], f[0]], -ex, mi)
    _quad(M, [q[1], f[1], f[2], q[2]], ex, mi)
    _quad(M, [q[2], f[2], f[3], q[3]], (bot_c - top_c), mi)
    _quad(M, [q[0], f[0], f[1], q[1]], (top_c - bot_c), mi)


# ------------------------------------------------------------------ an opening's unit
def unit(M, p00, p10, p11, p01, n, kind, lit_mat, rnd, opts, rooms, W_tex, xs_map=None, arch=None):
    """an opening's unit behind the wall plane: reveals, glass and the room behind (or the door / garage door / louvres), frame,
    mullions (at the spec's texel x, or every 0.9 m), transom, sill; opts as in oneframe_specs. arch: (spring height share 0..1)"""
    depth = opts.get('depth', {'win': DEPTH, 'arch': DEPTH, 'door': 0.3, 'garage': 0.35, 'shop': 0.3, 'ribbon': 0.12, 'louvre': 0.16}[kind])
    d = -n * depth
    for qa, qb in ((p00, p10), (p10, p11), (p11, p01), (p01, p00)):
        _quad(M, [qa, qb, qb + d, qa + d], (p00 + p11) / 2 - (qa + qb) / 2, FRAMEM if kind not in ('ribbon', 'louvre') else (WALL if kind == 'ribbon' else TRIM))
    wu, wv = (p10 - p00).length, (p01 - p00).length
    ex, ey = (p10 - p00).normalized(), (p01 - p00).normalized()
    c = (p00 + p11) / 2 + d * 0.85
    fd = depth * 0.3
    sw = opts.get('surround')
    if sw:
        cw = (p00 + p11) / 2 + n * 0.03
        M.box(cw + ey * (wv / 2 + sw / 2), ex, ey, n, wu + 2 * sw, sw, 0.06, TRIM)
        M.box(cw - ey * (wv / 2 + sw / 2), ex, ey, n, wu + 2 * sw, sw, 0.06, TRIM)
        M.box(cw + ex * (wu / 2 + sw / 2), ex, ey, n, sw, wv, 0.06, TRIM)
        M.box(cw - ex * (wu / 2 + sw / 2), ex, ey, n, sw, wv, 0.06, TRIM)
    hd = opts.get('hood')
    if hd:
        top = (p01 + p11) / 2 + ey * ((sw or 0) + 0.09)
        M.box(top + n * hd / 2, ex, ey, n, wu + 2 * (sw or 0) + 0.3, 0.1, hd, TRIM)
        M.box(top + ey * 0.1 + n * (hd * 0.6) / 2, ex, ey, n, wu + 2 * (sw or 0) + 0.18, 0.1, hd * 0.6, TRIM)
        for sgn in (-1, 1):
            tapered(M, top - ey * 0.05 + ex * sgn * (wu / 2 + (sw or 0) + 0.05), top - ey * 0.4 + ex * sgn * (wu / 2 + (sw or 0) + 0.05), ex, n, 0.09, hd * 0.9, 0.03, TRIM)
    if kind == 'louvre':
        _quad(M, [p00 + d, p10 + d, p11 + d, p01 + d], n, WALL)
        k = max(2, int(wv / 0.14))
        for i in range(k):
            M.box(p00 + ex * (wu / 2) + ey * (wv * (i + 0.5) / k) + d * 0.45, ex, ey, n, wu, 0.035, depth * 0.7, TRIM)
        return 0
    if kind == 'garage':
        # a panelled wood door (four rows of raised panels) set back in its recessed frame, a cased opening with a head
        _quad(M, [p00 + d, p10 + d, p11 + d, p01 + d], n, GARAGE)
        rows_, cols_ = 4, max(2, int(round(wu / 0.75)))
        pw, ph = wu / cols_, wv / rows_
        for i in range(cols_):
            for j in range(rows_):
                q = p00 + d + ex * (pw * (i + 0.5)) + ey * (ph * (j + 0.5))
                M.box(q + n * 0.012, ex, ey, n, pw - 0.1, ph - 0.1, 0.024, GARAGE)
                M.box(q + n * 0.026, ex, ey, n, pw - 0.22, ph - 0.2, 0.012, GARAGE)
        for j in range(1, rows_):
            M.box(p00 + d + ex * (wu / 2) + ey * (ph * j) + n * 0.004, ex, ey, n, wu, 0.012, 0.008, FRAMEM)
        if opts.get('cased', True):
            cw = 0.12
            cc_ = (p00 + p11) / 2
            for sgn in (-1, 1):
                M.box(cc_ + ex * sgn * (wu / 2 + cw / 2) + n * 0.03, ex, ey, n, cw, wv, 0.06, TRIM)
            M.box(cc_ + ey * (wv / 2 + 0.09) + n * 0.04, ex, ey, n, wu + 2 * cw + 0.1, 0.18, 0.08, TRIM)
            M.box(cc_ + ey * (wv / 2 + 0.2) + n * 0.06, ex, ey, n, wu + 2 * cw + 0.2, 0.05, 0.12, TRIM)
        return 0
    want_room = rooms and opts.get('room', True) and kind in ROOM_DEPTH and opts.get('room_depth', 1) >= 0.25
    if opts.get('lit') is True and lit_mat is None:
        lit_mat = LIT0 + rnd.randrange(3)
    if opts.get('lit') is False:
        lit_mat = None
    back = (ROOM0 + (lit_mat - LIT0)) if lit_mat is not None else ROOMDARK
    # (no room fits: a lit window shows its room's light on drawn blinds at the glass, not a flat glow)
    glass = PANE if want_room else (BLIND if (lit_mat is not None and kind != 'ribbon') else (lit_mat if lit_mat is not None else GLASS))
    rkw = {'depth': opts.get('room_depth'), 'dots': opts.get('dots', 0), 'rnd': rnd, 'margin': opts.get('room_margin', 0.25)}
    if kind == 'door' and opts.get('entry'):
        return entry(M, p00, p10, p11, p01, n, lit_mat if lit_mat is not None else LIT0 + 1, rnd, opts, rooms)
    if kind == 'door':
        leaf = DOOR if not opts.get('metal') else GARAGE
        if opts.get('louvred'):
            _quad(M, [p00 + d, p10 + d, p11 + d, p01 + d], n, leaf)
            k = max(3, int(wv / 0.09))
            for i in range(k):
                M.box(p00 + ex * (wu / 2) + ey * (wv * (i + 0.5) / k) + d * 0.9 + n * 0.02, ex, ey, n, wu - 0.08, 0.03, 0.04, DOOR)
            M.box(c, ex, ey, n, FRAME, wv, fd, FRAMEM)
            return 0
        g0 = 0.68 if not opts.get('glazed') else 0.08
        split, split1 = p00 + (p01 - p00) * g0, p10 + (p11 - p10) * g0
        _quad(M, [p00 + d, p10 + d, split1 + d, split + d], n, leaf)
        _quad(M, [split + d, split1 + d, p11 + d, p01 + d], n, glass)
        if want_room:
            F._room(M, split + d, split1 + d, p11 + d, p01 + d, n, 'door', back, rooms, **rkw)
        M.box(c, ex, ey, n, FRAME * 0.7, wv, fd, FRAMEM)
        if opts.get('panelled') and g0 > 0.5:   # (raised panels on each leaf)
            for sx in (-0.25, 0.25):
                for sy, hh in ((0.18, 0.26), (0.5, 0.26)):
                    M.box(p00 + d + ex * (wu * (0.5 + sx)) + ey * (wv * sy) + n * 0.015, ex, ey, n, wu * 0.36, wv * hh, 0.03, DOOR)
        return 1
    corners = [p00 + d, p10 + d, p11 + d, p01 + d]
    _quad(M, corners, n, glass)
    if want_room:
        F._room(M, *corners, n, 'win' if kind == 'arch' else kind, back, rooms, **rkw)
    if kind in ('win', 'arch') and not opts.get('dots') and opts.get('mull', True) is not False and opts.get('style', 'sash') == 'sash':
        sashes(M, p00, p10, p11, p01, n, depth, opts, xs_map, hood=bool(hd), surround=bool(sw))
        return 1
    fw = FRAME if kind != 'ribbon' else 0.05
    M.box(c - ey * (wv / 2 - fw / 2), ex, ey, n, wu, fw, fd, FRAMEM)
    M.box(c + ey * (wv / 2 - fw / 2), ex, ey, n, wu, fw, fd, FRAMEM)
    M.box(c - ex * (wu / 2 - fw / 2), ex, ey, n, fw, wv, fd, FRAMEM)
    M.box(c + ex * (wu / 2 - fw / 2), ex, ey, n, fw, wv, fd, FRAMEM)
    if xs_map and opts.get('mullx'):
        for s in xs_map(opts['mullx']):
            if 0.02 < s < 0.98:
                M.box(c + ex * (wu * (s - 0.5)), ex, ey, n, fw * 0.9, wv, fd, FRAMEM)
    elif opts.get('mull', True):
        step = {'win': 0.9, 'arch': 0.9, 'shop': 1.6, 'ribbon': 1.5}[kind]
        nm = int(wu / step)
        for k in range(nm):
            M.box(c + ex * (wu * ((k + 1) / (nm + 1) - 0.5)), ex, ey, n, fw * 0.8, wv, fd, FRAMEM)
        if kind == 'win' and wv > 1.3:
            M.box(c + ey * (wv * 0.1), ex, ey, n, wu, fw * 0.8, fd, FRAMEM)
    if opts.get('transom_s') is not None:
        M.box(c + ey * (wv * (opts['transom_s'] - 0.5)), ex, ey, n, wu, fw * 0.9, fd, FRAMEM)
    if kind in ('win', 'shop', 'arch'):
        M.box((p00 + p10) / 2 - ey * 0.04 + n * 0.03, ex, ey, n, wu + 0.12, 0.07, DEPTH * 0.3 + 0.06, TRIM)
    return 1


def sashes(M, p00, p10, p11, p01, n, depth, opts, xs_map, hood=False, surround=False):
    """a painted wood window as San Francisco has them: the opening split into lights (the spec's mullion columns, or one light
    each 1.1 m) by casing posts; in each light a one-over-one double-hung sash pair (the upper sash on the outer track, the lower
    on the inner, stiles and rails, a meeting rail a little above half), a transom over them where the spec has one; a cased
    surround (or the spec's architrave), a head with its cap, a sill on an apron"""
    ex, ey = (p10 - p00).normalized(), (p01 - p00).normalized()
    wu, wv = (p10 - p00).length, (p01 - p00).length
    if xs_map and opts.get('mullx'):
        cuts = [0.0] + [s_ for s_ in xs_map(opts['mullx']) if 0.05 < s_ < 0.95] + [1.0]
    else:
        nl = opts.get('nlights') or max(1, int(round(wu / 1.1)))
        cuts = [i / nl for i in range(nl + 1)]
    ts = opts.get('transom_s')
    top = ts if (ts is not None and 0.5 < ts < 0.97) else 1.0
    post = 0.1
    base = p00 - n * depth
    for i in range(1, len(cuts) - 1):   # casing posts between lights
        M.box(base + ex * (wu * cuts[i]) + ey * (wv / 2) + n * (depth * 0.5), ex, ey, n, post, wv, depth, FRAMEM)
    if top < 1.0:   # the transom bar
        M.box(base + ex * (wu / 2) + ey * (wv * top) + n * (depth * 0.5), ex, ey, n, wu, 0.09, depth, FRAMEM)
    st_, rl = 0.05, 0.05
    for a_, b_ in zip(cuts[:-1], cuts[1:]):
        x0_ = wu * a_ + (post / 2 if a_ > 0 else 0)
        x1_ = wu * b_ - (post / 2 if b_ < 1 else 0)
        lw = x1_ - x0_
        if lw < 0.15:
            continue
        hh = wv * top - (0.045 if top < 1 else 0)
        meet = hh * 0.53
        for (z0_, z1_, inset) in ((0.0, meet + 0.02, 0.03), (meet - 0.02, hh, 0.065)):   # lower sash (inner), upper (outer)
            o_ = base + n * (depth - inset - 0.045)
            cx = x0_ + lw / 2
            for zz, h_ in ((z0_ + (0.08 if z0_ == 0 else rl) / 2, 0.08 if z0_ == 0 else rl), (z1_ - rl / 2, rl)):
                M.box(o_ + ex * cx + ey * zz, ex, ey, n, lw, h_, 0.04, FRAMEM)
            for xx in (x0_ + st_ / 2, x1_ - st_ / 2):
                M.box(o_ + ex * xx + ey * ((z0_ + z1_) / 2), ex, ey, n, st_, z1_ - z0_, 0.04, FRAMEM)
            if opts.get('panes') and z0_ > 0:   # (an upper sash of small panes)
                pc, pr = opts['panes']
                for k in range(1, pc):
                    M.box(o_ + ex * (x0_ + lw * k / pc) + ey * ((z0_ + z1_) / 2), ex, ey, n, 0.022, z1_ - z0_, 0.03, FRAMEM)
                for k in range(1, pr):
                    M.box(o_ + ex * cx + ey * (z0_ + (z1_ - z0_) * k / pr), ex, ey, n, lw, 0.022, 0.03, FRAMEM)
    cc = (p00 + p11) / 2
    if not surround:   # (a plain cased surround with its backband)
        cw = 0.07
        for sgn in (-1, 1):
            M.box(cc + ex * sgn * (wu / 2 + cw / 2) + n * 0.025, ex, ey, n, cw, wv + 0.02, 0.05, TRIM)
            M.box(cc + ex * sgn * (wu / 2 + cw - 0.012) + n * 0.04, ex, ey, n, 0.025, wv + 0.06, 0.08, TRIM)
        if not hood:
            M.box(cc + ey * (wv / 2 + 0.07) + n * 0.03, ex, ey, n, wu + 2 * cw, 0.14, 0.06, TRIM)
            M.box(cc + ey * (wv / 2 + 0.16) + n * 0.05, ex, ey, n, wu + 2 * cw + 0.1, 0.05, 0.1, TRIM)
    M.box((p00 + p10) / 2 - ey * 0.03 + n * 0.04, ex, ey, n, wu + 0.26, 0.06, depth * 0.4 + 0.1, TRIM)   # the sill
    M.box((p00 + p10) / 2 - ey * 0.13 + n * 0.02, ex, ey, n, wu + 0.1, 0.14, 0.04, TRIM)               # its apron


def entry(M, p00, p10, p11, p01, n, lit_mat, rnd, opts, rooms):
    """a San Francisco entry: set 0.9 m back into the wall under an arched head (a keystone at its crown, a moulded archivolt),
    plastered reveals, a stoop of two steps and a stone landing, at the back a panelled door with a lit transom over it and the
    fanlight in the arch"""
    D = opts.get('entry_depth', 0.9)
    ex, ey = (p10 - p00).normalized(), (p01 - p00).normalized()
    wu, wv = (p10 - p00).length, (p01 - p00).length
    # (phase 1h: opts square -- the texture draws the entry with a square head (8b83: rectangular, between grey jambs); the arch was
    # invented there. A square entry: the same recess, a flat lintel soffit, a moulded head over it, no keystone)
    square = opts.get('square')
    rise = 0.0 if square else min(wu * 0.5, wv * 0.3)
    spring = 1 - rise / wv
    ps0, ps1 = p00 + (p01 - p00) * spring, p10 + (p11 - p10) * spring
    d = -n * D
    for qa, qb in ((p00, p10), (p10, ps1), (ps0, p00)) + (((p11, p01),) if square else ()):   # floor and reveals (and the soffit)
        _quad(M, [qa, qb, qb + d, qa + d], (p00 + p11) / 2 - (qa + qb) / 2, TRIM if qa is p00 and qb is p10 else WALL)
    if square:
        M.box((p01 + p11) / 2 + ey * 0.09 + n * 0.05, ex, ey, n, wu + 0.36, 0.18, 0.1, TRIM)   # the head
    else:
        arch_head(M, p00, p10, ps0, ps1, p01, p11, n, D, WALL, TRIM)
        crown = (ps0 + ps1) / 2 + ey * rise
        M.box(crown + n * 0.05, ex, ey, n, 0.2, 0.32, 0.1, TRIM)                       # the keystone
        M.box(crown + ey * 0.2 + n * 0.06, ex, ey, n, wu * 0.5, 0.06, 0.12, TRIM)        # (a little hood over it)
        for sgn in (-1, 1):   # the arch's imposts
            M.box((ps0 if sgn < 0 else ps1) + ex * (sgn * 0.06) + n * 0.03, ex, ey, n, 0.24, 0.1, 0.06, TRIM)
    # the back: the door (to 0.78 of the springing), a transom over it lit from the hall
    b0 = p00 + d
    dh = wv * spring * 0.8
    door_c = b0 + ex * (wu / 2) + ey * (dh / 2)
    M.box(door_c + n * 0.02, ex, ey, n, wu, dh, 0.04, DOOR)
    for sx in (-0.25, 0.25):   # its raised panels: two tall over two short each side of the stile
        for sy, hh in ((0.22, 0.32), (0.66, 0.4)):
            M.box(b0 + ex * (wu * (0.5 + sx)) + ey * (dh * sy) + n * 0.045, ex, ey, n, wu * 0.36, dh * hh, 0.025, DOOR)
    M.box(b0 + ex * (wu * 0.72) + ey * (dh * 0.45) + n * 0.06, ex, ey, n, 0.05, 0.05, 0.05, TRIM)   # the knob
    t0, t1 = dh + 0.08, wv * spring
    if t1 - t0 > 0.12:
        tq = [b0 + ey * t0 + n * 0.01, b0 + ex * wu + ey * t0 + n * 0.01, b0 + ex * wu + ey * t1 + n * 0.01, b0 + ey * t1 + n * 0.01]
        _quad(M, tq, n, BLIND)
        M.box(b0 + ex * (wu / 2) + ey * (dh + 0.04) + n * 0.04, ex, ey, n, wu, 0.08, 0.06, FRAMEM)
    # the stoop: two steps down from the threshold, the lower one deeper
    foot = (p00 + p10) / 2
    for zc, dd, ww in ((-0.255, 0.62, wu + 0.3), (-0.085, 0.31, wu + 0.2)):
        M.box(foot + ey * zc + n * (dd / 2), ex, ey, n, ww, 0.17, dd, TRIM)
    return 1


def arch_head(M, p00, p10, ps0, ps1, p01, p11, n, depth, mi_wall, mi_ring):
    """the round head of an arched window: from its springing line (ps0..ps1) up to its crown; the wall's spandrels (the corners of
    the opening's rectangle outside the arch) filled flush, a brick ring (voussoirs) round the arch standing out 0.04 m"""
    ex = (ps1 - ps0).normalized()
    up = (p01 - ps0).normalized()
    r = (ps1 - ps0).length / 2
    rise = (p01 - ps0).length
    c0 = (ps0 + ps1) / 2
    k = 10
    arc = [c0 - ex * r * math.cos(math.pi * i / k) + up * rise * math.sin(math.pi * i / k) for i in range(k + 1)]
    # spandrels: fan from each top corner to the arc's half on its side
    for corner, rng in ((p01, range(0, k // 2)), (p11, range(k // 2, k))):
        for i in rng:
            _quad(M, [corner, arc[i], arc[i + 1]], n, mi_wall)
    d = -n * depth
    for i in range(k):   # the arch's soffit
        _quad(M, [arc[i], arc[i + 1], arc[i + 1] + d, arc[i] + d], c0 + up * rise * 0.3 - (arc[i] + arc[i + 1]) / 2, FRAMEM)
    for i in range(k):   # its voussoirs
        a, b = arc[i], arc[i + 1]
        oa, ob = c0 + (a - c0) * 1.0 + ((a - c0).normalized() * 0.16), c0 + (b - c0) + ((b - c0).normalized() * 0.16)
        _quad(M, [a + n * 0.04, b + n * 0.04, ob + n * 0.04, oa + n * 0.04], n, mi_ring)
        _quad(M, [oa, ob, ob + n * 0.04, oa + n * 0.04], (oa + ob) / 2 - c0, mi_ring)
    # the head's glass (behind) and its frame
    g = [c0 + d * 0.85] + [q + d * 0.85 for q in arc]
    for i in range(k):
        _quad(M, [g[0], g[i + 1], g[i + 2]], n, GLASS)
    for i in range(k):
        a, b = arc[i] + d * 0.8, arc[i + 1] + d * 0.8
        _quad(M, [a, b, b + (c0 - b).normalized() * 0.06, a + (c0 - a).normalized() * 0.06], n, FRAMEM)


# ------------------------------------------------------------------ the canted bay
def bay(M, world, n, B, H, el, xs4u, umin, umax, vr, lit_of, rnd, rooms, room_ray, up=Vector((0, 0, 1))):
    """a canted bay from its spec (oneframe_specs): its plan (back corners on the wall, its front `depth` m out) clipped to this
    piece's u range (a bay across the piece's edge: the part on this piece, closed at the cut)"""
    _, x0, xf0, xf1, x1, r0, r1, depth, storeys, bands = el[:10]
    opts = el[10] if len(el) > 10 else {}
    D = min(depth, BAY_MAX)
    ub0, uf0, uf1, ub1 = xs4u
    plan = [(ub0, 0.0), (uf0, D), (uf1, D), (ub1, 0.0)]
    va, vb = vr(r0), vr(r1)
    zlo = lambda v: world(0, v).z
    v_lo, v_hi = (va, vb) if zlo(va) < zlo(vb) else (vb, va)
    P3 = lambda u, d, v: world(u, v) + n * d
    cen = P3((ub0 + ub1) / 2, D * 0.4, v_lo)
    nwin = 0
    segs = []
    for f in range(3):
        cs = _seg_clip(plan[f], plan[f + 1], umin, umax)
        if cs:
            segs.append((f,) + cs)
    if not segs:
        return 0
    zv = lambda r: vr(r)
    for f, (ua, da), (ub, db), s0, s1 in segs:
        a0, b0 = P3(ua, da, v_lo), P3(ub, db, v_lo)
        fo = (b0 - a0).cross(up)
        if fo.length < 1e-6:
            continue
        fo.normalize()
        if fo.dot((a0 + b0) / 2 - cen) < 0:
            fo = -fo
        # (in this face's own s (0..1 along the full face) and v)
        fa, fb = plan[f], plan[f + 1]
        Pf = lambda s, v: P3(fa[0] + (fb[0] - fa[0]) * s, fa[1] + (fb[1] - fa[1]) * s, v)
        inset = 0.14 if f != 1 else 0.07
        xa, xb = (x0, xf0) if f == 0 else ((xf0, xf1) if f == 1 else (xf1, x1))
        rects = []
        flen = (Pf(1, v_lo) - Pf(0, v_lo)).length
        for st_ in storeys:
            # (phase 1h: a storey refitted to the face's height carries the texture's own light rows for it (bay_house_face): its
            # lit state is read there, where the texture draws that storey's window, never at the refitted rows)
            sr0, sr1 = st_[:2]
            lr0, lr1 = st_[2:4] if len(st_) >= 4 else (sr0, sr1)
            w0, w1 = max(inset, s0), min(1 - inset, s1)
            if (w1 - w0) >= 0.4 * (1 - 2 * inset) and (w1 - w0) * flen >= 0.45:
                q0, q1 = zv(sr0), zv(sr1)
                rects.append((w0, min(q0, q1), w1, max(q0, q1), lit_of(xa, xb, lr0, lr1)))
        ss = sorted(set([s0, s1] + [r[0] for r in rects] + [r[2] for r in rects]))
        ys = sorted(set([v_lo, v_hi] + [r[1] for r in rects] + [r[3] for r in rects]))
        ys = [y for y in ys if min(v_lo, v_hi) - 1e-9 <= y <= max(v_lo, v_hi) + 1e-9]
        for ia in range(len(ss) - 1):
            for ib in range(len(ys) - 1):
                cs_, cv = (ss[ia] + ss[ia + 1]) / 2, (ys[ib] + ys[ib + 1]) / 2
                if any(r[0] < cs_ < r[2] and r[1] < cv < r[3] for r in rects):
                    continue
                _quad(M, [Pf(ss[ia], ys[ib]), Pf(ss[ia + 1], ys[ib]), Pf(ss[ia + 1], ys[ib + 1]), Pf(ss[ia], ys[ib + 1])], fo, BODY)
        for s_0, va_, s_1, vb_, lm in rects:
            pa, pb = Pf(s_0, va_), Pf(s_0, vb_)
            if pa.z > pb.z:
                va_, vb_ = vb_, va_
            g = [Pf(s_0, va_), Pf(s_1, va_), Pf(s_1, vb_), Pf(s_0, vb_)]
            rd = 1.8
            if room_ray:   # (back from the glass, through the open wall behind the bay, into the house to its other walls)
                plane = world(0, v_lo)
                t0 = max(0.0, max((q - plane).dot(n) for q in g) / max(fo.dot(n), 0.2)) + 0.08
                rd = t0 + room_ray([q - fo * t0 for q in g], -fo, 1.8) - DEPTH - 0.15
            nl = opts.get('lights') if f == 1 else None
            nwin += unit(M, *g, fo, 'win', lm, rnd, {'room_depth': rd, 'room_margin': 0.05, 'nlights': nl}, rooms, 0)
        ex = (Pf(1, v_lo) - Pf(0, v_lo)).normalized()
        L = (Pf(s1, v_lo) - Pf(s0, v_lo)).length
        mid = lambda v: (Pf(s0, v) + Pf(s1, v)) / 2
        for (br0, br1) in bands:   # a panelled spandrel and the sill course over it
            q0, q1 = zv(br0), zv(br1)
            lo_, hi_ = (q0, q1) if zlo(q0) < zlo(q1) else (q1, q0)
            hh = abs(zlo(hi_) - zlo(lo_))
            cc = (mid(lo_) + mid(hi_)) / 2
            M.box(cc + fo * 0.02, ex, up, fo, L, hh, 0.04, BODY)
            if hh > 0.25 and L > 0.4:
                M.box(cc + fo * 0.045, ex, up, fo, L * 0.78, hh * 0.6, 0.03, TRIM)
                M.box(cc + fo * 0.05, ex, up, fo, L * 0.66, hh * 0.44, 0.03, BODY)
            M.box(mid(hi_) + up * 0.04 + fo * 0.05, ex, up, fo, L + 0.08, 0.08, 0.1, TRIM)
        # the bay's posts (its corner boards) at the face's ends that are its own corners
        for s_, at in ((0, s0), (1, s1)):
            if abs(at - s_) < 1e-6:
                M.box((Pf(s_, v_lo) + Pf(s_, v_hi)) / 2 + fo * 0.03, ex, up, fo, 0.12, abs(zlo(v_hi) - zlo(v_lo)), 0.06, TRIM)
        # the cap: an overhanging slab with its frieze and the brackets (modillions) under it
        if opts.get('cap', True):
            top = mid(v_hi)
            M.box(top + up * 0.12 + fo * 0.08, ex, up, fo, L + 0.24, 0.14, 0.2, TRIM)
            M.box(top - up * 0.08 + fo * 0.02, ex, up, fo, L + 0.04, 0.24, 0.06, BODY)
            nb = max(1, int(L / 0.32))
            for k in range(nb):
                q = Pf(s0 + (s1 - s0) * (k + 0.5) / nb, v_hi)
                tapered(M, q + up * 0.04, q - up * 0.16, ex, fo, 0.06, 0.17, 0.05, TRIM)
    # the closing walls where the piece's edge cuts the bay, and the cap's and the foot's covers
    for f, (ua, da), (ub, db), s0, s1 in segs:
        for (u_, d_), cut in (((ua, da), s0 > 1e-6), ((ub, db), s1 < 1 - 1e-6)):
            if cut and d_ > 1e-3:
                q = [P3(u_, 0, v_lo), P3(u_, d_, v_lo), P3(u_, d_, v_hi), P3(u_, 0, v_hi)]
                _quad(M, q, world(u_, v_lo) - world((ub0 + ub1) / 2, v_lo), BODY)
    poly = []
    for f, (ua, da), (ub, db), s0, s1 in segs:
        if not poly:
            poly.append((ua, da))
        poly.append((ub, db))
    if len(poly) >= 2:
        for vv, sgn in ((v_hi, 1), (v_lo, -1)):
            ring = [P3(u_, d_, vv) for (u_, d_) in poly] + [P3(poly[-1][0], 0, vv), P3(poly[0][0], 0, vv)]
            ring = [q + up * (0.19 * sgn if sgn > 0 else 0) for q in ring]
            for i in range(1, len(ring) - 1):
                _quad(M, [ring[0], ring[i], ring[i + 1]], up * sgn, TRIM if sgn > 0 else BODY)
    # the corbelled foot: the bay's plan drawn in towards its middle and back to the wall down to the corbel row, bulging (a
    # quarter round in section); two scroll brackets under the front corners
    rc = opts.get('corbel')
    if rc is not None:
        vc = vr(rc)
        K = 7
        uc = (ub0 + ub1) / 2
        levels = []
        for k in range(K + 1):
            t = k / K
            fd = math.sqrt(max(0.0, 1 - t * t))
            sc = 1 - 0.22 * t
            pl = [(uc + (u_ - uc) * sc, d_ * fd) for (u_, d_) in plan]
            vv = v_lo + (vc - v_lo) * t
            levels.append((pl, vv))
        for k in range(K):
            (pa, va_), (pb, vb_) = levels[k], levels[k + 1]
            for f in range(3):
                ca = _seg_clip(pa[f], pa[f + 1], umin, umax)
                cb = _seg_clip(pb[f], pb[f + 1], umin, umax)
                if not ca or not cb:
                    continue
                q = [P3(*ca[0], va_), P3(*ca[1], va_), P3(*cb[1], vb_), P3(*cb[0], vb_)]
                _quad(M, q, (q[0] + q[1]) / 2 - (world(uc, va_) + n * 0.0) - up * 0.3, BODY)
        # its cut faces at the piece's edges: a fan of its section
        for edge in (umin, umax):
            if ub0 < edge < ub1:
                sec = []
                for pl, vv in levels:
                    best = None
                    for f in range(3):
                        (ua, da), (ub, db) = pl[f], pl[f + 1]
                        if min(ua, ub) <= edge <= max(ua, ub) and abs(ub - ua) > 1e-9:
                            best = da + (db - da) * (edge - ua) / (ub - ua)
                    sec.append((best or 0.0, vv))
                pts = [P3(edge, dd, vv) for dd, vv in sec] + [P3(edge, 0, vc)]
                for i in range(len(pts) - 2):
                    _quad(M, [P3(edge, 0, v_lo), pts[i], pts[i + 1]], world(edge, v_lo) - world(uc, v_lo), BODY)
        hz = abs(zlo(v_lo) - zlo(vc))
        for uf in (uf0, uf1):
            if umin + 0.05 < uf < umax - 0.05:
                top = world(uf, v_lo)
                ex = (world(uf + 0.01, v_lo) - top).normalized()
                tapered(M, top, top - up * hz * 0.95, ex, n, 0.16, D + 0.04, 0.12, TRIM)
                sphere(M, top - up * hz * 0.95 + n * 0.12, 0.08, TRIM, n=n)
    return nwin


# ------------------------------------------------------------------ relief
def relief(M, kind, el, rect, world, n, B, H, vr, mx, lights, glow_mi, up=Vector((0, 0, 1))):
    u0, va, u1, vb = rect
    lo, hi = (va, vb) if world(0, va).z < world(0, vb).z else (vb, va)
    pa, pb = world(u0, lo), world(u1, lo)
    hgt = abs(world(u0, hi).z - pa.z)
    ex = (pb - pa).normalized()
    wd = (pb - pa).length
    cc = (world(u0, lo) + world(u1, hi)) / 2
    depth = el[5] if len(el) > 5 and isinstance(el[5], (int, float)) else 0.1
    depth = min(depth, BAY_MAX)
    opts = el[-1] if isinstance(el[-1], dict) else {}
    if wd < 1e-3 or hgt < 1e-3:
        return
    if kind == 'frame':
        fw_ = min(0.2, wd / 4)
        for dx, dy, sx_, sy_ in ((0, hgt / 2 - fw_ / 2, wd, fw_), (0, -hgt / 2 + fw_ / 2, wd, fw_), (wd / 2 - fw_ / 2, 0, fw_, hgt), (-wd / 2 + fw_ / 2, 0, fw_, hgt)):
            M.box(cc + ex * dx + up * dy + n * depth / 2, ex, up, n, sx_, sy_, depth, TRIM)
            M.box(cc + ex * dx + up * dy + n * (depth + 0.02), ex, up, n, sx_ * (0.6 if sx_ < wd else 1), sy_ * (0.6 if sy_ < hgt else 1), 0.04, TRIM)
    elif kind == 'column':   # (a round column as wide as the texture paints it, half standing out of the wall)
        r_ = min(wd / 2, 1.6)
        z0_, z1_ = pa.z, pa.z + hgt
        axis = Vector((cc.x, cc.y, 0)) + n * 0.02
        ring = lambda z, rr: [axis + Vector((0, 0, z)) + (ex * math.cos(t) + n * math.sin(t)) * rr for t in [math.pi * k / 16 * 2 for k in range(16)]]
        lo_r, hi_r = ring(z0_ + 0.25, r_), ring(z1_ - 0.25, r_)
        for k in range(16):
            _quad(M, [lo_r[k], lo_r[(k + 1) % 16], hi_r[(k + 1) % 16], hi_r[k]], (lo_r[k] + lo_r[(k + 1) % 16]) / 2 - axis - Vector((0, 0, z0_ + 0.25)), TRIM)
        for zc in (z0_ + 0.125, z1_ - 0.125):
            M.box(Vector((axis.x, axis.y, zc)) + n * 0.02, ex, up, n, 2 * r_ + 0.12, 0.25, 2 * r_ + 0.04, TRIM)
    elif kind in ('studs', 'rivets'):
        k_ = max(1, int(wd / 0.22))
        for i in range(k_):
            c_ = pa + ex * (wd * (i + 0.5) / k_) + up * (hgt / 2)
            if hgt > 0.6:   # (a vertical rail)
                for j in range(max(1, int(hgt / 0.22))):
                    sphere(M, pa + ex * (wd / 2) + up * (0.11 + 0.22 * j), 0.035, TRIM, n=n)
                break
            sphere(M, c_ + n * 0.07, 0.035, TRIM, n=n)
    elif kind == 'panels':
        cols, rows = el[5], el[6]
        dp = el[7]
        cu = mx(cols)
        rv = [vr(r) for r in rows]
        for a_, b_ in zip(cu[:-1], cu[1:]):
            for c_, d_ in zip(rv[:-1], rv[1:]):
                a2, b2 = max(a_, u0), min(b_, u1)
                if b2 - a2 < 1e-3:
                    continue
                q0, q1 = world(a2, c_), world(b2, d_)
                cen = (q0 + q1) / 2
                w_ = (world(b2, c_) - world(a2, c_)).length
                h_ = abs(q1.z - q0.z)
                if w_ > 0.08 and h_ > 0.08:
                    M.box(cen + n * dp / 2, ex, up, n, w_ - 0.05, h_ - 0.05, dp, WALL)
    elif kind == 'quoins':
        nb = int(el[6])
        for i in range(nb):
            ww = wd * (1.0 if i % 2 == 0 else 0.7)
            q = pa + up * (hgt * (i + 0.5) / nb) + ex * (ww / 2 if (u0 < 1e-9 or True) else 0)
            M.box(q + n * depth / 2, ex, up, n, ww - 0.03, hgt / nb - 0.04, depth, TRIM)
    elif kind == 'frieze':
        M.box(cc + n * depth / 2, ex, up, n, wd, hgt * 0.8, depth, TRIM)
        M.box(pa + ex * (wd / 2) + up * (hgt * 0.05) + n * (depth * 0.6), ex, up, n, wd, hgt * 0.1, depth * 1.2, TRIM)
        k_ = max(2, int(wd / 0.22))
        for i in range(k_):
            q = pa + ex * (wd * (i + 0.5) / k_) + up * (hgt * 0.5)
            M.box(q + n * (depth + 0.02), ex, up, n, wd / k_ * 0.5, hgt * 0.45, 0.04, TRIM)
    elif kind == 'glowband':
        taper = opts.get('taper')
        mi = glow_mi
        if taper:   # a flared collar: its face lit, its underside sloping back to the wall
            top_c, bot_c = pa + ex * (wd / 2) + up * hgt, pa + ex * (wd / 2)
            hw = ex * (wd / 2)
            f0 = [top_c - hw + n * depth, top_c + hw + n * depth, top_c + hw + n * depth - up * hgt * 0.45, top_c - hw + n * depth - up * hgt * 0.45]
            _quad(M, f0, n, mi)
            b0 = [f0[3], f0[2], bot_c + hw + n * depth * taper, bot_c - hw + n * depth * taper]
            _quad(M, b0, n - up, mi)
            _quad(M, [b0[3], b0[2], bot_c + hw, bot_c - hw], -up, STEEL)
            _quad(M, [top_c - hw, top_c + hw, f0[1], f0[0]], up, STEEL)
            for s in (-1, 1):
                e = ex * s * (wd / 2)
                _quad(M, [top_c + e, top_c + e + n * depth, top_c + e + n * depth - up * hgt * 0.45, bot_c + e + n * depth * taper, bot_c + e], ex * s, STEEL)
        else:
            M.box(cc + n * depth / 2, ex, up, n, wd, hgt, depth, STEEL)
            M.box(cc + n * (depth + 0.005), ex, up, n, wd - 0.06, hgt * 0.7, 0.01, mi)
            M.box(cc + up * (hgt / 2) + n * (depth / 2 + 0.03), ex, up, n, wd + 0.06, 0.05, depth + 0.06, STEEL)
    elif kind == 'lamp':
        hc = cc + n * 0.12
        M.box(hc, ex, up, n, max(0.25, wd * 0.6), max(0.12, hgt * 0.6), 0.22, STEEL)
        M.box(hc - up * max(0.07, hgt * 0.3) + n * 0.02, ex, up, n, max(0.2, wd * 0.5), 0.03, 0.16, glow_mi)
        M.box(cc + n * 0.03, ex, up, n, 0.06, 0.06, 0.06, STEEL)
        lights.append({'at': tuple(hc - up * max(0.12, hgt * 0.35) + n * 0.1), 'power': opts.get('power', 40), 'down': opts.get('down', False), 'mi': glow_mi, 'n': tuple(n)})
    elif kind == 'beacon':
        M.box(cc + n * 0.05, ex, up, n, max(0.08, wd), max(0.08, hgt), 0.1, STEEL)
        M.box(cc + n * 0.105, ex, up, n, max(0.06, wd * 0.7), max(0.06, hgt * 0.7), 0.02, glow_mi)
    elif kind in ('signbox', 'signband'):
        M.box(cc + n * depth / 2, ex, up, n, wd, hgt, depth, STEEL)
        f = [pa + n * (depth + 0.005), pb + n * (depth + 0.005), pb + up * hgt + n * (depth + 0.005), pa + up * hgt + n * (depth + 0.005)]
        sh = 0.06 * min(wd, hgt)
        f = [f[0] + ex * sh + up * sh, f[1] - ex * sh + up * sh, f[2] - ex * sh - up * sh, f[3] + ex * sh - up * sh]
        _quad_uv(M, f, n, SIGNM, [(0, 0), (1, 0), (1, 1), (0, 1)])
    elif kind == 'canopy':
        M.box(pa + ex * (wd / 2) + up * (hgt - 0.08) + n * depth / 2, ex, up, n, wd, 0.16, depth, TRIM)
        M.box(pa + ex * (wd / 2) + up * (hgt - 0.2) + n * (depth - 0.03), ex, up, n, wd, 0.12, 0.06, TRIM)
        for s in (0.06, 0.94):
            q = pa + ex * (wd * s) + up * (hgt - 0.16)
            tapered(M, q, q - up * 0.55, ex, n, 0.1, depth * 0.95, 0.06, TRIM)
    elif kind == 'awning':
        top = pa + up * hgt
        f = [top, top + ex * wd, pb + n * depth + up * (hgt * 0.15), pa + n * depth + up * (hgt * 0.15)]
        _quad(M, f, n + up, TRIM)
        _quad(M, [f[3], f[2], f[2] - up * 0.25, f[3] - up * 0.25], n, TRIM)
        for s in (0, 1):
            e = pa + ex * (wd * s)
            _quad(M, [e + up * hgt, e + n * depth + up * (hgt * 0.15), e + n * depth + up * (hgt * 0.15) - up * 0.25], ex * (1 if s else -1), TRIM)
        k_ = max(2, int(wd / 0.35))
        for i in range(k_):   # its stripes: alternate panels a shade darker (the original's striped canvas)
            if i % 2:
                s0_, s1_ = i / k_, (i + 1) / k_
                q = [f[0] + (f[1] - f[0]) * s0_, f[0] + (f[1] - f[0]) * s1_, f[3] + (f[2] - f[3]) * s1_, f[3] + (f[2] - f[3]) * s0_]
                _quad(M, [x + (n + up).normalized() * 0.01 for x in q], n + up, STEEL)
    elif kind == 'balcony':
        deck = pa + ex * (wd / 2) + n * depth / 2
        M.box(deck, ex, up, n, wd, 0.06, depth, STEEL)
        M.box(deck + up * hgt + n * (depth / 2 - 0.02), ex, up, n, wd, 0.04, 0.04, STEEL)
        M.box(deck + up * (hgt * 0.5) + n * (depth / 2 - 0.02), ex, up, n, wd, 0.025, 0.025, STEEL)
        for s in (-1, 1):
            M.box(deck + ex * s * (wd / 2 - 0.02) + up * (hgt / 2), ex, up, n, 0.04, hgt, depth, STEEL)
        k_ = max(2, int(wd / 0.12))
        for i in range(k_ + 1):
            M.box(pa + ex * (wd * i / k_) + up * (hgt / 2) + n * (depth - 0.02), ex, up, n, 0.015, hgt, 0.015, STEEL)
        for i in range(1, 6):
            M.box(deck + up * (-0.03) + ex * (wd * (i / 6 - 0.5)) + n * 0.0, ex, up, n, 0.03, 0.08, depth, STEEL)
        # its ladder down
        lx = pa + ex * (wd * 0.8)
        for s in (-0.18, 0.18):
            M.box(lx + ex * s + n * (depth - 0.1) - up * 1.3, ex, up, n, 0.03, 2.6, 0.03, STEEL)
        for j in range(9):
            M.box(lx + n * (depth - 0.1) - up * (0.15 + 0.28 * j), ex, up, n, 0.36, 0.025, 0.025, STEEL)
    elif kind == 'planter':
        M.box(cc + n * depth / 2, ex, up, n, wd, hgt, depth, TRIM)
        k_ = max(1, int(wd / 0.45))
        for i in range(k_):
            q = pa + ex * (wd * (i + 0.5) / k_) + up * (hgt + 0.18) + n * (depth / 2)
            sphere(M, q - up * 0.1, 0.26, PLANT, seg=8, ring=4, n=up)
    elif kind == 'strut':
        w_ = el[6]['w'] if len(el) > 6 and isinstance(el[6], dict) else 3
        rising = (el[6].get('rising', False) if len(el) > 6 and isinstance(el[6], dict) else False)
        if opts.get('_mirrored'):
            rising = not rising
        a3 = world(u0, hi if not rising else lo)
        b3 = world(u1, lo if not rising else hi)
        ax = (b3 - a3)
        L = ax.length
        axn = ax.normalized()
        wm = w_ / H * B.length
        side = axn.cross(n).normalized()
        M.box((a3 + b3) / 2 + n * depth / 2, axn, side, n, L, wm, depth, TRIM)
        for t in (0.0, 1.0):
            M.box(a3 + ax * t + n * (depth + 0.01), ex, up, n, wm * 1.4, wm * 1.4, 0.03, TRIM)
    else:   # box, pilaster
        M.box(cc + n * depth / 2, ex, up, n, wd, hgt, depth, TRIM)
        if kind == 'pilaster' and hgt > 1.0:   # its base and capital
            M.box(pa + ex * (wd / 2) + up * 0.12 + n * (depth / 2 + 0.02), ex, up, n, wd + 0.08, 0.24, depth + 0.04, TRIM)
            M.box(pa + ex * (wd / 2) + up * (hgt - 0.1) + n * (depth / 2 + 0.03), ex, up, n, wd + 0.1, 0.2, depth + 0.06, TRIM)


def cornice(M, pa, pb, hgt, depth, n, up=Vector((0, 0, 1))):
    """a moulded cornice: the top slab, a cove, a frieze board, a dentil course, tapered brackets"""
    L = (pb - pa).length
    ex = (pb - pa).normalized()
    mid = (pa + pb) / 2
    M.box(mid + up * (hgt * 0.88) + n * depth / 2, ex, up, n, L + 0.3, hgt * 0.24, depth, TRIM)
    M.box(mid + up * (hgt * 0.68) + n * depth * 0.35, ex, up, n, L + 0.18, hgt * 0.18, depth * 0.7, TRIM)
    M.box(mid + up * (hgt * 0.3) + n * 0.04, ex, up, n, L + 0.05, hgt * 0.5, 0.08, TRIM)
    nd = max(2, int(L / 0.16))
    for k in range(nd):   # dentils
        q = pa + ex * (L * (k + 0.5) / nd) + up * (hgt * 0.56)
        M.box(q + n * 0.1, ex, up, n, 0.07, hgt * 0.08, 0.12, TRIM)
    nb = max(2, int(L / 0.8))
    for k in range(nb + 1):
        q = pa + ex * (L * k / nb)
        tapered(M, q + up * (hgt * 0.76), q + up * (hgt * 0.18), ex, n, 0.12, depth * 0.85, 0.06, TRIM)


# ------------------------------------------------------------------ the face
BAY_PITCH = 4.6   # m: one canted bay to a flat (Marina / Richmond flats: a bay 3.4 m across at its back on a 4.6 m pitch)


HOUSE_STOREYS = 3   # (the texture: three storeys of bays over the garage storey, a cornice -- 24bf, 68a1, 6eec, c360 alike)


HOUSE_LIGHTS = [(48, 64), (73, 89), (97, 113)]   # (the texture's own three storeys of bay lights, rows from the foot: identify/c360 etc.)


def bay_house_face(Hm, Wm, ntex=None, vtiles=None):
    """(phase 1g) the canted-bay flats (oneframe_specs BAY_HOUSE) as the texture draws them, whatever the piece's height: the garage
    storey at the face's foot (its door between pilasters, a header over it), the bay on its bulging corbel through the texture's
    three storeys (2.6-3.5 m each), a panelled spandrel and a sill course between them, the bay's cap under a bracketed cornice.
    A piece taller than the house (about 16 m) keeps the house at its foot and is a plain wall above the cornice to a coping -- the
    building behind, never extra storeys; a piece too short for three storeys at 2.6 m has two. A face too narrow for a bay
    (< 3.2 m: a side return) gets a window in each storey instead.
    ntex: the texture's tiles across the face (the game's own u): one bay to a tile, as the texture lays them; a tile wider than
    6.5 m (the game stretching it) is laid at the 4.6 m pitch instead. Returns the element list (rows of 128 over the face) and
    (bays across, None) or (None, None) for the game's own tiling."""
    q = 128.0 / Hm
    r = lambda m: m * q
    g, hb, cb = 3.0, 0.55, 0.85
    foot = g + hb + cb
    corn = 1.1
    n = HOUSE_STOREYS
    S = (Hm - corn - foot) / n
    if vtiles and vtiles >= 1.8 and (Hm - corn - foot) / n > 3.5:
        # (phase 1h: a piece the game lays the tile on two or more times up its height (c360's B133: three tiles over 22.9 m) draws
        # its bay lights on every floor to the top -- the owner's "rows of lit windows on every floor and a cornice at the top". It
        # is a taller building of the same type: storeys of the texture's height all the way up, its one cornice at the top, never
        # a plain block over a three-storey house and never a cornice per tile)
        n = max(HOUSE_STOREYS, int(round((Hm - corn - foot) / 3.1)))
        S = (Hm - corn - foot) / n
    elif S < 2.6:
        n = 2
        S = max(2.2, (Hm - corn - foot) / n)
    S = min(3.5, S)
    body = foot + n * S
    storeys, bands = [], []
    for k in range(n):
        b0 = foot + k * S
        w0 = b0 + min(0.6, S * 0.2)
        w1 = min(b0 + S - 0.4, w0 + 2.2)
        storeys.append((r(w0), r(w1)) + HOUSE_LIGHTS[k % len(HOUSE_LIGHTS) if n > len(HOUSE_LIGHTS) else min(len(HOUSE_LIGHTS) - 1, k * len(HOUSE_LIGHTS) // n)])
        if k < n - 1:
            bands.append((r(w1 + 0.08), r(b0 + S + min(0.6, S * 0.2) - 0.08)))
    els = [('garage', 4.5, 27.5, r(0.12), r(g - 0.1)), ('pilaster', 2, 4.5, 0, r(g + 0.05), 0.12), ('band', r(g), r(g + hb), 0.16)]
    nb = None
    if Wm >= 3.2:
        els.append(('bay', 4, 9, 23, 28, r(foot), r(body), 0.8, storeys, bands, {'corbel': r(g + hb)}))
        if ntex is None or Wm / max(1, round(ntex)) > 6.5 or Wm / max(1, round(ntex)) < 3.4:
            nb = max(1, int(round(Wm / BAY_PITCH)))
        else:
            nb = max(1, int(round(ntex)))
    else:
        els += [('win', 8, 24, a, b, {'surround': 0.08, 'hood': 0.1, 'lit_rows': (la, lb)}) for (a, b, la, lb) in storeys]
    els.append(('cornice', r(body), min(128.0, r(body + corn)), 0.55))
    if Hm - (body + corn) > 0.6:   # (the plain wall above the house to the piece's top: a coping on it)
        els.append(('band', r(Hm - 0.35), 128.0, 0.12))
    return els, nb


def _sweep(M, path, prof, mi, out_sign=1.0, up=Vector((0, 0, 1))):
    """a surface swept along a path: path [(base point, outward unit dir)], prof [(z, d)]: each point base + up z + dir d. Faces
    oriented outward (out_sign 1: along dir and up the profile's normal; -1 the other way)"""
    for i in range(len(path) - 1):
        (c0, d0), (c1, d1) = path[i], path[i + 1]
        for j in range(len(prof) - 1):
            (z0, e0), (z1, e1) = prof[j], prof[j + 1]
            q = [c0 + up * z0 + d0 * e0, c1 + up * z0 + d1 * e0, c1 + up * z1 + d1 * e1, c0 + up * z1 + d0 * e1]
            dz, de = z1 - z0, e1 - e0   # (the profile's normal in (dir, up): (dz, -de))
            hint = ((d0 + d1) / 2) * dz - up * de
            if hint.length < 1e-6:
                hint = (d0 + d1) / 2
            _quad(M, q, hint * out_sign, mi)


def collar_path(pa, pb, ex, n, depth, ends, steps=8):
    """the path a collar runs along a face: straight from pa to pb; at a free end (ends[i] True: no other face of the piece meets
    it there) a quarter round back to the wall about the end, so the band turns the corner as a ring round a tower; where another
    face meets it (ends[i] a number: tan of half the angle between the two faces) carried past the edge to the mitre, so the two
    faces' collars meet; where the band stops short of the face's end (ends[i] None) it ends flat"""
    path = []
    e0, e1 = ends
    if e0 is True:
        for k in range(steps, 0, -1):
            t = math.pi / 2 * k / steps
            path.append((pa, (n * math.cos(t) - ex * math.sin(t)).normalized()))
    elif e0:
        pa = pa - ex * (depth * e0)
    path.append((pa, n.copy()))
    if e1 is not True and e1:
        pb = pb + ex * (depth * e1)
    path.append((pb, n.copy()))
    if e1 is True:
        for k in range(1, steps + 1):
            t = math.pi / 2 * k / steps
            path.append((pb, (n * math.cos(t) + ex * math.sin(t)).normalized()))
    return path


def collar(M, rect, world, n, el, glow_mi, umin, umax, up=Vector((0, 0, 1)), free=(False, False), glass_mi=None):
    """a 2049 tower's lit collar on a face (phase 1e): a ring with thickness -- steel lips over and under, a glass skin in the
    texture's hue at its front, the lit band set back behind the glass (its depth reads through it), steel fins between -- run along
    the face and round its free ends back to the wall (collar_path). With opts taper: the flared bowl, a revolved profile -- its
    steel underside sweeping out from the wall in a curve to its full depth at the top, round the ends as well, its rim a lit glass
    band under a steel cap"""
    u0, va, u1, vb = rect
    lo, hi = (va, vb) if world(u0, va).z < world(u0, vb).z else (vb, va)
    depth = max(0.7, min(float(el[5]) if len(el) > 5 else 0.3, 1.2) * 3.0)   # (thick enough to read as a ring from the street)
    opts = el[-1] if isinstance(el[-1], dict) else {}
    pa, pb = world(u0, lo), world(u1, lo)
    ex = (pb - pa).normalized()
    # (an end where the band stops short of the face's end -- the texture's dark strip between two rings -- turns back to the wall
    # as a free end does: each band a wrapped ring, never a flat-ended plate)
    ends = tuple(free[i] if abs((u0, u1)[i] - (umin, umax)[i]) < 1e-3 else True for i in (0, 1))
    h = abs(world(u0, hi).z - world(u0, lo).z)
    gmi = glass_mi if glass_mi is not None else glow_mi
    if opts.get('taper'):
        depth = min(2.6, depth * 2.0)   # (the bowl flares well past the rings)
        path = collar_path(pa, pb, ex, n, depth, ends, 10)
        K = 8
        zr = h * 0.72   # (the underside curves out to here; above it the lit rim)
        prof = [(zr * k / K, depth * (0.12 + 0.88 * math.sin(math.pi / 2 * k / K) ** 1.6)) for k in range(K + 1)]
        _sweep(M, path, [(0.0, 0.0)] + prof, STEEL, 1.0, up)
        _sweep(M, path, [(zr, depth), (h - 0.1, depth)], gmi, 1.0, up)
        _sweep(M, path, [(zr + 0.06, depth - 0.3), (h - 0.16, depth - 0.3)], glow_mi, 1.0, up)
        _sweep(M, path, [(h - 0.1, depth + 0.05), (h, depth + 0.05)], STEEL, 1.0, up)
        _sweep(M, path, [(h, depth + 0.05), (h, 0.0)], STEEL, 1.0, up)
        _sweep(M, path, [(zr, depth), (zr, depth - 0.32)], STEEL, -1.0, up)
        return
    path = collar_path(pa, pb, ex, n, depth, ends, 8)
    lip = min(0.16, h * 0.18)
    z0, z1 = lip, h - lip
    _sweep(M, path, [(z0, depth), (z1, depth)], gmi, 1.0, up)                 # the glass skin
    _sweep(M, path, [(z0 + 0.04, depth * 0.45), (z1 - 0.04, depth * 0.45)], glow_mi, 1.0, up)   # the lit band behind it
    for zz, sg in ((0.0, -1.0), (h, 1.0)):   # the steel lips: plate, rim, plate
        za, zb = (zz, zz + lip) if sg < 0 else (zz - lip, zz)
        _sweep(M, path, [(zb if sg < 0 else za, 0.0), (zb if sg < 0 else za, depth + 0.04)], STEEL, 1.0 if sg < 0 else -1.0, up)
        _sweep(M, path, [(za, depth + 0.04), (zb, depth + 0.04)], STEEL, 1.0, up)
        _sweep(M, path, [(za if sg < 0 else zb, depth + 0.04), (za if sg < 0 else zb, 0.0)], STEEL, 1.0 if sg < 0 else -1.0, up)
    L = (pb - pa).length
    nf = max(1, int(L / 1.8))
    for k in range(1, nf):   # (steel fins between the lit band and the glass)
        c = pa + ex * (L * k / nf)
        M.box(c + up * (h / 2) + n * (depth * 0.72), ex, up, n, 0.05, z1 - z0, depth * 0.55, STEEL)


def member(M, a, b, w, n, mi):
    """a steel member (a square tube w across) from a to b, its flat faces to n"""
    ax = b - a
    L = ax.length
    if L < 1e-4:
        return
    axn = ax / L
    side = axn.cross(n)
    if side.length < 1e-6:
        side = axn.orthogonal()
    side.normalize()
    M.box((a + b) / 2, axn, side, side.cross(axn).normalized(), L + w * 0.5, w, w, mi)


def truss_face(M, pts, n, lamp_mi, steel_mi, plate_mi):
    """a steel truss panel on a face of the gantry (eb43 as identified: chords, verticals and the V of the diagonals, as its texture
    draws them): top and bottom chords along the face's top and foot, a vertical at each end and every ~1.1 m, a diagonal in each
    bay alternating (a Warren with verticals), gusset plates at the nodes, the face open between; the lamp cluster the texture
    paints at its centre on the faces wide enough for it"""
    zc = sum(p.z for p in pts) / len(pts)
    low = [p for p in pts if p.z <= zc] or pts
    high = [p for p in pts if p.z > zc] or pts
    e = Vector((n.y, -n.x, 0))
    e = e.normalized() if e.length > 1e-6 else Vector((1, 0, 0))
    bl, br = min(low, key=lambda p: p.dot(e)), max(low, key=lambda p: p.dot(e))
    tl, tr = min(high, key=lambda p: p.dot(e)), max(high, key=lambda p: p.dot(e))
    off = n * 0.08
    bl, br, tl, tr = bl + off, br + off, tl + off, tr + off
    h = ((tl + tr) / 2 - (bl + br) / 2).length
    wc, wv, wd_ = 0.16, 0.09, 0.08
    inset = wc / 2
    up_l, up_r = (tl - bl).normalized(), (tr - br).normalized()
    b0, b1 = bl + up_l * inset, br + up_r * inset
    t0, t1 = tl - up_l * inset, tr - up_r * inset
    member(M, b0, b1, wc, n, steel_mi)
    member(M, t0, t1, wc, n, steel_mi)
    L = max((b1 - b0).length, (t1 - t0).length)
    k = max(1, int(round(L / max(1.1, h * 0.8))))
    nodes_b = [b0.lerp(b1, i / k) for i in range(k + 1)]
    nodes_t = [t0.lerp(t1, i / k) for i in range(k + 1)]
    for i in range(k + 1):
        member(M, nodes_b[i], nodes_t[i], wv if 0 < i < k else wc * 0.85, n, steel_mi)
    for i in range(k):
        a, b = (nodes_b[i], nodes_t[i + 1]) if i % 2 == 0 else (nodes_t[i], nodes_b[i + 1])
        member(M, a, b, wd_, n, steel_mi)
    ex = (b1 - b0).normalized()
    for q in nodes_b + nodes_t:   # (gusset plates)
        M.box(q + n * (wc / 2 + 0.01), ex, n.cross(ex).normalized(), n, 0.32, 0.32, 0.015, plate_mi)
    if L > 1.8 and h > 1.5:   # (the lamp cluster: a plate with four round lamps)
        c = (nodes_b[k // 2] + nodes_t[k // 2]) / 2 + (nodes_b[min(k, k // 2 + 1)] - nodes_b[k // 2]) * (0.5 if k % 2 else 0.0)
        vy = n.cross(ex).normalized()
        if vy.z < 0:
            vy = -vy
        M.box(c + n * 0.05, ex, vy, n, 0.7, 0.42, 0.06, steel_mi)
        for dx in (-0.24, -0.08, 0.08, 0.24):
            sphere(M, c + ex * dx + n * 0.1, 0.06, lamp_mi, n=n)


# (phase 1g) a banner, sign or mural piece standing on a building's street storey (oneframe.py signs_on_buildings): SIGN_BANDS[the
# building piece's name] = the banners' corners (world); the building's face behind keeps its street storey for the sign -- no bay,
# corbel, opening or relief of its own reaches below the sign's top there -- and BANNER_FLUSH[the banner piece's name] = (a point of
# the face's plane, its outward normal): the banner laid on the face, flush, its print outward only, no pipe frame
SIGN_BANDS = {}
BANNER_FLUSH = {}
BANNER_BLADE = {}    # (phase 1h) a blade sign standing out from a wall by its edge: {'edge': [points on the wall], 'wall_n': the wall's normal}
BANNER_PANEL = {}    # (phase 1h) a banner that is a panel of its host's wall: {'ground': z or None, 'twin': a copy facing the other way}
BANNER_GROUND = {}   # (phase 1g) a free-standing banner's ground z under it: its frame's posts stand on it
SIGN_CLEAR = 0.9   # metres between a sign band's top and the foot of a bay over it (its corbels hang ~0.6 m under the bay)


def _face_bands(bands, O, T, B, n, hull):
    """the banners in front of this face: (u0, u1, z of the banner's top) in the face's uv"""
    out = []
    tt, tb, bb = T.dot(T), T.dot(B), B.dot(B)
    det = tt * bb - tb * tb
    if abs(det) < 1e-12:
        return out
    nn = n.normalized()
    hu0, hu1 = min(p[0] for p in hull), max(p[0] for p in hull)
    for vs in bands:
        c = sum(vs, Vector()) / len(vs)
        if abs((c - O).dot(nn)) > 1.6:
            continue
        uv = []
        for p in vs:
            q = p - O
            a, b = q.dot(T), q.dot(B)
            uv.append(((a * bb - b * tb) / det, (b * tt - a * tb) / det))
        u0, u1 = min(u for u, _ in uv), max(u for u, _ in uv)
        if u1 < hu0 + 0.05 or u0 > hu1 - 0.05:
            continue
        out.append((max(u0, hu0), min(u1, hu1), max(p.z for p in vs)))
    return out


def _square_hull(hull, O, T, B):
    """(phase 1g) a face the original draws as a triangle (hull of three corners after merging): a right triangle with an upright
    leg and a level leg is the corner of a building -- its texture's features and its wall on the largest upright rectangle in it
    (half of each leg, from the right angle); any other triangle -- the wedges under a facade on a slope, the slivers at roof level
    -- is not a wall of its own (None). Faces of four or more corners as they are."""
    pts = [(u, v) for (u, v) in hull]
    # (corners closer than 5 cm in the world are one)
    q = []
    for p in pts:
        wp = O + T * p[0] + B * p[1]
        if all((wp - (O + T * r[0] + B * r[1])).length > 0.05 for r in q):
            q.append(p)
    if len(q) >= 4:
        return hull
    if len(q) < 3:
        return None
    w = lambda p: O + T * p[0] + B * p[1]
    for i in range(3):
        a, b, c = q[i], q[(i + 1) % 3], q[(i + 2) % 3]
        e1, e2 = w(b) - w(a), w(c) - w(a)
        if e1.length < 1.0 or e2.length < 1.0:
            continue
        up1, up2 = abs(e1.normalized().z), abs(e2.normalized().z)
        if (up1 > 0.98 and up2 < 0.02) or (up2 > 0.98 and up1 < 0.02):
            if min(e1.length, e2.length) < 3.0:
                return None
            m1 = (a[0] + (b[0] - a[0]) * 0.5, a[1] + (b[1] - a[1]) * 0.5)
            m2 = (a[0] + (c[0] - a[0]) * 0.5, a[1] + (c[1] - a[1]) * 0.5)
            m3 = (m1[0] + m2[0] - a[0], m1[1] + m2[1] - a[1])
            return convex_hull([a, m1, m3, m2])
    return None


def _hull_z(hull, world, u_, top):
    """the face's foot (top False) or top z at u_, or None"""
    zs_ = []
    for i_ in range(len(hull)):
        (ua, va), (ub, vb) = hull[i_], hull[(i_ + 1) % len(hull)]
        if (ua - u_) * (ub - u_) <= 0 and abs(ub - ua) > 1e-9:
            t_ = (u_ - ua) / (ub - ua)
            zs_.append(world(u_, va + (vb - va) * t_).z)
    return (max(zs_) if top else min(zs_)) if zs_ else None


def _bay_on_foot(el, rect, vr, hull, world, room_ray, B, O, T):
    """(phase 1g) a bay whose foot the face cuts: its rows from the face's foot up, when its top is on the face, the sides are on it,
    and something stands under the foot (the building the original stacks this face on); else None"""
    if room_ray is None or abs(B.z) < 1e-6:
        return None
    u0, u1 = rect[0] + 0.02, rect[2] - 0.02
    if not (inside(hull, (u0, rect[3])) and inside(hull, (u1, rect[3]))) and not (inside(hull, (u0, rect[1])) and inside(hull, (u1, rect[1]))):
        return None
    feet = [_hull_z(hull, world, u0 + (u1 - u0) * k / 4, False) for k in range(5)]
    tops = [_hull_z(hull, world, u0 + (u1 - u0) * k / 4, True) for k in range(5)]
    if any(z is None for z in feet + tops):
        return None
    zf, zt = max(feet), min(tops)
    r0, r1 = el[5], el[6]
    z0, z1 = world(u0, vr(r0)).z, world(u0, vr(r1)).z
    if abs(z1 - z0) < 1e-6:
        return None
    zlo, zhi = min(z0, z1), max(z0, z1)
    zlo2, zhi2 = max(zlo, zf + 0.05), min(zhi, zt - 0.05)
    if zhi2 - zlo2 < 2.0:
        return None
    um = (u0 + u1) / 2
    pts = [world(u_, (zf - O.z - T.z * u_) / B.z) for u_ in (u0, um, u1)]
    if room_ray([p + Vector((0, 0, 0.05)) for p in pts], Vector((0, 0, -1)), 1.5) >= 1.5:
        return None
    rz = lambda z: r0 + (z - z0) * (r1 - r0) / (z1 - z0)
    ra, rb = sorted((rz(zlo2), rz(zhi2)))
    return el[:5] + (ra, rb) + tuple(el[7:])


def build(name, ob, key, tex, eye, mats, seed=0, street=None, outward=None, room_ray=None, roles=None, lit_tex=None):
    """the new face(s) for the piece ob from its spec: (mesh, windows, lights) or None. roles: per face (face_groups2 order) its role
    in its building (tools/rebuild/structures.py): the texture's features on street faces only"""
    st = STRUCT.get(key)
    if st is None:
        return None
    H, W = tex.shape[0], tex.shape[1]
    if st.get('house') == 'bay' or st.get('skip_prisms'):
        # (the original's own bay prisms -- narrow canted faces stood in front of a front that carries the bays in its texture: the
        # front's bays are built from its texture at the bay's real depth; the prisms, a second bay in front of the first, are not)
        ws = []
        for g in face_groups2(ob):
            if abs(g['n'].z) <= 0.7 and len(g['uv']) >= 3:
                us_ = [p[0] for p in g['uv']]
                ws.append((max(us_) - min(us_)) * g['T'].length)
        if ws and max(ws) < 2.6:
            return None
    els = ribbon_elements(tex) if st.get('ribbons') else (ashlar_elements(tex) if st.get('ashlar') else st['elements'])
    glow_of = {i: GLOW0 + k for k, i in enumerate(glow_elements(els))}
    rnd = random.Random(seed)
    rooms = True
    lights = []

    def lit_of(x0, x1, r0, r1):
        # (phase 1g: a window is lit where the texture's own texels are lit -- its panes' bright quarter -- and only there, no dice;
        # its brightness the texels', in the texture's own light colour (struct_materials))
        if lit_tex is not None:   # (phase 1h lane 7: the pack's art at its own size, the rectangle scaled onto it)
            sx_, sy_ = lit_tex.shape[1] / W, lit_tex.shape[0] / H
            lum_ = region(lit_tex, x0 * sx_, x1 * sx_, r0 * sy_, r1 * sy_) @ LUM
        else:
            lum_ = region(tex, x0, x1, r0, r1) @ LUM
        if lum_.size == 0:
            return None
        hi_ = float(np.percentile(lum_, 90))
        if hi_ < 0.30:
            return None
        return LIT0 + (0 if hi_ > 0.55 else (1 if hi_ > 0.45 else 2))

    M = Mesh()
    nwin = 0
    spans = []
    up = Vector((0, 0, 1))
    # (phase 1e, faces by their role in their building (tools/rebuild/structures.py): the texture's features -- openings, bays,
    # mouldings, cornices -- on street faces only; a side, back or party wall is the plain wall in the texture's colour and weathering.
    # A 2049 structure's side keeps its collars and ledges, which wrap its corners, and nothing else)
    _gall = face_groups2(ob)
    _gs = [g for g in _gall if abs(g['n'].z) <= 0.7 and len(convex_hull(g['uv'])) >= 3]
    _ends = []   # (each wall face's vertical edges at its foot: a collar's end is free where no other face of the piece meets it)
    for g_ in _gs:
        h_ = convex_hull(g_['uv'])
        _ends.append([g_['O'] + g_['T'] * u_ + g_['B'] * v_ for u_, v_ in h_])
    for fi_, g in enumerate(_gall):
        gi = g['old'][0]
        role = roles[fi_] if roles and fi_ < len(roles) else 'street'
        if role == 'duplicate':   # (the original's doubled face: built on the piece that drew it first, structures.py)
            continue
        plain = role in ('side', 'back', 'party')
        side2049 = plain and st.get('tower2049') and role == 'side'
        v_start = len(M.v)
        O, T, B, n = g['O'], g['T'], g['B'], g['n']
        hull = convex_hull(g['uv'])
        if len(hull) < 3:
            continue
        if abs(n.z) <= 0.7 and not st.get('truss'):
            hull = _square_hull(hull, O, T, B)
            if hull is None:   # (a wedge: no wall of its own)
                continue
        if abs(n.z) > 0.7:   # (a roof or a ledge's top: the original's surface, flat)
            continue
        world = lambda u, v, O=O, T=T, B=B: O + T * u + B * v
        cw = world(sum(p[0] for p in hull) / len(hull), sum(p[1] for p in hull) / len(hull))
        if outward and gi < len(outward) and outward[gi] is not None:
            n = Vector(outward[gi])
        else:
            if n.dot(eye - cw) < 0:
                n = -n
            n = F.street_side(street, gi, n)
        flat = F.both_sides(street, gi)
        spans.append((v_start, n.copy(), cw.copy(), flat))
        if plain and not side2049 and not st.get('truss'):   # (a side, back or party wall: the wall alone)
            umin_, umax_ = min(p[0] for p in hull), max(p[0] for p in hull)
            vmin_, vmax_ = min(p[1] for p in hull), max(p[1] for p in hull)
            _wall_cells(M, hull, world, n, [], umin_, umax_, vmin_, vmax_)
            continue
        if st.get('truss'):
            truss_face(M, [world(u_, v_) for u_, v_ in hull], n, LIT0, TRIM, STEEL)
            continue
        umin, umax = min(p[0] for p in hull), max(p[0] for p in hull)
        vmin, vmax = min(p[1] for p in hull), max(p[1] for p in hull)
        openings, bays, boxes, strips = [], [], [], []
        zfoot = min(world(p[0], p[1]).z for p in hull)
        ztop = max(world(p[0], p[1]).z for p in hull)
        els_f = els
        # (the tiles the face shows: every tile it covers more than a sliver of -- a sliver of the next tile past the face's edge,
        # a texel's snapping, is not a tile of its own: its elements would stand off the face)
        tiles = [tile_rows(j, B.z, H) for j in range(math.floor(vmin + 0.04), math.ceil(vmax - 0.04))]
        periods = lambda: [(i, (lambda x, i=i: 2 * i + x / W)) for i in range(math.floor(umin / 2) - 1, math.ceil(umax / 2) + 1)]
        if st.get('house') == 'bay' and ztop - zfoot >= 7.0 and abs(B.z) > 1e-6:
            Wm = (umax - umin) * T.length
            # (phase 1g: the house stands on the face's foot where the street is highest -- on a hill the piece's foot slopes, and a
            # house laid from its lowest corner hung its bays over the sloping foot (dropped) and its cornice at the top; below the
            # house's own garage storey at the low end, the garages run down to the street (clipped by the foot) over a plinth.
            # Its height is to the lowest point of the face's top)
            def prof(u_, top):
                zs_ = []
                for i_ in range(len(hull)):
                    (ua, va), (ub, vb) = hull[i_], hull[(i_ + 1) % len(hull)]
                    if (ua - u_) * (ub - u_) <= 0 and abs(ub - ua) > 1e-9:
                        t_ = (u_ - ua) / (ub - ua)
                        zs_.append(world(u_, va + (vb - va) * t_).z)
                return (max(zs_) if top else min(zs_)) if zs_ else None
            us_ = [umin + (umax - umin) * (0.06 + 0.88 * k_ / 8) for k_ in range(9)]
            feet = [z_ for z_ in (prof(u_, False) for u_ in us_) if z_ is not None]
            tops = [z_ for z_ in (prof(u_, True) for u_ in us_) if z_ is not None]
            zhi = max(feet) if feet else zfoot
            ztp = min(tops) if tops else ztop
            if ztp - zhi < 7.0:   # (a foot so steep the house would not fit: from the lowest corner, as before)
                zhi, ztp = zfoot, ztop
            els_f, pitch = bay_house_face(ztp - zhi, Wm, ntex=(umax - umin) / 2.0, vtiles=vmax - vmin)   # (the texture is half a bay, mirrored: a bay to two tiles)
            if st.get('flat_bays'):   # (phase 1h lane 8: the bays flat, as GL draws B133: SP.flat_bays)
                els_f = SP.flat_bays(els_f, lit_storeys=st.get('lit_storeys'))
            vat = lambda z_: (z_ - O.z - T.z * (umin + umax) / 2) / B.z
            vfoot, vtop = vat(zhi), vat(ztp)
            if zhi - zfoot > 0.3:   # (the garages down to the street at the low end, at most 1.6 m more)
                rr_ = 128.0 * -min(1.6, zhi - zfoot) / (ztp - zhi)
                els_f = [(e[:3] + (rr_,) + e[4:]) if e[0] == 'garage' else e for e in els_f]
            tiles = [((lambda r, a=vfoot, b=vtop: a + (b - a) * r / 128.0), True)]
            if pitch:
                nb = pitch
                kk = 2 * nb / (umax - umin)
                periods = lambda nb=nb, kk=kk: [(i, (lambda x, i=i: umin + (2 * i + x / W) / kk)) for i in range(-1, nb + 1)]
        # (phase 1h lane 5: a bay house of its own element list (8b83) on a face that is not a whole number of the texture's mirrored
        # periods -- B100, 8b83_003: 3.03 tiles across 12.2 m -- had the bays the face's edges cut (half a bay at each end, as the
        # game's wrap draws them) dropped, which left most of the front a blank wall; the face takes the whole bays that fit at the
        # texture's pitch instead, evenly across it, as bay_house_face does for the canted-bay flats)
        if st.get('house') != 'bay' and any(e[0] == 'bay' for e in els_f) and not st.get('tower2049'):
            nper = (umax - umin) / 2.0
            nb_ = max(1, int(math.floor(nper + 0.5)))
            if abs(nper - nb_) > 0.15:
                kk_ = 2 * nb_ / (umax - umin)
                periods = lambda nb=nb_, kk=kk_: [(i, (lambda x, i=i: umin + (2 * i + x / W) / kk)) for i in range(-1, nb + 1)]
        # (phase 1g: an SF building is its texture's house once, at the foot -- a piece taller than the house is laid with the tile
        # again over itself, and those upper tiles were built as more storeys with a cornice at each tile's top (b171's doubled
        # cornice mid-facade): only the tile at the face's foot carries features; above it the plain wall)
        if len(tiles) > 1 and not (st.get('tower2049') or st.get('ribbons') or st.get('ashlar') or st.get('truss')):
            foot_z = lambda t_: min(world(umin, t_[0](0)).z, world(umin, t_[0](st_H)).z)
            st_H = H
            vr0, up0 = min(tiles, key=foot_z)
            # (the house stands upright at the foot, whichever way up the game lays that tile)
            tiles = [(vr0, True) if up0 else ((lambda r, vr0=vr0, H_=st_H: vr0(H_ - r)), True)]
            # (phase 1h: a foot tile that reaches below the face's foot -- the face is a tile and a sliver tall, and the sliver's tile
            # is the lowest (8b83's B101 and B104 laid their house 16 m under the street, every bay dropped) -- is the house moved up to
            # stand on the face's foot, at the texture's own storey height: one tile to |B.z| metres. On a sloping foot it stands on
            # the foot's highest point, as the game's upright tile does there; down the slope the wall runs on below it)
            feet_ = [z_ for z_ in (_hull_z(hull, world, umin + (umax - umin) * (0.03 + 0.94 * k_ / 8), False) for k_ in range(9)) if z_ is not None]
            zfoot_hi = max(feet_) if feet_ else zfoot
            if foot_z(tiles[0]) < zfoot_hi - 0.3:
                um_ = (umin + umax) / 2
                v_foot = (zfoot_hi - O.z - T.z * um_) / B.z
                sgn = 1.0 if B.z > 0 else -1.0
                tiles = [((lambda r, a=v_foot, s_=sgn, H_=st_H: a + s_ * r / H_), True)]
        if os.environ.get('RB_DEBUG') and name in os.environ['RB_DEBUG'].split(','):
            print('RBDBG', name, fi_, role, 'n', tuple(round(c, 2) for c in n), 'z', round(zfoot, 2), round(ztop, 2), 'u', round(umin, 3), round(umax, 3),
                  'v', round(vmin, 3), round(vmax, 3), 'Wm', round((umax - umin) * T.length, 2), 'Bz', round(B.z, 3),
                  'tiles', [(round(world(umin, vr_(0)).z, 2), round(world(umin, vr_(H)).z, 2), up_) for vr_, up_ in tiles])
        for vr, upright in tiles:
            for el in els_f:
                if el[0] in ('cornice', 'band'):
                    a_, b_ = sorted((vr(el[1]), vr(el[2])))
                    strips.append((el[0], a_, b_, min(el[3], STRIP_MAX)))
            for i, ux in periods():
                for ei, el in enumerate(els_f):
                    kind = el[0]
                    if kind in ('cornice', 'band') or (not upright and kind in GROUND_BOUND):
                        continue
                    x0, x1 = el[1], (el[4] if kind == 'bay' else el[2])
                    copies = [(x0, x1, False)] + ([(2 * W - x1, 2 * W - x0, True)] if x1 <= W else [])
                    for a0, a1, mir in copies:
                        mxx = (lambda xs, mir=mir: sorted(2 * W - x for x in xs)) if mir else (lambda xs: list(xs))
                        if kind == 'bay':
                            xs = mxx([el[1], el[2], el[3], el[4]])
                            r0, r1 = el[5], el[6]
                            rect = (ux(xs[0]), min(vr(r0), vr(r1)), ux(xs[3]), max(vr(r0), vr(r1)))
                            # (phase 1g: a bay stands on its own wall -- one the face's corner or its sloping foot would leave
                            # hanging over sky is not built; the wall there is plain)
                            m_ = 0.02
                            h_ = 0.08 * (rect[3] - rect[1])
                            zlo_v, zhi_v = (rect[1], rect[3]) if world(rect[0], rect[1]).z < world(rect[0], rect[3]).z else (rect[3], rect[1])
                            dv_ = -h_ if zlo_v == rect[1] else h_   # (wall under its foot; its cap may meet the face's top)
                            zhi_v = zhi_v + (0.01 if zlo_v == rect[3] else -0.01) * (rect[3] - rect[1])
                            if not all(inside(hull, p_) for p_ in ((rect[0] + m_, zlo_v + dv_), (rect[2] - m_, zlo_v + dv_),
                                                                   (rect[2] - m_, zhi_v), (rect[0] + m_, zhi_v))):
                                # (a face that is only the upper part of a house -- the original stacks it on the building under
                                # it: the bay starts at the face's foot where that building holds it up; over sky, none)
                                el2 = _bay_on_foot(el, rect, vr, hull, world, room_ray, B, O, T)
                                if os.environ.get('RB_DEBUG') and name in os.environ['RB_DEBUG'].split(','):
                                    print('RBDBG bay', name, fi_, 'rect u', round(rect[0], 3), round(rect[2], 3), 'z', round(world(rect[0], rect[1]).z, 2),
                                          round(world(rect[0], rect[3]).z, 2), 'kept' if el2 else 'dropped')
                                if el2 is None:
                                    continue
                                el = el2
                                rect = (rect[0], min(vr(el[5]), vr(el[6])), rect[2], max(vr(el[5]), vr(el[6])))
                            bays.append((el, [ux(x) for x in xs], vr, rect))
                            continue
                        if kind == 'ribbon':
                            rect = (max(ux(a0), umin), min(vr(el[3]), vr(el[4])), min(ux(a1), umax), max(vr(el[3]), vr(el[4])))
                        else:
                            rect = (ux(a0), min(vr(el[3]), vr(el[4])), ux(a1), max(vr(el[3]), vr(el[4])))
                        if rect[2] - rect[0] < 1e-4:
                            continue
                        cn = lambda r: ((r[0], r[1]), (r[2], r[1]), (r[2], r[3]), (r[0], r[3]))
                        if not all(inside(hull, p) for p in cn(rect)):
                            # (an element the face cuts: what of it is on the face, if enough is)
                            pc = clip(hull, rect)
                            if len(pc) < 3:
                                continue
                            us_, vs_ = [p[0] for p in pc], [p[1] for p in pc]
                            rc_ = (max(rect[0], min(us_)) + 1e-4, max(rect[1], min(vs_)) + 1e-4, min(rect[2], max(us_)) - 1e-4, min(rect[3], max(vs_)) - 1e-4)
                            if rc_[2] <= rc_[0] or rc_[3] <= rc_[1] or not all(inside(hull, p) for p in cn(rc_)):
                                continue
                            share = (rc_[2] - rc_[0]) / (rect[2] - rect[0])
                            vshare = (rc_[3] - rc_[1]) / (rect[3] - rect[1])
                            # (a garage, door or shopfront the sloping foot cuts keeps its upper part: the street rises along it)
                            if kind in OPENINGS and (share < 0.3 or vshare < (0.3 if kind in ('garage', 'door', 'shop') else 0.6)):
                                continue
                            if kind == 'column' and share < 0.6:   # (a sliver of a round column at the piece's edge: none)
                                continue
                            if kind == 'arch' and (share < 0.99 or vshare < 0.99):
                                kind_ = 'win'
                            else:
                                kind_ = kind
                            full = rect
                            rect = rc_
                        else:
                            kind_ = kind
                            full = rect
                        # (what stands on the street only at the street: a door, garage or shopfront the texture repeats on an
                        # upper storey -- a tall piece laid with the tile again over itself -- is a window there; a canopy,
                        # awning or planter up there is left out)
                        if kind_ in ('door', 'garage', 'shop', 'canopy', 'awning', 'planter'):
                            zb = min(world(rect[0], rect[1]).z, world(rect[0], rect[3]).z)
                            if zb - zfoot > 1.5:
                                if kind_ in ('canopy', 'awning', 'planter'):
                                    continue
                                kind_ = 'win'
                                el = (('win',) + tuple(el[1:5]) + ({'mull': True},))
                        if side2049 and kind_ != 'glowband':   # (a 2049 structure's side: its collars only)
                            continue
                        item = (kind_, rect, el, ei, mir, mxx, full, vr, ux)
                        if kind in RELIEF:
                            boxes.append(item)
                        else:
                            openings.append(item)
        # (phase 1g) the street storey under a banner on this face: nothing of the building's own below the banner's top there; a bay
        # starts on its corbel above the sign band
        fb = _face_bands(SIGN_BANDS.get(ob.name, []), O, T, B, n, hull)
        if fb:
            zat = lambda u, v: world(u, v).z

            def under(rect, clear=0.0):
                for u0_, u1_, zt_ in fb:
                    if rect[2] > u0_ + 0.02 and rect[0] < u1_ - 0.02 and min(zat(rect[0], rect[1]), zat(rect[0], rect[3])) < zt_ + clear - 0.05:
                        return zt_
                return None
            openings = [o_ for o_ in openings if under(o_[1]) is None]
            boxes = [b_ for b_ in boxes if under(b_[1], SIGN_CLEAR) is None]
            nb_ = []
            for el, xsu, vr_, rect in bays:
                zt_ = under(rect, SIGN_CLEAR)
                if zt_ is None:
                    nb_.append((el, xsu, vr_, rect))
                    continue
                r0_, r1_ = el[5], el[6]
                z0_, z1_ = zat(rect[0], vr_(r0_)), zat(rect[0], vr_(r1_))
                zs_ = zt_ + SIGN_CLEAR   # (the bay's foot: its corbels below it clear of the sign band)
                if max(z0_, z1_) - zs_ < 1.5 or abs(z1_ - z0_) < 1e-6:   # (nothing of the bay left over the sign)
                    continue
                rr_ = r0_ + (zs_ - z0_) * (r1_ - r0_) / (z1_ - z0_)
                el2 = el[:5] + ((rr_, r1_) if z0_ < z1_ else (r0_, rr_)) + tuple(el[7:])
                rect2 = (rect[0], min(vr_(el2[5]), vr_(el2[6])), rect[2], max(vr_(el2[5]), vr_(el2[6])))
                nb_.append((el2, xsu, vr_, rect2))
            bays = nb_
        # the wall, with the openings' holes and the bays' (the wall behind a bay is open into the house)
        bay_holes = []
        for el, xsu, vr_, rect in bays:
            r = (max(rect[0], umin), rect[1], min(rect[2], umax), rect[3])
            if r[2] > r[0]:
                bay_holes.append(r)
        _wall_cells(M, hull, world, n, [o[1] for o in openings] + bay_holes, umin, umax, vmin, vmax)
        omi = next((ix for ix, m_ in enumerate(mats) if m_ and m_.name.endswith('_office')), None)
        oli = next((ix for ix, m_ in enumerate(mats) if m_ and m_.name.endswith('_officelit')), None)
        odi = next((ix for ix, m_ in enumerate(mats) if m_ and m_.name.endswith('_officedim')), None)
        _lum_all = tex[..., :3] @ LUM
        # (a ribbon tower's texture is its night windows: its brightest texels lit, its next brightest dim -- b198's blue speckle,
        # c8a0's white bars, 1699's yellow lights over its blue)
        lit_thr = st.get('office_lit', float(np.percentile(_lum_all, 92)) if st.get('ribbons') else 0.45)
        dim_thr = st.get('office_dim', float(np.percentile(_lum_all, 75)) if st.get('ribbons') else 0.2)
        for kind, rect, el, ei, mir, mxx, full, vr, ux in openings:
            u0, v0, u1, v1 = rect
            lo_v, hi_v = (v0, v1) if world(0, v0).z < world(0, v1).z else (v1, v0)
            if kind == 'void':   # (open: the hole and nothing behind it)
                continue
            if st.get('tower2049') and omi is not None:   # (2049 glazing: set a little back in a steel reveal, lit offices behind)
                g4 = [world(u0, lo_v), world(u1, lo_v), world(u1, hi_v), world(u0, hi_v)]
                dd = -n * 0.12
                for qa, qb in ((g4[0], g4[1]), (g4[1], g4[2]), (g4[2], g4[3]), (g4[3], g4[0])):
                    _quad(M, [qa, qb, qb + dd, qa + dd], (g4[0] + g4[2]) / 2 - (qa + qb) / 2, STEEL)
                gm = (LIT0 + 1) if (kind == 'shop' and (el[-1].get('lit') if isinstance(el[-1], dict) else False)) else omi
                _quad(M, [q + dd for q in g4], n, gm)
                ex_ = (g4[1] - g4[0]).normalized()
                wu_ = (g4[1] - g4[0]).length
                hv_ = (g4[3] - g4[0]).length
                for k_ in range(1, max(1, int(wu_ / 1.5))):   # (slim steel mullions)
                    q = g4[0] + ex_ * (wu_ * k_ / max(1, int(wu_ / 1.5)))
                    M.box(q + (g4[3] - g4[0]) / 2 + dd * 0.5, ex_, Vector((0, 0, 1)), n, 0.05, hv_, 0.08, STEEL)
                # (phase 1e: offices lit only where the texture's own texels are lit -- each lit texel an office pane behind the glass,
                # bright or dim as the texel is; no random lit squares)
                if oli is not None and kind != 'shop':
                    X0, X1 = (2 * W - el[2], 2 * W - el[1]) if mir else (el[1], el[2])
                    for X in range(int(math.floor(X0)), int(math.ceil(X1))):
                        ua_, ub_ = sorted((ux(max(X, X0)), ux(min(X + 1, X1))))
                        ua_, ub_ = max(ua_, u0), min(ub_, u1)
                        if ub_ - ua_ < 1e-5:
                            continue
                        for R in range(int(math.floor(min(el[3], el[4]))), int(math.ceil(max(el[3], el[4])))):
                            lum_ = float(region(tex, X, X + 1, R, R + 1).mean(0) @ LUM)
                            mi_ = oli if lum_ > lit_thr else (odi if lum_ > dim_thr else None)
                            if mi_ is None:
                                continue
                            va_, vb_ = sorted((vr(R), vr(R + 1)))
                            va_, vb_ = max(va_, min(v0, v1)), min(vb_, max(v0, v1))
                            if vb_ - va_ < 1e-5:
                                continue
                            mu, mv = (ub_ - ua_) * 0.12, (vb_ - va_) * 0.1
                            q4 = [world(ua_ + mu, va_ + mv), world(ub_ - mu, va_ + mv), world(ub_ - mu, vb_ - mv), world(ua_ + mu, vb_ - mv)]
                            _quad(M, [q - n * 0.11 for q in q4], n, mi_)   # (in the pane, a centimetre proud of the dark glass)
                nwin += 1
                continue
            x0, x1, r0, r1 = el[1], el[2], el[3], el[4]
            _lr = el[-1].get('lit_rows') if isinstance(el[-1], dict) else None   # (the texture's own rows for a refitted window)
            lm = lit_of(x0, x1, *(_lr or (r0, r1))) if kind not in ('garage', 'louvre') else None
            if os.environ.get('RB_DEBUG') and name in os.environ['RB_DEBUG'].split(','):
                print('RBDBG el', name, kind, (x0, x1, r0, r1), 'z', round(world(u0, lo_v).z, 2), round(world(u0, hi_v).z, 2), 'lit', lm)
            if kind == 'shop' and lm is None and rnd.random() < 0.6:
                lm = LIT0 + 1
            opts = dict(el[-1]) if isinstance(el[-1], dict) else {}
            # the room behind: as deep as the building is there (a ray back from the opening's corners to its other walls)
            g4 = [world(u0, lo_v), world(u1, lo_v), world(u1, hi_v), world(u0, hi_v)]
            dep = opts.get('depth', {'win': DEPTH, 'arch': DEPTH, 'door': 0.3, 'garage': 0.35, 'shop': 0.3, 'ribbon': 0.12, 'louvre': 0.16}.get(kind, DEPTH))
            want = ROOM_DEPTH.get(kind, 1.8)
            if room_ray:
                cc_ = sum(g4, Vector()) / 4
                pts = [q + (cc_ - q).normalized() * 0.02 for q in g4] + [cc_]
                avail = room_ray([q - n * 0.05 for q in pts], -n, want + PROJ + dep + 0.6) - PROJ - dep - 0.15
                opts['room_depth'] = max(0.0, min(want, avail))
                opts['room_margin'] = 0.03
            else:
                edge_m = min(u0 - umin, umax - u1) * T.length
                opts['room_depth'] = max(0.3, min(want, edge_m - 0.15))
                opts['room_margin'] = min(0.25, max(0.02, edge_m - 0.05))
            # the spec's mullion columns and transom, as shares of this opening
            fu0, fu1 = full[0], full[2]
            xs_map = lambda xs, mxx=mxx, ux=ux, u0=u0, u1=u1: [(ux(x) - u0) / max(u1 - u0, 1e-9) for x in mxx(xs)]
            if opts.get('transom') is not None:
                tv = vr(opts['transom'])
                opts['transom_s'] = (world(0, tv).z - world(0, lo_v).z) / max(1e-6, world(0, hi_v).z - world(0, lo_v).z)
            if kind == 'arch':
                spring = vr(el[5])
                p00, p10 = world(u0, lo_v), world(u1, lo_v)
                ps0, ps1 = world(u0, spring), world(u1, spring)
                p01, p11 = world(u0, hi_v), world(u1, hi_v)
                o2 = dict(opts)
                if o2.get('transom') is not None:
                    o2.pop('transom_s', None)
                nwin += unit(M, p00, p10, ps1, ps0, n, 'win', lm, rnd, o2, rooms, W, xs_map)
                arch_head(M, p00, p10, ps0, ps1, p01, p11, n, DEPTH, WALL, TRIM)
                continue
            nwin += unit(M, *g4, n, kind, lm, rnd, opts, rooms, W, xs_map)
        for kind, rect, el, ei, mir, mxx, full, vr, ux in boxes:
            if kind == 'mural':   # (painted on the wall: the original's art on the face's own uv, folded where the game mirrors it)
                mmi = next((ix for ix, m_ in enumerate(mats) if m_ and m_.name.endswith('_mural')), None)
                if mmi is None:
                    continue
                u0, v0, u1, v1 = rect
                fold = lambda u: (u % 2.0) if (u % 2.0) <= 1.0 else 2.0 - (u % 2.0)
                cn_ = [(u0, v0), (u1, v0), (u1, v1), (u0, v1)]
                um = (u0 + u1) / 2
                base_ = math.floor(um / 2.0) * 2.0
                fu = lambda u: (u - base_) if (um - base_) <= 1.0 else 2.0 - (u - base_)
                _quad_uv(M, [world(u_, v_) + n * el[5] for u_, v_ in cn_], n, mmi, [(fu(u_), v_) for u_, v_ in cn_])
                continue
            el2 = el
            if mir and kind == 'strut':
                o = dict(el[6]) if len(el) > 6 and isinstance(el[6], dict) else {}
                o['_mirrored'] = True
                el2 = tuple(el[:6]) + (o,)
            if st.get('tower2049') and kind == 'glowband':   # (a lit collar ring with real depth, wrapping the face's corners; flared)
                vz = vmin if world(umin, vmin).z < world(umin, vmax).z else vmax

                def _free(u_, vz=vz):   # (True: no other face meets this end; else tan of half the angle to the face that does)
                    p_ = world(u_, vz)
                    for j_, pts_ in enumerate(_ends):
                        if _gs[j_] is not g and any(math.hypot(q.x - p_.x, q.y - p_.y) < 0.5 for q in pts_):
                            n2 = Vector(outward[_gs[j_]['old'][0]]) if outward and _gs[j_]['old'][0] < len(outward) and outward[_gs[j_]['old'][0]] else _gs[j_]['n']
                            ang = math.acos(max(-1.0, min(1.0, Vector((n.x, n.y, 0)).normalized().dot(Vector((n2.x, n2.y, 0)).normalized()))))
                            return max(0.02, math.tan(min(ang, math.radians(120)) / 2))
                    return True
                collar(M, rect, world, n, el, glow_of.get(ei, TRIM), umin, umax, free=(_free(umin), _free(umax)),
                       glass_mi=next((ix for ix, m_ in enumerate(mats) if m_ and m_.name.endswith('_collarglass')), None))
                continue
            relief(M, kind, el2, rect, world, n, B, H, vr, lambda xs, mxx=mxx, ux=ux: [ux(x) for x in mxx(xs)], lights, glow_of.get(ei, TRIM))
        for el, xsu, vr, rect in bays:
            if xsu[3] <= umin + 1e-4 or xsu[0] >= umax - 1e-4:
                continue
            ray = None
            if room_ray:
                ray = lambda pts, d, mx_: room_ray(pts, d, mx_)
            nwin += bay(M, world, n, B, H, el, xsu, umin, umax, vr, lit_of, rnd, rooms, ray)
        for kind, va, vb, depth in strips:
            if vb <= vmin + 1e-4 or va >= vmax - 1e-4:
                continue
            pc = clip(hull, (umin, va, umax, vb))
            if len(pc) < 3:
                continue
            us = [p[0] for p in pc]
            lo_v = va if world(0, va).z < world(0, vb).z else vb
            hi_v = vb if lo_v == va else va
            pa, pb = world(min(us), lo_v), world(max(us), lo_v)
            hgt = abs(world(0, hi_v).z - world(0, lo_v).z)
            ex = (pb - pa).normalized()
            if st.get('tower2049'):   # (no mouldings on a 2049 structure: a flush steel ledge, or a slim coping at its top)
                L_ = (pb - pa).length
                M.box((pa + pb) / 2 + up * (max(0.06, hgt) / 2) + n * 0.06, ex, up, n, L_ + 0.12, max(0.06, hgt), 0.12, STEEL)
                continue
            if kind == 'band':   # a moulded string course: a fillet, the body, a cap with its drip
                L_ = (pb - pa).length
                h_ = max(0.08, hgt)
                for z_, hh_, dd_, ww_ in ((0.0, 0.25, 0.55, 0.06), (0.25, 0.5, 0.8, 0.1), (0.75, 0.25, 1.0, 0.14)):
                    M.box((pa + pb) / 2 + up * (h_ * (z_ + hh_ / 2)) + n * (depth * dd_ / 2), ex, up, n, L_ + ww_, h_ * hh_, depth * dd_, TRIM)
                M.box((pa + pb) / 2 + up * (h_ + 0.015) + n * (depth / 2 + 0.02), ex, up, n, L_ + 0.16, 0.03, depth + 0.04, TRIM)
            else:
                cornice(M, pa, pb, hgt, depth, n)
    if not M.f:
        return None
    F.set_back(M, spans)
    # (the lamps' lights ride with their faces' set-back)
    for lt in lights:
        nn = Vector(lt['n'])
        lt['at'] = tuple(Vector(lt['at']) - nn * PROJ)
    return M.to_mesh(name, mats), nwin, lights


# ------------------------------------------------------------------ the pieces that are not buildings
# what each is (read off its texture: rebuild-assets/oneframe/phase1b/specs and the review's crops)
BANNERS = (0x1da770802cfb5786, 0x38271ea1e50daffe, 0x3f2bed2e58469e47, 0x83630aab62d7ebab, 0x869706328386eea0, 0x9247c2ce3f426c09,
           0xb0783c9a64a0f7d2, 0xd73ed64e98a1df57, 0xf467f76f9ef164ec, 0xaa30779771c63b24, 0xdd625388a5341cb2, 0x7e8c976d300b5f41,
           0xa2d6f0d493e56618, 0xbf8420514c9fe819, 0xc09d4db064f46d5a)
PROPS = {
    # the trackside sponsor banners (identify/: banners on the start straight's barriers; common.KEEP_ORIGINAL): the original's own
    # art, upscaled cleanly, printed on a vinyl banner laced to a steel pipe frame; the track marker (31) and the mural likewise
    **{k: 'banner' for k in BANNERS}, 0x75be46f09e35ba2e: 'banner',
    # (phase 1d: 5fd4 is not a mural on a frame: its pieces stand in 97bd's pleated wall, the green panels with their lit red slots
    # between the glazing (phase1d/origviews/pavilion_*); built as solid panels in the original's own art, the red slots lit)
    0x5fd44c26d46081fb: 'pavpanel',
    # the start area: the checker (banners and the line on the road: the original's squares), the start lights (a housing of
    # green lamps), the gantry's dark steel panels, the green-lit strip, the hazard bollards
    0x5c07b56ad05c8a36: 'banner', 0xd096ff03d9a7be32: 'startlights', 0x0b719a62e1cd37a1: 'shadow', 0x242a93adb14823b5: 'glowstrip',
    0x3927ac27ceccac03: 'bollards',
    # ground
    0x544f439721d01748: 'ground:pavement_03:1.2', 0xbbca9801b5e05d2d: 'ground:brushed_concrete:3.0', 0x1576954f5b089d6f: 'roof',
    # planting: the planted bank (a slope of grass with flowering shrubs), the hedge
    0xed0b7e05a64d7220: 'bank', 0xfb526b3c2ef189b1: 'hedge',
    # the brick retaining wall (identify: 82 x 27 m, standing; the game's piece is one triangle lying at 18 degrees, so the wall is
    # stood on its lowest edge, up to the piece's top)
    0x71fc78d0d9e9d6d4: 'brickwall',
    # the elevated rail beam with its cyan-lit edge
    0x59d7fcaeeb1ba710: 'girder',   # (phase 1g: the guideway girder -- a deep steel I-beam under its cyan-lit rail, GL 1276/1306)
    # props and trims
    # (phase 1g re-identified: bcdf is the guideway's teal box beam with its cyan-lit top (GL 1279/1309), not a vent grille; 5db7
    # is the start gantry's polished chrome leg with bolted plates (GL 1288/1318), not a concrete post)
    0xbcdfd03f914522bb: 'guidebeam', 0x5db7e6207f1d03c5: 'gantryleg', 0xd3869261ad5f68ee: 'paint',
    # (phase 1b's kiosk reading, kept for reference: phase 1d builds these five keys as one cable car, CABLECAR / cablecar())
    0xa811d7c45f0ca659: 'kiosk_glass', 0x63ad8b2f991ffec4: 'kiosk_timber',
    0x0000000000000000: 'plain',
}
# the kiosk's palette (one object: the door, jambs, frieze, boarding and glass share it): its timber, its brass trim
KIOSK = {'timber': (0.30, 0.13, 0.05), 'brass': (0.55, 0.40, 0.12)}


def no_tangent(m):
    """the CC0 set's tangent-space normal map replaced by a bump from its own albedo: geometry built here (shrubs, boxes) carries no
    uv to give the normal map its tangents, and shaded black under it"""
    nt = m.node_tree
    b = nt.nodes.get('Principled BSDF')
    nm = next((n for n in nt.nodes if n.type == 'NORMAL_MAP'), None)
    alb = next((n for n in nt.nodes if n.type == 'TEX_IMAGE' and n.image and 'albedo' in n.image.name), None)
    if not (b and nm):
        return m
    for l in list(b.inputs['Normal'].links):
        nt.links.remove(l)
    if alb:
        bp = nt.nodes.new('ShaderNodeBump'); bp.inputs['Strength'].default_value = 0.25; bp.inputs['Distance'].default_value = 0.01
        nt.links.new(alb.outputs['Color'], bp.inputs['Height'])
        nt.links.new(bp.outputs['Normal'], b.inputs['Normal'])
    return m


def _tint_of(tex, tid, art, pct=50, floor=0.0):
    """the CC0 set's tint that gives it the texture's colour; floor: the least linear lightness (phase 1d: the original bakes some
    grounds and trims near-black, which reads as a hole at night: lifted to a value that reads, its hue kept)"""
    rgb = tex[..., :3].reshape(-1, 3)
    l_ = rgb @ LUM
    c = srgb2lin(np.median(rgb[l_ >= np.percentile(l_, pct)], 0))
    if floor:
        c = _floor(c, floor)
    return tuple(float(x) for x in np.clip(c / np.maximum(tex_mean(f'{art}/{tid}_albedo.png'), 1e-3), 0, 4)) if tid else tuple(float(x) for x in c)


def _proc(name, kind, c1, c2, scale, rings=False):
    """a painted pattern of ours: hazard (diagonal stripes) or checker (squares), `scale` m, two colours"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    tc = nt.nodes.new('ShaderNodeTexCoord')
    if kind == 'checker':
        t = nt.nodes.new('ShaderNodeTexChecker')
        t.inputs['Scale'].default_value = 1.0 / scale
        t.inputs['Color1'].default_value = (*c1, 1)
        t.inputs['Color2'].default_value = (*c2, 1)
        nt.links.new(tc.outputs['Object'], t.inputs['Vector'])
        nt.links.new(t.outputs['Color'], b.inputs['Base Color'])
    else:
        t = nt.nodes.new('ShaderNodeTexWave')
        t.wave_type = 'BANDS'
        t.bands_direction = 'Z' if rings else 'DIAGONAL'
        t.inputs['Scale'].default_value = 1.0 / scale
        t.inputs['Distortion'].default_value = 0.0
        nt.links.new(tc.outputs['Object'], t.inputs['Vector'])
        r = nt.nodes.new('ShaderNodeValToRGB')
        r.color_ramp.interpolation = 'CONSTANT'
        r.color_ramp.elements[0].color = (*c1, 1)
        r.color_ramp.elements[1].position = 0.5
        r.color_ramp.elements[1].color = (*c2, 1)
        nt.links.new(t.outputs['Fac'], r.inputs['Fac'])
        nt.links.new(r.outputs['Color'], b.inputs['Base Color'])
    b.inputs['Roughness'].default_value = 0.5
    return m

# ------------------------------------------------------------------ phase 1c: the props as identified
TEX_DIR = ''
PACK_DIR = ''


def _eq(a, b):
    return np.abs(a - b).sum(-1) < 0.09


def scale2x(a):
    """EPX / Scale2x on an (h, w, c) image (colours equal within a small tolerance): edges stay clean, flats stay flat"""
    p = np.pad(a, ((1, 1), (1, 1), (0, 0)), mode='edge')
    B, D, E, F_, H = p[:-2, 1:-1], p[1:-1, :-2], p[1:-1, 1:-1], p[1:-1, 2:], p[2:, 1:-1]
    bh, df = _eq(B, H), _eq(D, F_)
    ok = ~bh & ~df
    e0 = np.where((ok & _eq(D, B))[..., None], D, E)
    e1 = np.where((ok & _eq(B, F_))[..., None], F_, E)
    e2 = np.where((ok & _eq(D, H))[..., None], D, E)
    e3 = np.where((ok & _eq(H, F_))[..., None], F_, E)
    h, w, c = a.shape
    o = np.empty((h * 2, w * 2, c), a.dtype)
    o[0::2, 0::2], o[0::2, 1::2], o[1::2, 0::2], o[1::2, 1::2] = e0, e1, e2, e3
    return o


def _soften(a):
    p = np.pad(a, ((1, 1), (1, 1), (0, 0)), mode='edge')
    return (p[:-2, 1:-1] + p[2:, 1:-1] + p[1:-1, :-2] + p[1:-1, 2:] + 4 * p[1:-1, 1:-1]) / 8


def original_art(key, tex):
    """the original's art for key, upscaled cleanly: the remaster pack's (the Dreamcast's) where it has it at the same aspect, else
    the N64's; Scale2x until it is at least 512 texels across, softened by a texel; saved to TEX_DIR as a PNG (row 0 the top, as
    the game's uv read it); returns the bpy image"""
    k = '%016x' % key
    a = tex.astype(np.float32)
    for nm in (k.upper(), k):
        pp = os.path.join(PACK_DIR, nm + '.png')
        if PACK_DIR and os.path.exists(pp):
            im = bpy.data.images.load(pp, check_existing=True)
            w, h = im.size
            if w * h > tex.shape[0] * tex.shape[1]:
                # (phase 1g: the pack's art is the sharper -- the Dreamcast's, often drawn square where the N64's is 2:1: laid at the
                # N64's aspect, as the game's uv stretch it over the piece, by a smooth resample, never Scale2x blocks)
                ih = max(256, int(round(1024 * tex.shape[0] / tex.shape[1])))
                im2 = im.copy()
                im2.scale(1024, ih)
                a = np.asarray(im2.pixels[:], np.float32).reshape(ih, 1024, 4)[::-1]
                bpy.data.images.remove(im2)
            break
    if a.shape[1] < 512:
        while a.shape[1] < 512:
            a = scale2x(a)
        a = _soften(a)
    h, w = a.shape[:2]
    out = bpy.data.images.new(f'of_art_{k}', w, h, alpha=True)
    out.pixels.foreach_set(np.ascontiguousarray(a[::-1]).ravel())
    out.filepath_raw = os.path.join(TEX_DIR, f'of_art_{k}.png')
    out.file_format = 'PNG'
    out.save()
    return out


def print_wrap(me, key):
    """(phase 1h) how a banner's print is laid: a print the game repeats along its piece (its uv over more than 1.3 tiles) in the game's
    mirrored wrap ('MIRROR'), the 5c07 checker repeating ('REPEAT'); any other laid once (once_uv) -> False"""
    if key == 0x5c07b56ad05c8a36:
        return 'REPEAT'
    uvl_ = me.uv_layers.active
    span_ = max((max(d.uv[a] for d in uvl_.data) - min(d.uv[a] for d in uvl_.data)) for a in (0, 1)) if uvl_ is not None and len(uvl_.data) else 0.0
    if span_ > 1.3:
        return 'MIRROR'
    once_uv(me)
    return False


STREET_EYES = []   # (phase 1h lane 4) the drive frames' cameras (set by oneframe before the build): where the street is


MIRROR_PRINTS = set()   # (mesh names whose print read_side mirrors; none: see read_side)


def read_side(me):
    """(phase 1h) a print's front is the side the street sees, and it reads the right way round from there.
    (phase 1h lane 2 turned a face whose uv ran mirrored against its normal: that fixed 8697 "GONZO" and 75be "31" but turned the
    Dickies panels s133 / s135 away from the street at field 1150 -- build 6 showed them reading right, toward the road. Lane 4: each
    face is turned to the nearest drive camera (STREET_EYES); a print whose uv then runs mirrored as seen from the street has its u
    mirrored over its own range, so it reads as GL shows it.)"""
    uvl = me.uv_layers.active
    if uvl is None:
        return 0
    n = 0
    eyes = STREET_EYES
    mir = 0.0
    for p in me.polygons:
        if len(p.loop_indices) < 3:
            continue
        # (phase 1h lane 6: no face is turned. The game culls the prints' back faces (track4_mesh.json: cull back for 3827, 8363,
        # d73e and b078), so the original's own winding is the side GL shows; turning each face to the nearest drive camera turned
        # the stacked boards at the 8966 pylon (3827_s134, 8363_s065, d73e_s017) away from field 1150, which sees them face on
        # (+0.84), leaving their dark backing where GL shows Dragon / Slim Jim / Dickies)
        li = list(p.loop_indices)
        P = [me.vertices[me.loops[i].vertex_index].co for i in li[:3]]
        U = [uvl.data[i].uv for i in li[:3]]
        e1, e2 = P[1] - P[0], P[2] - P[0]
        du1, dv1, du2, dv2 = U[1][0] - U[0][0], U[1][1] - U[0][1], U[2][0] - U[0][0], U[2][1] - U[0][1]
        det = du1 * dv2 - du2 * dv1
        if abs(det) < 1e-12:
            continue
        dpdu = (e1 * dv2 - e2 * dv1) / det
        dpdv = (e2 * du1 - e1 * du2) / det
        if not eyes:
            if dpdu.cross(dpdv).dot(p.normal) < 0:
                p.flip()
                n += 1
            continue
        mir += p.area * (1 if dpdu.cross(dpdv).dot(p.normal) < 0 else -1)
    # (phase 1h lane 6: the u mirror is gone. Turning a face never changes where its uv puts the print in the world, so the print
    # seen from the street is the original's own mapping -- what GL shows (the Dickies panel s135 at field 1150 reads "Dickies" in
    # GL; mirrored here it read backwards). MIRROR_PRINTS keeps it for a print shown to need it)
    if eyes and mir > 0 and me.name in MIRROR_PRINTS:
        us = [d.uv[0] for d in uvl.data]
        u0, u1 = min(us), max(us)
        for d in uvl.data:
            d.uv[0] = u0 + u1 - d.uv[0]
    me.update()
    return n


def backed(m, rgb=(0.05, 0.05, 0.055)):
    """the art on its front only: the back face a plain dark backing (phase 1d: a banner's back showed its art mirrored)"""
    nt = m.node_tree
    out = next(n for n in nt.nodes if n.type == 'OUTPUT_MATERIAL')
    src = out.inputs['Surface'].links[0].from_socket
    geo = nt.nodes.new('ShaderNodeNewGeometry')
    back = nt.nodes.new('ShaderNodeBsdfPrincipled')
    back.inputs['Base Color'].default_value = (*rgb, 1)
    back.inputs['Roughness'].default_value = 0.7
    mx = nt.nodes.new('ShaderNodeMixShader')
    nt.links.new(geo.outputs['Backfacing'], mx.inputs['Fac'])
    nt.links.new(src, mx.inputs[1])
    nt.links.new(back.outputs['BSDF'], mx.inputs[2])
    nt.links.new(mx.outputs['Shader'], out.inputs['Surface'])
    return m


def art_material(name, image, rough=0.55, glow=0.0, glow_mask=None, repeat=False):
    """printed art: the image as the colour (the original's own uv), matte vinyl; glow: emission from the image (glow_mask: 'green' /
    'cyan' -- only those pixels, a lamp's or a lit edge's). repeat (phase 1h): a pattern the game repeats over its piece (the
    5c07 checker: its uv run over 8 x 4 tiles) -- the image repeats, as the game's does"""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    t = nt.nodes.new('ShaderNodeTexImage')
    t.image = image
    t.interpolation = 'Cubic'
    # (phase 1g: printed one-off art -- never repeated, its edge never bleeding the next row's texels: outside the print the board
    # carries the print's own ground colour (its border texels' median), not a smear of its edge)
    t.extension = (repeat if isinstance(repeat, str) else 'REPEAT') if repeat else 'CLIP'
    try:
        w_, h_ = image.size
        px_ = np.asarray(image.pixels[:], np.float32).reshape(h_, w_, 4)
        edge_ = np.concatenate([px_[0, :, :3], px_[-1, :, :3], px_[:, 0, :3], px_[:, -1, :3]])
        gc_ = np.median(edge_, 0)
    except Exception:
        gc_ = np.array([0.5, 0.5, 0.5])
    mxg = nt.nodes.new('ShaderNodeMix'); mxg.data_type = 'RGBA'
    mxg.inputs['A'].default_value = (float(gc_[0]), float(gc_[1]), float(gc_[2]), 1)
    tc_ = nt.nodes.new('ShaderNodeTexImage'); tc_.image = image; tc_.interpolation = 'Closest'; tc_.extension = (repeat if isinstance(repeat, str) else 'REPEAT') if repeat else 'CLIP'
    nt.links.new(tc_.outputs['Alpha'], mxg.inputs['Factor'])
    nt.links.new(t.outputs['Color'], mxg.inputs['B'])
    nt.links.new(mxg.outputs['Result'], b.inputs['Base Color'])
    b.inputs['Roughness'].default_value = rough
    if glow:
        src = t.outputs['Color']
        if glow_mask:
            sp = nt.nodes.new('ShaderNodeSeparateColor')
            nt.links.new(t.outputs['Color'], sp.inputs['Color'])
            d = nt.nodes.new('ShaderNodeMath'); d.operation = 'SUBTRACT'
            a_, b_ = ('Red', 'Green') if glow_mask == 'red' else ('Green', 'Red')
            nt.links.new(sp.outputs[a_], d.inputs[0])
            nt.links.new(sp.outputs[b_], d.inputs[1])
            g = nt.nodes.new('ShaderNodeMath'); g.operation = 'MULTIPLY'; g.use_clamp = True
            nt.links.new(d.outputs[0], g.inputs[0]); g.inputs[1].default_value = 4.0
            mx = nt.nodes.new('ShaderNodeMix'); mx.data_type = 'RGBA'; mx.inputs['A'].default_value = (0, 0, 0, 1)
            nt.links.new(g.outputs[0], mx.inputs['Factor']); nt.links.new(t.outputs['Color'], mx.inputs['B'])
            src = mx.outputs['Result']
        nt.links.new(src, b.inputs['Emission Color'])
        b.inputs['Emission Strength'].default_value = glow
    return m


def flat_material(name, rgb, rough=0.5, metal=0.0, emit=None, strength=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (*rgb, 1)
    b.inputs['Roughness'].default_value = rough
    b.inputs['Metallic'].default_value = metal
    if emit:
        b.inputs['Emission Color'].default_value = (*emit, 1)
        b.inputs['Emission Strength'].default_value = strength
    return m


def _planes(me):
    """the mesh's vertical planes: [(normal, right, a0, a1, z0, z1, polys)]"""
    up = Vector((0, 0, 1))
    out, seen = [], set()
    for p in me.polygons:
        if p.index in seen or abs(p.normal.z) > 0.7:
            continue
        same = [q for q in me.polygons if abs(abs(q.normal.dot(p.normal)) - 1) < 1e-3 and abs((q.center - p.center).dot(p.normal)) < 0.05]
        seen |= {q.index for q in same}
        hz = Vector((p.normal.x, p.normal.y, 0)).normalized()
        r_ = up.cross(hz)
        vs = [me.vertices[vi].co for q in same for vi in q.vertices]
        out.append((hz, r_, min(v.dot(r_) for v in vs), max(v.dot(r_) for v in vs), min(v.z for v in vs), max(v.z for v in vs),
                    p.center.dot(hz), [q.index for q in same]))
    return out


def _add_box(bm_v, bm_f, c, ax, ay, az, mi):
    """a box centred c with half-axes ax, ay, az (Vectors), into the vertex / face lists (faces carry material mi)"""
    b = len(bm_v)
    for sz in (-1, 1):
        for sy in (-1, 1):
            for sx in (-1, 1):
                bm_v.append(c + ax * sx + ay * sy + az * sz)
    for f in ((0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)):
        bm_f.append((tuple(b + i for i in f), mi))


def _add_cyl(bm_v, bm_f, p0, p1, r, mi, seg=10, caps=True):
    ax = (p1 - p0)
    ln = ax.length
    if ln < 1e-6:
        return
    ax /= ln
    u = ax.orthogonal().normalized()
    v = ax.cross(u)
    b = len(bm_v)
    for k in range(seg):
        a = 2 * math.pi * k / seg
        d = u * math.cos(a) * r + v * math.sin(a) * r
        bm_v.append(p0 + d)
        bm_v.append(p1 + d)
    for k in range(seg):
        k2 = (k + 1) % seg
        bm_f.append(((b + 2 * k, b + 2 * k2, b + 2 * k2 + 1, b + 2 * k + 1), mi))
    if caps:
        bm_f.append((tuple(b + 2 * k for k in reversed(range(seg))), mi))
        bm_f.append((tuple(b + 2 * k + 1 for k in range(seg)), mi))


def _sphere(bm_v, bm_f, c, r, mi, seg=8, ring=5, squash=1.0, axis=None):
    b = len(bm_v)
    z = axis or Vector((0, 0, 1))
    u = z.orthogonal().normalized()
    v = z.cross(u)
    for i in range(1, ring):
        th = math.pi * i / ring
        for k in range(seg):
            ph = 2 * math.pi * k / seg
            bm_v.append(c + (u * math.cos(ph) + v * math.sin(ph)) * r * math.sin(th) + z * r * math.cos(th) * squash)
    top, bot = len(bm_v), len(bm_v) + 1
    bm_v.append(c + z * r * squash)
    bm_v.append(c - z * r * squash)
    for k in range(seg):
        k2 = (k + 1) % seg
        bm_f.append(((top, b + k2, b + k), mi))
        bm_f.append(((bot, b + (ring - 2) * seg + k, b + (ring - 2) * seg + k2), mi))
        for i in range(ring - 2):
            bm_f.append(((b + i * seg + k, b + i * seg + k2, b + (i + 1) * seg + k2, b + (i + 1) * seg + k), mi))


def _append_geo(me, vs, fs):
    """append vertices and faces (with material indices) to me"""
    import bmesh
    bm = bmesh.new()
    bm.from_mesh(me)
    vv = [bm.verts.new(v) for v in vs]
    for f, mi in fs:
        try:
            ff = bm.faces.new([vv[i] for i in f])
            ff.material_index = mi
        except ValueError:
            pass
    bm.to_mesh(me)
    bm.free()


def _toward(eye, me):
    """flip the mesh's vertical planes' normals info: the side facing the eye (for the planes' frames)"""
    return eye


def once_uv(me):
    """(phase 1g) one-off art (a banner, a sign, a mural) laid once: where the original's uv run over more than 1.3 tiles across or up
    (the game repeating the print along a long piece), the middle tile is kept and the rest of the piece carries the print's own edge
    (its ground colour: the material's image extends its edge, never repeats)"""
    uvl = me.uv_layers.active
    if uvl is None or not len(uvl.data):
        return
    us = [d.uv[0] for d in uvl.data]
    vs = [d.uv[1] for d in uvl.data]
    for k, vals in ((0, us), (1, vs)):
        lo, hi = min(vals), max(vals)
        if hi - lo > 1.3:
            c = math.floor((lo + hi) / 2.0)
            for d in uvl.data:
                d.uv[k] = d.uv[k] - c
        elif lo < -0.02 or hi > 1.02:   # (one print, offset by whole tiles)
            c = math.floor(lo + 0.02)
            if hi - c <= 1.05:
                for d in uvl.data:
                    d.uv[k] = d.uv[k] - c


def prop1c(name, src, key, kind, tex, pbr, art, eye, me):
    """phase 1c's props, as identified (identify/<key>.md): (me, mods, kind) or None"""
    k = '%016x' % key
    mods = []
    rgb = tex[..., :3].reshape(-1, 3)
    if kind == 'banner' and src.name in BANNER_FLUSH and isinstance(BANNER_FLUSH[src.name], list):
        # (phase 1h) a banner wrapped round its host's corner: each of its planes laid on its own host face, 3 cm proud, its
        # outward print only, no frame
        ents = BANNER_FLUSH[src.name]
        im = original_art(key, tex)
        m_ = art_material(f'of_fac1c_{k}_banner', im, 0.55, 0.12, repeat=print_wrap(me, key))
        nt_ = m_.node_tree
        out_ = next(nd for nd in nt_.nodes if nd.type == 'OUTPUT_MATERIAL')
        src_sock = out_.inputs['Surface'].links[0].from_socket
        geo_, tr_, mx_ = nt_.nodes.new('ShaderNodeNewGeometry'), nt_.nodes.new('ShaderNodeBsdfTransparent'), nt_.nodes.new('ShaderNodeMixShader')
        nt_.links.new(geo_.outputs['Backfacing'], mx_.inputs[0])
        nt_.links.new(src_sock, mx_.inputs[1])
        nt_.links.new(tr_.outputs[0], mx_.inputs[2])
        nt_.links.new(mx_.outputs[0], out_.inputs['Surface'])
        me.materials.append(m_)
        bm_ = bmesh.new()
        bm_.from_mesh(me)
        bm_.faces.ensure_lookup_table()
        ent_of = {}
        dead_ = []
        for f in bm_.faces:
            e_ = max(ents, key=lambda e: abs(f.normal.dot(e[1])))
            if abs(f.normal.dot(e_[1])) < 0.5 or f.normal.dot(e_[1]) < -0.2:
                dead_.append(f)
            else:
                ent_of[f] = e_
        bmesh.ops.delete(bm_, geom=dead_, context='FACES')
        # (each plane's own vertices: the corner edge split, so each panel lies on its own face)
        cut_ = [e for e in bm_.edges if len(e.link_faces) == 2 and ent_of.get(e.link_faces[0]) is not ent_of.get(e.link_faces[1])]
        if cut_:
            bmesh.ops.split_edges(bm_, edges=cut_)
        for f in bm_.faces:
            e_ = max(ents, key=lambda e: abs(f.normal.dot(e[1])))
            O_, n_ = e_[0], e_[1]
            if f.normal.dot(n_) < 0:
                f.normal_flip()
            for v in f.verts:
                v.co = v.co - n_ * (v.co - O_).dot(n_) + n_ * 0.03
        bm_.to_mesh(me)
        bm_.free()
        return me, mods, 'banner'
    if kind == 'banner' and src.name in BANNER_FLUSH:
        # (phase 1g) on a building's street storey: laid on its face, 3 cm proud, its outward print only, no frame
        O_, n_, ax_, u0_, u1_ = BANNER_FLUSH[src.name]
        im = original_art(key, tex)
        m_ = art_material(f'of_fac1c_{k}_banner', im, 0.55, 0.12, repeat=print_wrap(me, key))
        nt_ = m_.node_tree   # (seen from behind -- from inside a building it runs into: nothing)
        out_ = next(nd for nd in nt_.nodes if nd.type == 'OUTPUT_MATERIAL')
        src_sock = out_.inputs['Surface'].links[0].from_socket
        geo_, tr_, mx_ = nt_.nodes.new('ShaderNodeNewGeometry'), nt_.nodes.new('ShaderNodeBsdfTransparent'), nt_.nodes.new('ShaderNodeMixShader')
        nt_.links.new(geo_.outputs['Backfacing'], mx_.inputs[0])
        nt_.links.new(src_sock, mx_.inputs[1])
        nt_.links.new(tr_.outputs[0], mx_.inputs[2])
        nt_.links.new(mx_.outputs[0], out_.inputs['Surface'])
        me.materials.append(m_)
        bm_ = bmesh.new()
        bm_.from_mesh(me)
        bm_.faces.ensure_lookup_table()
        bmesh.ops.delete(bm_, geom=[f for f in bm_.faces if f.normal.dot(n_) < -0.2], context='FACES')
        # (only over its building's face: a banner piece longer than the face runs into the next building)
        for co_, no_ in ((ax_ * u0_, -ax_), (ax_ * u1_, ax_)):
            g_ = bm_.verts[:] + bm_.edges[:] + bm_.faces[:]
            bmesh.ops.bisect_plane(bm_, geom=g_, dist=1e-4, plane_co=co_, plane_no=no_, clear_outer=True)
        for f in bm_.faces:
            if f.normal.dot(n_) < 0:
                f.normal_flip()
        for v in bm_.verts:
            v.co = v.co - n_ * (v.co - O_).dot(n_) + n_ * 0.03
        bm_.to_mesh(me)
        bm_.free()
        return me, mods, 'banner'
    if kind == 'banner' and src.name in BANNER_BLADE:
        # (phase 1h) a blade sign: the board as the original stands it, square to its wall, its edge on it; its print on the side
        # the original draws (its back the print's plain backing; a board printed both sides is two pieces), a steel edge post on
        # the wall side and two brackets into the wall
        bi = BANNER_BLADE[src.name]
        im = original_art(key, tex)
        read_side(me)
        me.materials.append(backed(art_material(f'of_fac1c_{k}_banner', im, 0.55, 0.12, repeat=print_wrap(me, key))))
        steel = flat_material(f'of_fac1c_{k}_frame', (0.32, 0.33, 0.35), 0.35, 0.9)
        me.materials.append(steel)
        for p_ in me.polygons:
            for vi in p_.vertices:
                me.vertices[vi].co += p_.normal * 0.006
        ed = bi['edge']
        wn = bi['wall_n']
        z0, z1 = min(q.z for q in ed), max(q.z for q in ed)
        ex = sum(ed, Vector()) / len(ed)
        vs, fs = [], []
        a_ = Vector((ex.x, ex.y, z0)) + wn * 0.04
        b_ = Vector((ex.x, ex.y, z1)) + wn * 0.04
        _add_cyl(vs, fs, a_, b_, 0.035, 1)
        for zz in (z0 + 0.2 * (z1 - z0), z0 + 0.8 * (z1 - z0)):
            _add_cyl(vs, fs, Vector((ex.x, ex.y, zz)) - wn * 0.03, Vector((ex.x, ex.y, zz)) + wn * 0.08, 0.03, 1)
        _append_geo(me, vs, fs)
        return me, mods, 'banner'
    if kind == 'banner' and src.name in BANNER_PANEL:
        # (phase 1h) a panel of its host's wall (the print row under the chevron boards): its print on its face, a solid panel
        # 0.2 m deep behind it in the barrier's paint (unless the original prints its other side too: then the two prints back to
        # back), its foot down to the ground under it
        pinfo = BANNER_PANEL[src.name]
        im = original_art(key, tex)
        read_side(me)
        me.materials.append(art_material(f'of_fac1c_{k}_banner', im, 0.55, 0.12, repeat=print_wrap(me, key)))
        me.materials.append(flat_material(f'of_fac1c_{k}_panel', (0.035, 0.036, 0.04), 0.6, 0.0))
        zg = pinfo.get('ground')
        z0 = min(v.co.z for v in me.vertices)
        if zg is not None and 0.0 < z0 - zg < 1.2:
            for v in me.vertices:
                if v.co.z < z0 + 0.02:
                    v.co.z = zg - 0.05
        for p_ in me.polygons:
            for vi in p_.vertices:
                me.vertices[vi].co += p_.normal * 0.006
        if not pinfo.get('twin'):
            mods.append(('SOLIDIFY', {'thickness': 0.2, 'offset': -1.0, 'use_rim': True, 'material_offset': 1, 'material_offset_rim': 1}))
        return me, mods, 'banner'
    if kind == 'banner':
        im = original_art(key, tex)
        read_side(me)
        # (phase 1h: a print the game repeats along its piece -- its uv over more than 1.3 tiles -- is drawn as the game draws it, in
        # the game's mirrored wrap (8697's yellow / blue / blue / yellow run, b078's POWER MUSIK fascia over its mural): laid once, the
        # rest of the board was the print's edge smeared into streaks)
        wrap_ = print_wrap(me, key)
        me.materials.append(backed(art_material(f'of_fac1c_{k}_banner', im, 0.55, 0.12, repeat=wrap_)))
        for p_ in me.polygons:   # (each printed side 6 mm out along its own facing, so a two-sided banner's two prints never fight)
            for vi in p_.vertices:
                me.vertices[vi].co += p_.normal * 0.006
        steel = flat_material(f'of_fac1c_{k}_frame', (0.32, 0.33, 0.35), 0.35, 0.9)
        me.materials.append(steel)
        flat = all(abs(p.normal.z) > 0.7 for p in me.polygons)
        if flat:   # (the line on the road: paint, a hair above it)
            for v in me.vertices:
                v.co.z += 0.004
            return me, mods, 'paint'
        # (a banner laced to a steel pipe frame: a pipe along its head and its foot, a post at each end, the banner a vinyl skin)
        vs, fs = [], []
        for hz, r_, a0, a1, z0, z1, dpl, polys in _planes(me):
            nn = hz if hz.dot(eye - me.polygons[polys[0]].center) > 0 else -hz
            back = -nn * 0.04
            base = hz * dpl
            pa = lambda a, z: base + r_ * a + Vector((0, 0, z)) + back
            for z in ((z1 - 0.02,) if key == 0x5c07b56ad05c8a36 else (z0 + 0.02, z1 - 0.02)):
                _add_cyl(vs, fs, pa(a0, z), pa(a1, z), 0.024, 1)
            if key != 0x5c07b56ad05c8a36:   # (the checker hangs from its head pipe on the gantry: no posts)
                zg = BANNER_GROUND.get(src.name)
                zg = min(z0, zg) if zg is not None else z0
                for a in (a0, a1):
                    _add_cyl(vs, fs, pa(a, zg), pa(a, z1 + 0.05), 0.03 if zg > z0 - 0.5 else 0.05, 1)
        _append_geo(me, vs, fs)
        return me, mods, 'banner'
    if kind == 'grille':   # (phase 1d: the grille in the original's own art, upscaled, on a thin steel plate)
        me.materials.append(art_material(f'of_fac1c_{k}_grille', original_art(key, tex), 0.45, 0.0))
        me.materials.append(flat_material(f'of_fac1c_{k}_plate', (0.08, 0.08, 0.085), 0.4, 0.6))
        mods.append(('SOLIDIFY', {'thickness': 0.06, 'offset': 0.0, 'use_rim': True, 'material_offset_rim': 1}))
        return me, mods, 'grille'
    if kind == 'pavpanel':
        im = original_art(key, tex)
        me.materials.append(art_material(f'of_fac1c_{k}_panel', im, 0.6, 1.2, 'red'))
        mods.append(('SOLIDIFY', {'thickness': 0.12, 'offset': -1.0}))
        return me, mods, 'pavpanel'
    if kind == 'startlights':
        # (a steel housing; the original's panel on its face; a round green lens at each of its lamps, standing out under a hood)
        im = original_art(key, tex)
        me.materials.append(art_material(f'of_fac1c_{k}_panel', im, 0.4, 1.5, 'green'))
        me.materials.append(flat_material(f'of_fac1c_{k}_housing', (0.03, 0.03, 0.035), 0.4, 0.8))
        me.materials.append(flat_material(f'of_fac1c_{k}_lens', (0.05, 0.4, 0.08), 0.1, 0.0, (0.15, 1.0, 0.25), 6.0))
        g = (tex[..., 1] - tex[..., 0] > 0.25) & (tex[..., 1] > 0.45)
        H, W = g.shape
        lab = -np.ones(g.shape, int)
        blobs = []
        for y in range(H):
            for x in range(W):
                if g[y, x] and lab[y, x] < 0:
                    st_, pts = [(y, x)], []
                    lab[y, x] = len(blobs)
                    while st_:
                        cy, cx = st_.pop()
                        pts.append((cy, cx))
                        for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                            ny_, nx_ = cy + dy, cx + dx
                            if 0 <= ny_ < H and 0 <= nx_ < W and g[ny_, nx_] and lab[ny_, nx_] < 0:
                                lab[ny_, nx_] = len(blobs)
                                st_.append((ny_, nx_))
                    if len(pts) >= 3:
                        blobs.append((np.mean([p[1] for p in pts]) / W, 1 - np.mean([p[0] for p in pts]) / H, math.sqrt(len(pts) / math.pi)))
        vs, fs = [], []
        for hz, r_, a0, a1, z0, z1, dpl, polys in _planes(me):
            nn = hz if hz.dot(eye - me.polygons[polys[0]].center) > 0 else -hz
            base = hz * dpl
            for (bu, bv, br) in blobs:
                c = base + r_ * (a0 + bu * (a1 - a0)) + Vector((0, 0, z0 + bv * (z1 - z0)))
                rr = max(0.04, br / W * (a1 - a0) * 0.9)
                _sphere(vs, fs, c + nn * 0.01, rr, 2, squash=0.45, axis=nn)
                _add_box(vs, fs, c + nn * 0.06 + Vector((0, 0, rr * 1.1)), r_ * rr * 1.2, nn * 0.06, Vector((0, 0, 0.008)), 1)
            _add_box(vs, fs, base + r_ * ((a0 + a1) / 2) + Vector((0, 0, (z0 + z1) / 2)) - nn * 0.135, r_ * ((a1 - a0) / 2 + 0.03),
                     nn * 0.13, Vector((0, 0, (z1 - z0) / 2 + 0.03)), 1)
        _append_geo(me, vs, fs)
        return me, mods, 'startlights'
    if kind == 'glowstrip':
        # (a green-lit strip in a steel channel: the original's gradient, lit)
        im = original_art(key, tex)
        me.materials.append(art_material(f'of_fac1c_{k}_strip', im, 0.3, 2.0))
        me.materials.append(flat_material(f'of_fac1c_{k}_channel', (0.05, 0.05, 0.055), 0.4, 0.85))
        mods.append(('SOLIDIFY', {'thickness': 0.08, 'offset': -1.0, 'use_rim': True, 'material_offset_rim': 1}))
        return me, mods, 'glowstrip'
    if kind == 'bollards':
        # (two round steel bollards per piece at the texture's posts, hazard-banded yellow and black, on their own; the grey round
        # them in the texture is what is behind)
        yl = (tex[..., 0] > 0.5) & (tex[..., 1] > 0.4) & (tex[..., 2] < 0.3)
        cols = yl.mean(0)
        W = tex.shape[1]
        posts, inrun, x0 = [], False, 0
        for x in range(W + 1):
            on = x < W and cols[x] > 0.15
            if on and not inrun:
                x0, inrun = x, True
            elif not on and inrun:
                posts.append(((x0 + x) / 2 / W, (x - x0) / W))
                inrun = False
        if not posts:
            posts = [(0.25, 0.2), (0.75, 0.2)]
        me2 = bpy.data.meshes.new(name)
        # (phase 1d: hazard bands in rings round the post -- diagonal bands in world space read as a black box on a round post)
        me2.materials.append(_proc(f'of_fac1c_{k}_hazard', 'hazard', (0.55, 0.38, 0.02), (0.015, 0.015, 0.015), 0.12, rings=True))
        me2.materials.append(flat_material(f'of_fac1c_{k}_cap', (0.03, 0.03, 0.03), 0.4, 0.6))
        vs, fs = [], []
        for hz, r_, a0, a1, z0, z1, dpl, polys in _planes(me):
            base = hz * dpl
            for (pu, pw) in posts:
                c = base + r_ * (a0 + pu * (a1 - a0))
                r = max(0.06, min(0.15, pw * (a1 - a0) / 2))
                _add_cyl(vs, fs, c + Vector((0, 0, z0)), c + Vector((0, 0, z1 - 0.03)), r, 0, 14)
                _add_cyl(vs, fs, c + Vector((0, 0, z1 - 0.03)), c + Vector((0, 0, z1)), r * 1.06, 1, 14)
        me2.from_pydata(vs, [], [f for f, _ in fs])
        for p, (f, mi) in zip(me2.polygons, fs):
            p.material_index = mi
        me2.update()
        bpy.data.meshes.remove(me)
        return me2, mods, 'bollards'
    if kind == 'bank':
        # (a planted bank standing as a slope: the piece's top edge laid back away from the street by its height, grass on it, and
        # shrubs in flower -- the texture's pink and orange)
        up = Vector((0, 0, 1))
        zs = [v.co.z for v in me.vertices]
        z0, z1 = min(zs), max(zs)
        # (the game's piece already lies at the bank's slope, about 30 degrees: kept as it is)
        sat = np.ptp(rgb, 1)
        hot = rgb[(sat > 0.25) & (rgb[:, 0] > rgb[:, 1])]
        pink = srgb2lin(np.median(hot[hot[:, 2] > hot[:, 1]], 0)) if (hot[:, 2] > hot[:, 1]).any() else np.array([0.6, 0.15, 0.3])
        orng = srgb2lin(np.median(hot[hot[:, 2] <= hot[:, 1]], 0)) if (hot[:, 2] <= hot[:, 1]).any() else np.array([0.7, 0.25, 0.03])
        grn = rgb[(rgb[:, 1] > rgb[:, 0]) & (rgb[:, 1] > rgb[:, 2])]
        gl = srgb2lin(np.median(grn, 0)) if len(grn) else np.array([0.05, 0.12, 0.03])
        gl = _floor(gl, 0.13)   # (phase 1e: lifted -- it read too dark in its crops: the texture's greens at a value that reads)
        # (the grass in the texture's own grass green -- its green texels, not its brightest, which are the tan path -- lifted to read)
        g_tint = tuple(float(x) for x in np.clip(_floor(srgb2lin(np.median(grn, 0)) if len(grn) else np.array([0.05, 0.12, 0.03]), 0.16)
                                                  / np.maximum(tex_mean(f'{art}/leafy_grass_albedo.png'), 1e-3), 0, 4))
        me.materials.append(no_tangent(pbr(f'of_fac1c_{k}_grass', 'leafy_grass', 1.2, g_tint, 0.85)))
        me.materials.append(paint(f'of_fac1c_{k}_shrub', gl, 0.85, 0.4))   # (the shrubs: the texture's green, matte leaves' bump)
        me.materials.append(flat_material(f'of_fac1c_{k}_pink', tuple(float(x) for x in pink), 0.6))
        me.materials.append(flat_material(f'of_fac1c_{k}_orange', tuple(float(x) for x in orng), 0.6))
        rnd = random.Random(key & 0xffff)
        vs, fs = [], []
        for p in list(me.polygons):
            vv = [me.vertices[i].co.copy() for i in p.vertices]
            n_ = max(1, int(p.area / 1.6))
            for _ in range(n_):
                w_ = [rnd.random() for _ in vv]
                sw = sum(w_)
                c = sum((v * (w / sw) for v, w in zip(vv, w_)), Vector())
                r = rnd.uniform(0.3, 0.6)
                _sphere(vs, fs, c + up * r * 0.5, r, 1, seg=7, ring=4, squash=0.7)
                for _ in range(rnd.randint(4, 8)):
                    d = Vector((rnd.uniform(-1, 1), rnd.uniform(-1, 1), rnd.uniform(0.2, 1))).normalized()
                    _sphere(vs, fs, c + up * r * 0.5 + d * r * 0.85, rnd.uniform(0.05, 0.09), 2 + (rnd.random() < 0.45), seg=5, ring=3)
        _append_geo(me, vs, fs)
        return me, mods, 'bank'
    if kind == 'brickwall':
        # (running-bond brick, a concrete coping; the wall stood on the piece's lowest edge, its top level with the piece's top)
        pts = [v.co.copy() for v in me.vertices]
        ztop = max(p.z for p in pts)
        edges = sorted({tuple(sorted(e)) for p in me.polygons for e in p.edge_keys}, key=lambda e: (pts[e[0]].z + pts[e[1]].z))
        a_, b_ = pts[edges[0][0]], pts[edges[0][1]]
        # (phase 1e: it read too dark in its crops at a 0.14 floor under heavy grime: the texture's brick red at 0.24, grime lighter)
        tint = tuple(float(x) for x in np.clip(_floor(srgb2lin(np.median(rgb, 0)), 0.24) / np.maximum(tex_mean(f'{art}/brick_wall_10_albedo.png'), 1e-3), 0, 3))
        wall = pbr(f'of_fac1c_{k}_brick', 'brick_wall_10', 1.8, tint, 0.8)
        grime(wall, 0.18, key & 0xffff)
        me2 = bpy.data.meshes.new(name)
        me2.materials.append(wall)
        me2.materials.append(surface(f'of_fac1c_{k}_coping', np.array([0.2, 0.2, 0.2]), 'concrete', key & 0xffff, 0.3))
        along = (b_ - a_)
        along.z = 0
        nn = Vector((0, 0, 1)).cross(along.normalized())
        cen = sum(pts, Vector()) / len(pts)
        if nn.dot(cen - a_) > 0:   # (its face away from the slope it holds up)
            nn = -nn
        vs, fs = [], []
        t = 0.45
        vs += [a_, b_, Vector((b_.x, b_.y, ztop)), Vector((a_.x, a_.y, ztop))]
        vs += [q - nn * t for q in vs[:4]]
        for f in ((0, 1, 2, 3), (5, 4, 7, 6), (0, 3, 7, 4), (1, 5, 6, 2)):
            fs.append((f, 0))
        _add_box(vs, fs, (a_ + b_) / 2 * 1 + Vector((0, 0, ztop - (a_.z + b_.z) / 2 + 0.12)) - nn * (t / 2), along / 2 * 1.0, nn * (t / 2 + 0.08), Vector((0, 0, 0.12)), 1)
        me2.from_pydata(vs, [], [f for f, _ in fs])
        for p, (f, mi) in zip(me2.polygons, fs):
            p.material_index = mi
        # (a uv map along the wall: the brick's tangent-space normal map needs one -- without it the wall shaded black)
        ul = me2.uv_layers.new(name='UVMap')
        an = along.normalized()
        for p_ in me2.polygons:
            for li in p_.loop_indices:
                v_ = me2.vertices[me2.loops[li].vertex_index].co
                ul.data[li].uv = (v_.dot(an) / 1.8 + v_.dot(nn) / 1.8, v_.z / 1.8)
        me2.update()
        bpy.data.meshes.remove(me)
        return me2, mods, 'brickwall'
    if kind in ('girder', 'guidebeam'):
        # (phase 1g) the guideway: girder (59d7) -- the original's strip is the rail's face, laid on a cyan-lit rail, and under it a
        # deep silver-lavender steel I-beam (web and flanges); guidebeam (bcdf) -- a teal steel box beam behind the original's face,
        # a cyan-lit strip along its top. The art in the original's own colours; the lit parts glow cyan
        im = original_art(key, tex)
        me.materials.append(art_material(f'of_fac1c_{k}_face', im, 0.35, 0.6 if kind == 'girder' else 0.0, 'green' if kind == 'girder' else None))
        # (phase 1h lane 8: bcdf at field 1150 is a thin dark beam with a fine cyan line in GL; the teal metal (0.04, 0.16, 0.17 at
        # metallic 0.85) mirrored the sky into a bright teal box and the strip glowed at 10: dark steel, the line at 3)
        steel_rgb = (0.30, 0.29, 0.36) if kind == 'girder' else (0.025, 0.035, 0.04)
        me.materials.append(flat_material(f'of_fac1c_{k}_steel', steel_rgb, 0.3 if kind == 'girder' else 0.55, 0.85 if kind == 'girder' else 0.3))
        me.materials.append(flat_material(f'of_fac1c_{k}_cyan', (0.05, 0.5, 0.6), 0.2, 0.0, (0.15, 0.9, 1.0), 10.0 if kind == 'girder' else 3.0))
        vs, fs = [], []
        for hz, r_, a0, a1, z0, z1, dpl, polys in _planes(me):
            nn = hz if hz.dot(eye - me.polygons[polys[0]].center) > 0 else -hz
            base = hz * dpl
            mid = lambda z, d=0.0: base + r_ * ((a0 + a1) / 2) + Vector((0, 0, z)) - nn * d
            hl = r_ * ((a1 - a0) / 2)
            if kind == 'girder':
                dep, fw = 1.1, 0.28
                _add_box(vs, fs, mid(z1 + 0.06, fw), hl, nn * 0.07, Vector((0, 0, 0.06)), 2)          # the rail, lit
                _add_box(vs, fs, mid(z0 - 0.04, fw), hl, nn * fw, Vector((0, 0, 0.04)), 1)            # top flange
                _add_box(vs, fs, mid(z0 - dep / 2, fw), hl, nn * 0.03, Vector((0, 0, dep / 2)), 1)    # web
                _add_box(vs, fs, mid(z0 - dep, fw), hl, nn * fw, Vector((0, 0, 0.05)), 1)             # bottom flange
                L = (a1 - a0)
                for i in range(int(L / 1.5) + 1):                                                    # web stiffeners
                    a = a0 + 0.1 + (L - 0.2) * i / max(1, int(L / 1.5))
                    _add_box(vs, fs, base + r_ * a + Vector((0, 0, z0 - dep / 2)) - nn * fw, r_ * 0.02, nn * (fw - 0.02), Vector((0, 0, dep / 2 - 0.05)), 1)
            else:
                d = 1.0
                _add_box(vs, fs, mid((z0 + z1) / 2, d / 2 + 0.01), hl, nn * (d / 2), Vector((0, 0, (z1 - z0) / 2)), 1)
                _add_box(vs, fs, mid(z1 + 0.03, d / 2 + 0.01), hl, nn * (d / 2), Vector((0, 0, 0.03)), 2)
        _append_geo(me, vs, fs)
        return me, mods, kind
    if kind == 'gantryleg':
        # (phase 1g) the start gantry's leg: polished chrome round the original's piece (its plates' art on it), bolted plates at its
        # foot and head
        im = original_art(key, tex)
        me.materials.append(art_material(f'of_fac1c_{k}_plate', im, 0.2, 0.0))
        me.materials.append(flat_material(f'of_fac1c_{k}_chrome', (0.62, 0.63, 0.66), 0.08, 1.0))
        vs, fs = [], []
        allv = [v.co for v in me.vertices]
        if allv:
            c = sum(allv, Vector()) / len(allv)
            z0, z1 = min(v.z for v in allv), max(v.z for v in allv)
            rad = max(0.18, min(0.45, max(Vector((v.x - c.x, v.y - c.y, 0)).length for v in allv) * 0.9))
            _add_cyl(vs, fs, Vector((c.x, c.y, z0)), Vector((c.x, c.y, z1)), rad, 1, 16)
            for z in (z0 + 0.15, z1 - 0.15):
                _add_box(vs, fs, Vector((c.x, c.y, z)), Vector((rad * 1.5, 0, 0)), Vector((0, rad * 1.5, 0)), Vector((0, 0, 0.12)), 1)
        _append_geo(me, vs, fs)
        return me, mods, 'gantryleg'
    if kind == 'railbeam':
        # (the guideway beam: a grey box girder, the original's slotted face on it, a cyan-lit strip along its lower edge)
        im = original_art(key, tex)
        me.materials.append(art_material(f'of_fac1c_{k}_beam', im, 0.45, 0.0))
        me.materials.append(flat_material(f'of_fac1c_{k}_body', (0.18, 0.19, 0.2), 0.45, 0.5))
        me.materials.append(flat_material(f'of_fac1c_{k}_edge', (0.1, 0.5, 0.6), 0.2, 0.0, (0.2, 0.85, 1.0), 14.0))
        vs, fs = [], []
        for hz, r_, a0, a1, z0, z1, dpl, polys in _planes(me):
            nn = hz if hz.dot(eye - me.polygons[polys[0]].center) > 0 else -hz
            base = hz * dpl
            _add_cyl(vs, fs, base + r_ * a0 + Vector((0, 0, z0 + 0.015)) + nn * 0.03, base + r_ * a1 + Vector((0, 0, z0 + 0.015)) + nn * 0.03, 0.03, 2, 8)
            _add_box(vs, fs, base + r_ * ((a0 + a1) / 2) + Vector((0, 0, (z0 + z1) / 2)) - nn * 0.305, r_ * ((a1 - a0) / 2),
                     nn * 0.3, Vector((0, 0, (z1 - z0) / 2)), 1)
        _append_geo(me, vs, fs)
        return me, mods, 'railbeam'
    if kind == 'kiosk_timber':
        # (the kiosk's vertical tongue-and-groove boarding in its timber, a brass-capped edge)
        me.materials.append(pbr(f'of_fac1c_{k}_board', 'distressed_painted_planks', 0.6,
                                tuple(float(x) for x in np.clip(np.asarray(KIOSK['timber']) / np.maximum(tex_mean(f'{art}/distressed_painted_planks_albedo.png'), 1e-3), 0, 3)), 0.6))
        me.materials.append(flat_material(f'of_fac1c_{k}_brass', KIOSK['brass'], 0.35, 0.9))
        mods.append(('SOLIDIFY', {'thickness': 0.08, 'offset': -1.0, 'use_rim': True, 'material_offset_rim': 1}))
        return me, mods, 'kiosk_timber'
    if kind == 'kiosk_glass':
        # (the kiosk's glazed band: pale blue glass, lit softly from inside as the texture paints it, brass glazing bars every 0.9 m)
        c = srgb2lin(np.median(rgb, 0))
        me.materials.append(flat_material(f'of_fac1c_{k}_glass', tuple(float(x) * 0.5 for x in c), 0.05, 0.3, tuple(float(x) for x in c), 0.6))
        me.materials.append(flat_material(f'of_fac1c_{k}_bar', KIOSK['brass'], 0.35, 0.9))
        vs, fs = [], []
        for hz, r_, a0, a1, z0, z1, dpl, polys in _planes(me):
            nn = hz if hz.dot(eye - me.polygons[polys[0]].center) > 0 else -hz
            base = hz * dpl
            nb = max(2, int((a1 - a0) / 0.9))
            for i in range(nb + 1):
                a = a0 + (a1 - a0) * i / nb
                _add_box(vs, fs, base + r_ * a + Vector((0, 0, (z0 + z1) / 2)) + nn * 0.03, r_ * 0.03, nn * 0.03, Vector((0, 0, (z1 - z0) / 2)), 1)
            for z in (z0, z1):
                _add_box(vs, fs, base + r_ * ((a0 + a1) / 2) + Vector((0, 0, z)) + nn * 0.03, r_ * ((a1 - a0) / 2), nn * 0.04, Vector((0, 0, 0.04)), 1)
        _append_geo(me, vs, fs)
        return me, mods, 'kiosk_glass'
    return None



def prop(name, src, key, kind, tex, pbr, art, eye, outward=None):
    """the piece src as what it is (PROPS): a new object's mesh (the piece's own faces, its uv for a sign across each face) and
    the modifiers it wants: [(type, settings)]"""
    me = src.data.copy()
    me.name = name
    me.transform(src.matrix_world)
    me.materials.clear()
    mods = []
    k = '%016x' % key
    up = Vector((0, 0, 1))
    r1c = prop1c(name, src, key, kind, tex, pbr, art, eye, me)
    if r1c:
        return r1c
    if kind == 'sign':
        rgb = tex[..., :3].reshape(-1, 3)
        l_ = rgb @ LUM
        sat = np.ptp(rgb, 1)
        sel = (l_ > np.percentile(l_, 50)) & (sat > np.percentile(sat, 50))
        c = srgb2lin(np.median(rgb[sel] if sel.any() else rgb, 0))
        gs = face_groups(src)
        g0 = max(gs, key=lambda g: len(g['uv'])) if gs else None
        w_ = h_ = 1.0
        if g0:
            pts = [g0['O'] + g0['T'] * u + g0['B'] * v for u, v in convex_hull(g0['uv'])]
            h_ = max(0.1, max(p.z for p in pts) - min(p.z for p in pts))
            hz = Vector((g0['n'].x, g0['n'].y, 0))
            r_ = up.cross(hz.normalized()) if hz.length > 1e-6 else Vector((1, 0, 0))
            w_ = max(0.1, max(p.dot(r_) for p in pts) - min(p.dot(r_) for p in pts))
        s, path = sign_for(c, w_ / h_, key & 0xffff)
        me.materials.append(sign_material(f'of_fac1b_{k}_sign', path, c, 1.6))
        me.materials.append(pbr(f'of_fac1b_{k}_case', 'metal_plate', 1.0, (0.1, 0.1, 0.11), 0.45, 0.85))
        # the sign across each of its faces, read from the side it faces the street (the camera's side if it is not known)
        ul = me.uv_layers[0] if me.uv_layers else me.uv_layers.new(name='UVMap')
        for p in me.polygons:
            nn = p.normal.copy()
            if nn.dot(eye - p.center) < 0:
                nn = -nn
            hz = Vector((nn.x, nn.y, 0))
            if hz.length < 1e-6:
                continue
            r_ = up.cross(hz.normalized())
            # (the face's whole plane: every polygon in it)
            same = [q for q in me.polygons if abs(abs(q.normal.dot(p.normal)) - 1) < 1e-3 and abs((q.center - p.center).dot(p.normal)) < 0.05]
            vs = [me.vertices[vi].co for q in same for vi in q.vertices]
            a0, a1 = min(v.dot(r_) for v in vs), max(v.dot(r_) for v in vs)
            z0, z1 = min(v.z for v in vs), max(v.z for v in vs)
            for li in p.loop_indices:
                v = me.vertices[me.loops[li].vertex_index].co
                ul.data[li].uv = ((v.dot(r_) - a0) / max(a1 - a0, 1e-6), (v.z - z0) / max(z1 - z0, 1e-6))
        mods.append(('SOLIDIFY', {'thickness': 0.14, 'offset': 0.0, 'use_rim': True, 'material_offset_rim': 1}))
        return me, mods, 'sign'
    if kind.startswith('ground:'):
        _, tid, tile = kind.split(':')
        me.materials.append(pbr(f'of_fac1b_{k}_ground', tid, float(tile), _tint_of(tex, tid, art, floor=0.12), 0.8))
        return me, mods, 'ground'
    table = {
        'flowers': ('leafy_grass', 1.2, 0.85, 0.0, 0.0),
        'roof': ('corrugated_iron_02', 1.5, 0.6, 0.3, 0.0),
        'hedge': ('foliage', 0.7, 0.85, 0.0, 0.8),
        'verge': ('leafy_grass', 1.0, 0.85, 0.0, 0.3),
        'rail': ('metal_plate', 0.5, 0.35, 0.9, 0.06),
        'grille': ('metal_plate', 0.5, 0.4, 0.85, 0.06),
        'barrier': ('concrete_wall_003', 1.0, 0.8, 0.0, 0.4),
        'paint': ('painted_metal_shutter', 1.0, 0.5, 0.3, 0.05),
        'skylight': (None, 1.0, 0.05, 0.6, 0.04),
        'timber': ('distressed_painted_planks', 1.0, 0.7, 0.0, 0.06),
        'shadow': ('metal_plate', 1.0, 0.5, 0.7, 0.05),
        'plain': ('concrete_wall_003', 2.5, 0.8, 0.0, 0.0),
    }
    if kind in ('hazard', 'checker'):
        if kind == 'hazard':
            m = _proc(f'of_fac1b_{k}_{kind}', kind, (0.55, 0.38, 0.02), (0.015, 0.015, 0.015), 0.18)
        else:
            m = _proc(f'of_fac1b_{k}_{kind}', kind, (0.7, 0.7, 0.7), (0.01, 0.01, 0.01), 0.85)
        me.materials.append(m)
        mods.append(('SOLIDIFY', {'thickness': 0.08, 'offset': 0.0}))
        return me, mods, kind
    if kind == 'plain':   # (phase 1d: the untextured sides and backs as cast concrete with no image, so nothing repeats)
        me.materials.append(surface(f'of_fac1b_{k}_plain', np.array([0.2, 0.205, 0.21]), 'concrete', 7, 0.3))
        return me, mods, kind
    tid, tile, rough, metal, thick = table[kind]
    tint = _tint_of(tex, tid, art, 30 if kind in ('shadow', 'plain') else 50, {'grille': 0.06, 'shadow': 0.12, 'roof': 0.08, 'hedge': 0.05}.get(kind, 0.0))
    if kind == 'plain':
        tint = (0.5, 0.52, 0.55)
    if kind == 'grille':
        metal = 0.4
    m = no_tangent(pbr(f'of_fac1b_{k}_{kind}', tid, tile, tint, rough, metal))
    if kind == 'plain':   # (phase 1d: the plain concrete's image repeat broken, as the image-based walls')
        grime(m, 0.3, key & 0xffff)
    if kind == 'skylight':   # (a lit band of glazing)
        b = m.node_tree.nodes['Principled BSDF']
        b.inputs['Emission Color'].default_value = (0.55, 0.75, 0.9, 1)
        b.inputs['Emission Strength'].default_value = 1.5
    me.materials.append(m)
    if thick:
        mods.append(('SOLIDIFY', {'thickness': thick, 'offset': 0.0}))
    if kind == 'hedge':
        mods.append(('BEVEL', {'width': 0.15, 'segments': 2, 'limit_method': 'ANGLE'}))
    return me, mods, kind


# ------------------------------------------------------------------ phase 1d: the cable car (what the "kiosk" keys make together)
# identify/cablecar.md: 1dc5 (its bulkhead doors), e68f (the brass grab poles of its open ends), bf48 (its red dash panels with gold
# lining and the clerestory's frieze of small arched lights), 63ad (its timber running boards), a811 (its pale glazing) are one San
# Francisco cable car standing on the hill, 182-186 m from the drive's path. It is built as one object on the frame of the pieces.
CABLECAR = (0x1dc520157b154ac9, 0xe68f54a0b9b36b64, 0xbf48d77a5c9392c4, 0x63ad8b2f991ffec4, 0xa811d7c45f0ca659)


def cablecar(name, srcs, texs):
    """the cable car (CABLECAR keys) as one mesh: its frame from the pieces (the long axis the pieces' horizontal principal axis, its
    length from the dash panels' and poles' uphill end to the running boards' downhill end, its width the two rows of poles, its floor
    the poles' feet, tilted with the hill as the poles are); colours from the textures (the dash panels' red and gold lining, the
    poles' brass, the boards' timber, the glazing's pale blue). Returns the mesh."""
    tex_of = lambda k: texs[k]
    P = {k: [] for k in CABLECAR}
    for o in srcs:
        k = int(o['n64_tex'], 16)
        P[k].append([o.matrix_world @ v.co for v in o.data.vertices])
    allp = [p for k in P for vs in P[k] for p in vs]
    A = np.array([[p.x, p.y, p.z] for p in allp])
    c = A.mean(0)
    xy = A[:, :2] - c[:2]
    w_, v_ = np.linalg.eigh(xy.T @ xy)
    ax = v_[:, 1]
    S = lambda p: float((np.array([p.x, p.y]) - c[:2]) @ ax)
    Tt = lambda p: float((np.array([p.x, p.y]) - c[:2]) @ np.array([-ax[1], ax[0]]))
    poles = P[0xe68f54a0b9b36b64]
    feet = [(sum(S(p) for p in vs) / len(vs), min(p.z for p in vs)) for vs in poles]
    ss, zz = np.array([f[0] for f in feet]), np.array([f[1] for f in feet])
    b, a = np.polyfit(ss, zz, 1) if len(feet) > 1 else (0.0, float(zz[0]))
    s_up = min(S(p) for k in (0xe68f54a0b9b36b64, 0xbf48d77a5c9392c4) for vs in P[k] for p in vs)
    s_dn = max(S(p) for vs in P[0x63ad8b2f991ffec4] for p in vs) if P[0x63ad8b2f991ffec4] else max(ss) + 2
    if b > 0:   # (+s downhill)
        ax, b, a = -ax, -b, a
        s_up, s_dn = -s_dn, -s_up
        S = lambda p, S0=S: -S0(p)
    tpole = [Tt(p) for vs in poles for p in vs]
    tc = (max(tpole) + min(tpole)) / 2
    hw = (max(tpole) - min(tpole)) / 2 - 0.05
    X = Vector((float(ax[0]), float(ax[1]), float(b))).normalized()
    Y = Vector((-float(ax[1]), float(ax[0]), 0.0)).normalized()
    Z = X.cross(Y)
    if Z.z < 0:
        Y, Z = -Y, -Z
    org2 = np.array(c[:2]) + ax * s_up + np.array([-ax[1], ax[0]]) * tc
    O = Vector((float(org2[0]), float(org2[1]), float(a + b * (s_up if b <= 0 else s_up))))
    O.z = float(np.polyval([b, a], s_up)) if True else O.z
    L = (s_dn - s_up) * math.sqrt(1 + b * b)
    Pw = lambda x, y, z: O + X * x + Y * y + Z * z

    def med(k, sl=None):
        t = tex_of(k)[..., :3]
        t = t[sl] if sl is not None else t
        return srgb2lin(np.median(t.reshape(-1, 3), 0))
    red = med(0xbf48d77a5c9392c4, (slice(10, 30), slice(4, 12)))
    gold = np.array([0.55, 0.36, 0.08])
    brass = srgb2lin(np.median(tex_of(0xe68f54a0b9b36b64)[..., :3].reshape(-1, 3), 0)) * 1.4
    timber = med(0x63ad8b2f991ffec4)
    glass = med(0xa811d7c45f0ca659)
    door = med(0x1dc520157b154ac9)
    me = bpy.data.meshes.new(name)
    mats = [paint(f'of_cc_red', red, 0.35), paint('of_cc_cream', np.array([0.42, 0.36, 0.22]), 0.4),
            flat_material('of_cc_gold', tuple(gold), 0.3, 0.9), flat_material('of_cc_brass', tuple(float(x) for x in np.clip(brass, 0, 1)), 0.3, 0.7),
            paint('of_cc_timber', timber, 0.6), flat_material('of_cc_glass', tuple(float(x) * 0.25 for x in glass), 0.05, 0.2, (1.0, 0.72, 0.42), 1.4),
            flat_material('of_cc_iron', (0.025, 0.022, 0.02), 0.5, 0.6), flat_material('of_cc_lamp', (1, 0.9, 0.7), 0.2, 0.0, (1.0, 0.85, 0.6), 18.0),
            paint('of_cc_roof', np.array([0.5, 0.48, 0.42]), 0.55), art_material('of_cc_frieze', original_art(0xbf48d77a5c9392c4, tex_of(0xbf48d77a5c9392c4)), 0.45, 0.0),
            paint('of_cc_door', door, 0.35)]
    for m in mats:
        me.materials.append(m)
    RED, CREAM, GOLD, BRASS, TIMBER, GLASSM, IRON, LAMP, ROOF, FRIEZE, DOORM = range(11)
    vs, fs, uvf = [], [], {}

    def bx(x0, x1, y0, y1, z0, z1, mi):
        _add_box(vs, fs, Pw((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2), X * ((x1 - x0) / 2), Y * ((y1 - y0) / 2), Z * ((z1 - z0) / 2), mi)

    def cyl(p0, p1, r, mi, seg=10):
        _add_cyl(vs, fs, p0, p1, r, mi, seg)

    def quad_uv(pts, mi, uv):
        k0 = len(vs)
        vs.extend(pts)
        uvf[len(fs)] = uv
        fs.append((tuple(range(k0, k0 + 4)), mi))
    Hb, Hw, Hl, Hr = 1.0, 2.75, 3.0, 3.15    # dash top, window head, letterboard top, roof
    xa, xb = 0.27 * L, 0.73 * L              # the closed saloon between its bulkheads
    # running gear: the underframe, two trucks, their wheels
    bx(0.1, L - 0.1, -hw + 0.1, hw - 0.1, -0.4, 0.0, IRON)
    for xt in (0.22 * L, 0.78 * L):
        bx(xt - 0.9, xt + 0.9, -hw + 0.35, hw - 0.35, -0.85, -0.4, IRON)
        for dx in (-0.55, 0.55):
            for sy in (-1, 1):
                cyl(Pw(xt + dx, sy * (hw - 0.45), -0.72), Pw(xt + dx, sy * (hw - 0.25), -0.72), 0.3, IRON, 14)
    # the running boards and their brackets
    for sy in (-1, 1):
        bx(0.15, L - 0.15, sy * hw - (0.0 if sy > 0 else 0.42) + (0.0 if sy < 0 else 0.0), sy * hw + (0.42 if sy > 0 else 0.0), -0.32, -0.25, TIMBER)
        for i in range(7):
            x = 0.4 + (L - 0.8) * i / 6
            bx(x - 0.04, x + 0.04, min(sy * hw, sy * (hw + 0.4)), max(sy * hw, sy * (hw + 0.4)), -0.42, -0.32, IRON)
    # the body: red dash panels with a gold line inset, the cream belt rail, the floor's edge
    for sy in (-1, 1):
        y0, y1 = (hw - 0.06, hw) if sy > 0 else (-hw, -hw + 0.06)
        bx(0.0, L, y0, y1, 0.0, Hb, RED)
        yo = y1 + 0.004 if sy > 0 else y0 - 0.004
        for x0_, x1_ in ((0.12, xa - 0.12), (xa + 0.12, xb - 0.12), (xb + 0.12, L - 0.12)):
            for z_ in (0.15, Hb - 0.15):
                bx(x0_, x1_, min(yo, yo + sy * 0.01), max(yo, yo + sy * 0.01), z_ - 0.015, z_ + 0.015, GOLD)
            for xx in (x0_, x1_):
                bx(xx - 0.015, xx + 0.015, min(yo, yo + sy * 0.01), max(yo, yo + sy * 0.01), 0.15, Hb - 0.15, GOLD)
        bx(0.0, L, min(y0, y1 + sy * 0.05), max(y1, y0 + sy * 0.05), Hb, Hb + 0.12, CREAM)
    for x0_, x1_ in ((0.0, 0.06), (L - 0.06, L)):   # the end dashes, a headlamp on each
        bx(x0_, x1_, -hw, hw, 0.0, Hb, RED)
        bx(x0_ - 0.03, x1_ + 0.03, -hw, hw, Hb, Hb + 0.12, CREAM)
        xe = x0_ - 0.06 if x0_ < 1 else x1_ + 0.06
        cyl(Pw(xe, 0, 0.75), Pw(xe + (0.06 if x0_ > 1 else -0.06), 0, 0.75), 0.13, LAMP, 14)
        cyl(Pw((x0_ + x1_) / 2, 0, 0.75), Pw(xe, 0, 0.75), 0.15, BRASS, 14)
    bx(0.0, L, -hw, hw, -0.02, 0.06, TIMBER)   # the floor
    # the saloon: window posts (cream) and lit glazing between, the letterboard over them in red with a gold line
    npost = max(4, int(round((xb - xa) / 0.78)))
    for sy in (-1, 1):
        yg = sy * (hw - 0.1)
        bx(xa, xb, yg - 0.015, yg + 0.015, Hb + 0.12, Hw, GLASSM)
        for i in range(npost + 1):
            x = xa + (xb - xa) * i / npost
            bx(x - 0.07, x + 0.07, min(sy * hw, sy * (hw - 0.14)), max(sy * hw, sy * (hw - 0.14)), Hb + 0.12, Hw, CREAM)
        bx(xa, xb, min(sy * hw, sy * (hw - 0.12)), max(sy * hw, sy * (hw - 0.12)), (Hb + Hw) / 2 + 0.25, (Hb + Hw) / 2 + 0.3, CREAM)
        bx(0.0, L, min(sy * hw, sy * (hw - 0.1)), max(sy * hw, sy * (hw - 0.1)), Hw, Hl, RED)
        yo = sy * (hw + 0.004)
        bx(0.1, L - 0.1, min(yo, yo + sy * 0.01), max(yo, yo + sy * 0.01), (Hw + Hl) / 2 - 0.015, (Hw + Hl) / 2 + 0.015, GOLD)
    # the bulkheads: a timber door with its brass-framed glazed panel in the middle, glazing each side
    for xx in (xa, xb):
        bx(xx - 0.05, xx + 0.05, -hw, -0.55, Hb, Hw, CREAM)
        bx(xx - 0.05, xx + 0.05, 0.55, hw, Hb, Hw, CREAM)
        for y0, y1 in ((-hw + 0.15, -0.65), (0.65, hw - 0.15)):
            bx(xx - 0.06, xx + 0.06, y0, y1, Hb + 0.35, Hw - 0.25, GLASSM)
        bx(xx - 0.035, xx + 0.035, -0.55, 0.55, 0.06, Hw, DOORM)
        bx(xx - 0.05, xx + 0.05, -0.38, 0.38, 1.35, Hw - 0.3, GLASSM)
        for y_ in (-0.4, 0.4):
            bx(xx - 0.06, xx + 0.06, y_ - 0.025, y_ + 0.025, 1.3, Hw - 0.25, BRASS)
        bx(xx - 0.06, xx + 0.06, -0.42, 0.42, 1.3, 1.34, BRASS)
        bx(xx - 0.06, xx + 0.06, -0.42, 0.42, Hw - 0.29, Hw - 0.25, BRASS)
        bx(xx - 0.05, xx + 0.05, -hw, hw, Hw, Hl, RED)
    # the open ends: the outward-facing bench down the middle, the brass grab poles along the sides, corner posts
    for x0_, x1_ in ((0.1, xa - 0.1), (xb + 0.1, L - 0.1)):
        bx(x0_, x1_, -0.32, 0.32, 0.06, 0.5, TIMBER)
        bx(x0_, x1_, -0.36, 0.36, 0.5, 0.56, TIMBER)
        bx(x0_, x1_, -0.05, 0.05, 0.56, 1.25, TIMBER)
        k = max(2, int(round((x1_ - x0_) / 0.55)))
        for i in range(k + 1):
            x = x0_ + (x1_ - x0_) * i / k
            for sy in (-1, 1):
                cyl(Pw(x, sy * (hw - 0.04), Hb + 0.12), Pw(x, sy * (hw - 0.04), Hw), 0.025, BRASS, 8)
        for sy in (-1, 1):
            for xx in (x0_ - 0.06, x1_ + 0.06):
                bx(xx - 0.06, xx + 0.06, sy * (hw - 0.06) - 0.06, sy * (hw - 0.06) + 0.06, Hb, Hw, CREAM)
    # the roof: a low arch (three slabs), overhanging, the clerestory along the saloon with its frieze of small arched lights (the
    # original's own frieze art), a cap
    rw = hw + 0.18
    bx(-0.25, L + 0.25, -rw * 0.45, rw * 0.45, Hl, Hr + 0.1, ROOF)
    for sy in (-1, 1):
        y0, y1 = sorted((sy * rw * 0.45, sy * rw))
        bx(-0.2, L + 0.2, y0, y1, Hl, Hr, ROOF)
    xc0, xc1, cw_, ch_ = 0.12 * L, 0.88 * L, 0.75, 0.55
    th = tex_of(0xbf48d77a5c9392c4).shape
    rep = max(1, int(round((xc1 - xc0) / (ch_ * th[1] / th[0] * 2.0))))
    for sy in (-1, 1):
        yy = sy * cw_
        pts = [Pw(xc0, yy, Hr + 0.1), Pw(xc1, yy, Hr + 0.1), Pw(xc1, yy, Hr + 0.1 + ch_), Pw(xc0, yy, Hr + 0.1 + ch_)]
        if sy < 0:
            pts = [pts[1], pts[0], pts[3], pts[2]]
        quad_uv(pts, FRIEZE, [(0, 0), (rep, 0), (rep, 1), (0, 1)] if sy > 0 else [(rep, 0), (0, 0), (0, 1), (rep, 1)])
    bx(xc0, xc1, -cw_ + 0.01, cw_ - 0.01, Hr + 0.1, Hr + 0.1 + ch_, ROOF)
    bx(xc0 - 0.15, xc1 + 0.15, -cw_ - 0.12, cw_ + 0.12, Hr + 0.1 + ch_, Hr + 0.22 + ch_, ROOF)
    me.from_pydata([tuple(v) for v in vs], [], [f for f, _ in fs])
    for p, (f, mi) in zip(me.polygons, fs):
        p.material_index = mi
    ul = me.uv_layers.new(name='UVMap')
    for fi, uv in uvf.items():
        p = me.polygons[fi]
        for li, (u_, v__) in zip(p.loop_indices, uv):
            ul.data[li].uv = (u_, v__)
    me.update()
    print('CABLECAR', name, 'length %.1f m, width %.1f m, slope %.1f deg' % (L, 2 * hw, math.degrees(math.atan(abs(b)))))
    return me
