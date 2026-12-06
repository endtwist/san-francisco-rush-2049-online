"""Physically based procedural materials (Cycles) for the hand-built objects, with each material's bake recipe for the GLB.

Texture coordinates: Object space in metres (the objects are built at identity in the scene frame). Walls read (x + y, z): the
same pattern on every vertical face; horizontal faces read (x, y). Each material records:
  m['bake_tile']   the tile size in metres the export bakes it at (None: a constant colour, no texture)
  m['gltf']        constant glTF parameters (roughness, metallic, alpha, emissive)"""
import bpy


def srgb(c):
    return tuple(((v / 255.0 + 0.055) / 1.055) ** 2.4 if v / 255.0 > 0.04045 else v / 255.0 / 12.92 for v in c)


def kelvin(k):
    """approximate linear RGB of a black body (2000-6500 K), normalised to max 1"""
    import math
    t = k / 100.0
    r = 255.0 if t <= 66 else 329.698727446 * ((t - 60) ** -0.1332047592)
    g = 99.4708025861 * math.log(t) - 161.1195681661 if t <= 66 else 288.1221695283 * ((t - 60) ** -0.0755148492)
    b = 255.0 if t >= 66 else (0.0 if t <= 19 else 138.5177312231 * math.log(t - 10) - 305.0447927307)
    c = srgb(tuple(max(0, min(255, v)) for v in (r, g, b)))
    m = max(c)
    return tuple(v / m for v in c)


class NB:
    """a tiny node-graph builder"""
    def __init__(self, name):
        self.m = bpy.data.materials.new(name)
        self.m.use_nodes = True
        self.nt = self.m.node_tree
        self.nt.nodes.clear()
        self.out = self.n('ShaderNodeOutputMaterial')
        self.bsdf = self.n('ShaderNodeBsdfPrincipled')
        self.l(self.bsdf, 0, self.out, 'Surface')

    def n(self, t, **kw):
        nd = self.nt.nodes.new(t)
        for k, v in kw.items():
            if k in nd.inputs:
                nd.inputs[k].default_value = v
            else:
                setattr(nd, k, v)
        return nd

    def l(self, a, ao, b, bi):
        self.nt.links.new(a.outputs[ao], b.inputs[bi])

    def wallco(self):
        """(x + y, z, 0) for vertical faces, (x, y, 0) for horizontal ones: the planar coordinates every material reads"""
        tc = self.n('ShaderNodeTexCoord')
        sep = self.n('ShaderNodeSeparateXYZ')
        self.l(tc, 'Object', sep, 0)
        nrm = self.n('ShaderNodeSeparateXYZ')
        self.l(tc, 'Normal', nrm, 0)
        add = self.n('ShaderNodeMath', operation='ADD')
        self.l(sep, 'X', add, 0)
        self.l(sep, 'Y', add, 1)
        absz = self.n('ShaderNodeMath', operation='ABSOLUTE')
        self.l(nrm, 'Z', absz, 0)
        horiz = self.n('ShaderNodeMath', operation='GREATER_THAN')
        self.l(absz, 0, horiz, 0)
        horiz.inputs[1].default_value = 0.7
        mu = self.n('ShaderNodeMix', data_type='FLOAT')
        self.l(horiz, 0, mu, 'Factor')
        self.l(add, 0, mu, 'A')
        self.l(sep, 'X', mu, 'B')
        mv = self.n('ShaderNodeMix', data_type='FLOAT')
        self.l(horiz, 0, mv, 'Factor')
        self.l(sep, 'Z', mv, 'A')
        self.l(sep, 'Y', mv, 'B')
        comb = self.n('ShaderNodeCombineXYZ')
        self.l(mu, 'Result', comb, 'X')
        self.l(mv, 'Result', comb, 'Y')
        self.co = comb
        self.sepz = sep
        return comb

    def noise(self, scale, detail=6.0, rough=0.6, co=None, dist=0.0):
        nz = self.n('ShaderNodeTexNoise', noise_dimensions='2D')
        nz.inputs['Scale'].default_value = scale
        nz.inputs['Detail'].default_value = detail
        nz.inputs['Roughness'].default_value = rough
        if 'Distortion' in nz.inputs:
            nz.inputs['Distortion'].default_value = dist
        self.l(co or self.co, 0, nz, 'Vector')
        return nz

    def ramp(self, src, so, stops):
        r = self.n('ShaderNodeValToRGB')
        self.l(src, so, r, 'Fac')
        el = r.color_ramp.elements
        while len(el) > len(stops):
            el.remove(el[-1])
        while len(el) < len(stops):
            el.new(0.5)
        for e, (p, c) in zip(el, stops):
            e.position = p
            e.color = tuple(c) + (1.0,) if len(c) == 3 else c
        return r

    def mul(self, a, ao, b, bo, blend='MULTIPLY', fac=1.0):
        mx = self.n('ShaderNodeMix', data_type='RGBA', blend_type=blend)
        mx.inputs['Factor'].default_value = fac
        self.l(a, ao, mx, 'A')
        self.l(b, bo, mx, 'B')
        return mx

    def streaks(self, strength):
        """weather: vertical rain streaks and a darker, wetter band toward the foot (0..1 multiplier as a colour)"""
        stretch = self.n('ShaderNodeMapping')
        stretch.inputs['Scale'].default_value = (3.0, 0.12, 1.0)
        self.l(self.co, 0, stretch, 'Vector')
        nz = self.noise(2.5, 4.0, 0.55, co=stretch)
        r = self.ramp(nz, 'Fac', [(0.35, (1.0, 1.0, 1.0)), (0.75, (1.0 - strength,) * 3)])
        return r

    def bump(self, height_src, hs, strength, dist=0.02):
        b = self.n('ShaderNodeBump')
        b.inputs['Strength'].default_value = strength
        b.inputs['Distance'].default_value = dist
        self.l(height_src, hs, b, 'Height')
        self.l(b, 'Normal', self.bsdf, 'Normal')
        return b


def _set(m, tile, rough, metal=0.0, alpha=1.0, emissive=(0, 0, 0), emissive_strength=0.0, base=None):
    m['bake_tile'] = tile if tile else 0.0
    m['gltf'] = {'roughness': rough, 'metallic': metal, 'alpha': alpha, 'emissive': list(emissive),
                 'emissive_strength': emissive_strength, 'base': list(base) if base else None}


def brick(name, c_brick, c_mortar, wet=0.35, grime=0.35, var=0.22, mottle=0.0):
    """running-bond common brick (215 x 65 mm, 10 mm joints), colour-varied (+-var brick to brick), struck mortar, rain
    streaks, optional large-scale mottling (+-mottle: weathered patches, soot); wet at night"""
    b = NB(name)
    b.wallco()
    br = b.n('ShaderNodeTexBrick', offset=0.5, offset_frequency=2, squash=1.0, squash_frequency=2)
    br.inputs['Scale'].default_value = 1.0
    br.inputs['Mortar Size'].default_value = 0.010
    br.inputs['Mortar Smooth'].default_value = 0.15
    br.inputs['Bias'].default_value = 0.0
    br.inputs['Brick Width'].default_value = 0.225
    br.inputs['Row Height'].default_value = 0.075
    lo = tuple(v * (1 - var) for v in c_brick)
    hi = tuple(min(1, v * (1 + var)) for v in c_brick)
    br.inputs['Color1'].default_value = lo + (1,)
    br.inputs['Color2'].default_value = hi + (1,)
    br.inputs['Mortar'].default_value = tuple(c_mortar) + (1,)
    b.l(b.co, 0, br, 'Vector')
    speck = b.noise(40.0, 8.0, 0.7)
    sp = b.ramp(speck, 'Fac', [(0.3, (0.85, 0.85, 0.85)), (0.7, (1.1, 1.1, 1.1))])
    c1 = b.mul(br, 'Color', sp, 'Color')
    st = b.streaks(grime)
    c2 = b.mul(c1, 'Result', st, 'Color')
    if mottle:
        big = b.noise(0.8, 4.0, 0.6)
        mt = b.ramp(big, 'Fac', [(0.3, (1 - mottle,) * 3), (0.7, (1 + mottle * 0.5,) * 3)])
        c2 = b.mul(c2, 'Result', mt, 'Color')
    b.l(c2, 'Result', b.bsdf, 'Base Color')
    rough = b.ramp(br, 'Fac', [(0.0, (0.55 - wet * 0.3,) * 3), (1.0, (0.92 - wet * 0.3,) * 3)])
    b.l(rough, 'Color', b.bsdf, 'Roughness')
    b.bump(br, 'Fac', 0.35, 0.01)
    _set(b.m, 2.25, 0.8 - wet * 0.3, base=c_brick)
    return b.m


def stone(name, c, rust_course=0.0, wet=0.3, grime=0.4, scale=3.0):
    """cast stone / sandstone: fine grain, soft mottling, weather streaks; optional rusticated courses (joint every rust_course m)"""
    b = NB(name)
    b.wallco()
    nz = b.noise(scale, 8.0, 0.65)
    mott = b.ramp(nz, 'Fac', [(0.3, tuple(v * 0.82 for v in c)), (0.7, tuple(min(1, v * 1.12) for v in c))])
    grain = b.noise(90.0, 4.0, 0.8)
    gr = b.ramp(grain, 'Fac', [(0.3, (0.9,) * 3), (0.7, (1.06,) * 3)])
    c1 = b.mul(mott, 'Color', gr, 'Color')
    st = b.streaks(grime)
    c2 = b.mul(c1, 'Result', st, 'Color')
    col_out, height = c2, None
    if rust_course:
        # horizontal V-joints every rust_course metres (rusticated base)
        div = b.n('ShaderNodeMath', operation='DIVIDE')
        b.l(b.co, 0, div, 0) if False else None
        sepco = b.n('ShaderNodeSeparateXYZ')
        b.l(b.co, 0, sepco, 0)
        b.l(sepco, 'Y', div, 0)
        div.inputs[1].default_value = rust_course
        fr = b.n('ShaderNodeMath', operation='FRACT')
        b.l(div, 0, fr, 0)
        tri = b.n('ShaderNodeMath', operation='PINGPONG')
        b.l(fr, 0, tri, 0)
        tri.inputs[1].default_value = 0.5
        joint = b.n('ShaderNodeMapRange')
        b.l(tri, 0, joint, 'Value')
        joint.inputs['From Min'].default_value = 0.0
        joint.inputs['From Max'].default_value = 0.04
        dark = b.ramp(joint, 'Result', [(0.0, (0.45,) * 3), (1.0, (1.0,) * 3)])
        col_out = b.mul(c2, 'Result', dark, 'Color')
        height = joint
    b.l(col_out, 'Result', b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.78 - wet * 0.3
    if height is not None:
        b.bump(height, 'Result', 0.6, 0.02)
    else:
        b.bump(grain, 'Fac', 0.15, 0.005)
    _set(b.m, 2.0 if not rust_course else rust_course * 4, 0.78 - wet * 0.3, base=c)
    return b.m


def paint(name, c, rough=0.45, grime=0.35, chips=0.0, under=(0.05, 0.05, 0.05), metal=False, var=0.09, dirt=0.0):
    """painted sheet metal or timber: satin paint (+-var mottling), rain streaks, optional dirt in fine blotches (+-dirt) and
    chips showing the substrate"""
    b = NB(name)
    b.wallco()
    nz = b.noise(6.0, 6.0, 0.6)
    base = b.ramp(nz, 'Fac', [(0.3, tuple(v * (1 - var) for v in c)), (0.7, tuple(min(1, v * (1 + var * 0.9)) for v in c))])
    st = b.streaks(grime)
    col = b.mul(base, 'Color', st, 'Color')
    if dirt:
        dn = b.noise(28.0, 8.0, 0.75)
        dm = b.ramp(dn, 'Fac', [(0.35, (1 - dirt,) * 3), (0.65, (1.0,) * 3)])
        col = b.mul(col, 'Result', dm, 'Color')
    out = col
    if chips:
        cn = b.noise(18.0, 10.0, 0.75)
        mask = b.ramp(cn, 'Fac', [(1.0 - chips - 0.02, (0, 0, 0)), (1.0 - chips, (1, 1, 1))])
        mx = b.n('ShaderNodeMix', data_type='RGBA')
        b.l(mask, 'Color', mx, 'Factor')
        b.l(col, 'Result', mx, 'A')
        mx.inputs['B'].default_value = tuple(under) + (1,)
        out = mx
    b.l(out, 'Result', b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = rough
    if metal:
        b.bsdf.inputs['Metallic'].default_value = 0.0   # painted: dielectric
    b.bump(nz, 'Fac', 0.05, 0.003)
    _set(b.m, 1.5, rough, base=c)
    return b.m


def steel(name, c=(0.012, 0.012, 0.013), rust=0.25):
    """black-painted steel with rust bleeding at edges and fixings"""
    b = NB(name)
    b.wallco()
    nz = b.noise(9.0, 8.0, 0.7)
    rmask = b.ramp(nz, 'Fac', [(1.0 - rust - 0.05, (0, 0, 0)), (1.0 - rust + 0.1, (1, 1, 1))])
    mx = b.n('ShaderNodeMix', data_type='RGBA')
    b.l(rmask, 'Color', mx, 'Factor')
    mx.inputs['A'].default_value = tuple(c) + (1,)
    mx.inputs['B'].default_value = (0.09, 0.035, 0.012, 1)
    b.l(mx, 'Result', b.bsdf, 'Base Color')
    rr = b.ramp(rmask, 'Color', [(0.0, (0.4,) * 3), (1.0, (0.85,) * 3)])
    b.l(rr, 'Color', b.bsdf, 'Roughness')
    b.bump(nz, 'Fac', 0.1, 0.002)
    _set(b.m, 1.0, 0.5, base=c)
    return b.m


def glass(name, tint=(0.9, 0.92, 0.9), spec_level=None, ior=1.5):
    """clear glass with a faint dirt film. spec_level < 0.5 and an ior near 1 damp the reflection (the transmission lobe's
    Fresnel follows the IOR, not the specular level): old, dull panes that read dark at night instead of mirroring the sky"""
    b = NB(name)
    b.bsdf.inputs['Base Color'].default_value = tuple(tint) + (1,)
    b.bsdf.inputs['Roughness'].default_value = 0.02
    if spec_level is not None and 'Specular IOR Level' in b.bsdf.inputs:
        b.bsdf.inputs['Specular IOR Level'].default_value = spec_level
    b.bsdf.inputs['IOR'].default_value = ior
    b.bsdf.inputs['Transmission Weight'].default_value = 1.0
    nz = b.n('ShaderNodeTexNoise')
    nz.inputs['Scale'].default_value = 30.0
    rr = b.ramp(nz, 'Fac', [(0.5, (0.0,) * 3), (0.9, (0.04,) * 3)])   # a faint dirt film
    b.l(rr, 'Color', b.bsdf, 'Roughness')
    _set(b.m, None, 0.05, alpha=0.18, base=(0.02, 0.025, 0.025))
    b.m.blend_method = 'BLEND' if hasattr(b.m, 'blend_method') else None
    return b.m


def plain(name, c, rough=0.8, emit=None, emit_strength=0.0, sheen=0.0):
    b = NB(name)
    b.bsdf.inputs['Base Color'].default_value = tuple(c) + (1,)
    b.bsdf.inputs['Roughness'].default_value = rough
    if sheen and 'Sheen Weight' in b.bsdf.inputs:
        b.bsdf.inputs['Sheen Weight'].default_value = sheen
    if emit:
        b.bsdf.inputs['Emission Color'].default_value = tuple(emit) + (1,)
        b.bsdf.inputs['Emission Strength'].default_value = emit_strength
    _set(b.m, None, rough, emissive=emit or (0, 0, 0), emissive_strength=emit_strength, base=c)
    return b.m


def room_wall(name, paper, light, strength):
    """a lit room's back wall: wallpaper with a soft lamp falloff, self-lit (the lamp's light on it) so it reads from the street"""
    b = NB(name)
    b.wallco()
    wave = b.n('ShaderNodeTexWave', wave_type='BANDS', bands_direction='X')
    wave.inputs['Scale'].default_value = 9.0
    wave.inputs['Distortion'].default_value = 0.5
    b.l(b.co, 0, wave, 'Vector')
    pat = b.ramp(wave, 'Fac', [(0.0, tuple(v * 0.85 for v in paper)), (1.0, tuple(paper))])
    b.l(pat, 'Color', b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.85
    if strength:
        b.bsdf.inputs['Emission Color'].default_value = tuple(light) + (1,)
        b.l(pat, 'Color', b.bsdf, 'Emission Color')
        b.bsdf.inputs['Emission Strength'].default_value = strength
    _set(b.m, None, 0.85, emissive=tuple(p * l for p, l in zip(paper, light)) if strength else (0, 0, 0),
         emissive_strength=strength, base=paper)
    return b.m


def blind(name, c, light, strength):
    """a lowered venetian blind lit from the room behind: horizontal slats, the lamp glowing through"""
    b = NB(name)
    b.wallco()
    wave = b.n('ShaderNodeTexWave', wave_type='BANDS', bands_direction='Y')
    wave.inputs['Scale'].default_value = 1.0 / 0.025 / 6.283 * 6.283
    b.l(b.co, 0, wave, 'Vector')
    sl = b.ramp(wave, 'Fac', [(0.15, tuple(v * 0.45 for v in c)), (0.5, tuple(c))])
    b.l(sl, 'Color', b.bsdf, 'Base Color')
    b.l(sl, 'Color', b.bsdf, 'Emission Color')
    b.bsdf.inputs['Emission Strength'].default_value = strength
    b.bsdf.inputs['Roughness'].default_value = 0.6
    _set(b.m, 0.5, 0.6, emissive=tuple(v * l for v, l in zip(c, light)), emissive_strength=strength, base=c)
    return b.m


def curtain(name, c, strength=0.0):
    """gathered fabric: vertical folds, faintly glowing when the room behind is lit"""
    b = NB(name)
    b.wallco()
    wave = b.n('ShaderNodeTexWave', wave_type='BANDS', bands_direction='X')
    wave.inputs['Scale'].default_value = 12.0
    wave.inputs['Distortion'].default_value = 1.5
    b.l(b.co, 0, wave, 'Vector')
    f = b.ramp(wave, 'Fac', [(0.0, tuple(v * 0.55 for v in c)), (1.0, tuple(c))])
    b.l(f, 'Color', b.bsdf, 'Base Color')
    if 'Sheen Weight' in b.bsdf.inputs:
        b.bsdf.inputs['Sheen Weight'].default_value = 0.5
    b.bsdf.inputs['Roughness'].default_value = 0.9
    if strength:
        b.l(f, 'Color', b.bsdf, 'Emission Color')
        b.bsdf.inputs['Emission Strength'].default_value = strength
    b.bump(wave, 'Fac', 0.4, 0.02)
    _set(b.m, 1.0, 0.9, emissive=c if strength else (0, 0, 0), emissive_strength=strength, base=c)
    return b.m


def roof(name):
    b = NB(name)
    b.wallco()
    nz = b.noise(25.0, 8.0, 0.75)
    r = b.ramp(nz, 'Fac', [(0.3, (0.018, 0.018, 0.02)), (0.7, (0.05, 0.048, 0.045))])
    b.l(r, 'Color', b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.6
    b.bump(nz, 'Fac', 0.3, 0.01)
    _set(b.m, 2.0, 0.6, base=(0.03, 0.03, 0.03))
    return b.m
