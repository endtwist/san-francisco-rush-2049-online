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
        self.tile = None    # a world-tiled material's repeat (m): its noise is made periodic on it (noise())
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

    def noise(self, scale, detail=6.0, rough=0.6, co=None, dist=0.0, stretch=(1.0, 1.0)):
        """noise over the wall coordinates (scaled by stretch along u and v). On a world-tiled material (self.tile) it is
        periodic on the tile: (u, v) wrapped onto a torus in 4D -- (Ru cos, Ru sin) of 2 pi u / T and (Rv cos, Rv sin) of
        2 pi v / T -- so the baked tile repeats with no seam (plain 2D noise left a line at every tile edge on a blank wall)"""
        import math
        if self.tile and co is None:
            T = self.tile
            nz = self.n('ShaderNodeTexNoise', noise_dimensions='4D')
            sep = self.n('ShaderNodeSeparateXYZ')
            self.l(self.co, 0, sep, 0)
            comb = self.n('ShaderNodeCombineXYZ')
            outs = []
            for axis, k in (('X', stretch[0]), ('Y', stretch[1])):
                ang = self.n('ShaderNodeMath', operation='MULTIPLY')
                self.l(sep, axis, ang, 0)
                ang.inputs[1].default_value = 2 * math.pi / T
                R = scale * k * T / (2 * math.pi)
                for op in ('COSINE', 'SINE'):
                    f = self.n('ShaderNodeMath', operation=op)
                    self.l(ang, 0, f, 0)
                    r = self.n('ShaderNodeMath', operation='MULTIPLY')
                    self.l(f, 0, r, 0)
                    r.inputs[1].default_value = R
                    outs.append(r)
            for r, inp in zip(outs[:3], ('X', 'Y', 'Z')):
                self.l(r, 0, comb, inp)
            self.l(comb, 0, nz, 'Vector')
            self.l(outs[3], 0, nz, 'W')
            nz.inputs['Scale'].default_value = 1.0
        else:
            nz = self.n('ShaderNodeTexNoise', noise_dimensions='2D')
            nz.inputs['Scale'].default_value = scale
            src = co or self.co
            if stretch != (1.0, 1.0):
                mp = self.n('ShaderNodeMapping')
                mp.inputs['Scale'].default_value = (stretch[0], stretch[1], 1.0)
                self.l(src, 0, mp, 'Vector')
                src = mp
            self.l(src, 0, nz, 'Vector')
        nz.inputs['Detail'].default_value = detail
        nz.inputs['Roughness'].default_value = rough
        if 'Distortion' in nz.inputs:
            nz.inputs['Distortion'].default_value = dist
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
        """weather: vertical rain streaks (a 0..1 multiplier, output 'Result'). They come in patches (a large-scale mask) at
        irregular widths (distorted noise), so a big blank wall does not read as a regular vertical stripe pattern from a
        distance (B133 v3's party wall did: a streak every 13 cm at full strength everywhere, a corduroy at 20-30 m)"""
        nz = self.noise(2.0, 5.0, 0.6, dist=0.6, stretch=(1.6, 0.10))
        line = self.ramp(nz, 'Fac', [(0.45, (0.0,) * 3), (0.78, (1.0,) * 3)])
        patch = self.noise(0.35, 2.0, 0.5)
        pm = self.ramp(patch, 'Fac', [(0.42, (0.0,) * 3), (0.62, (1.0,) * 3)])
        amt = self.mul(line, 'Color', pm, 'Color')
        r = self.n('ShaderNodeMix', data_type='RGBA')
        self.l(amt, 'Result', r, 'Factor')
        r.inputs['A'].default_value = (1.0, 1.0, 1.0, 1.0)
        r.inputs['B'].default_value = (1.0 - strength * 0.7,) * 3 + (1.0,)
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


def brick(name, c_brick, c_mortar, wet=0.35, grime=0.35, var=0.22, mottle=0.0, spec=None):
    """running-bond common brick (215 x 65 mm, 10 mm joints), colour-varied (+-var brick to brick), struck mortar, rain
    streaks, optional large-scale mottling (+-mottle: weathered patches, soot); wet at night. spec: the specular level
    (Principled 'Specular IOR Level', 0.5 default): a dry, matte brick reflects less of the night sky's blue"""
    b = NB(name)
    b.tile = 4.5
    b.wallco()
    br = b.n('ShaderNodeTexBrick', offset=0.5, offset_frequency=2, squash=1.0, squash_frequency=2)
    br.inputs['Scale'].default_value = 1.0
    br.inputs['Mortar Size'].default_value = 0.010
    br.inputs['Mortar Smooth'].default_value = 0.4      # a soft joint edge: the mips no longer beat against it (moire)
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
    c2 = b.mul(c1, 'Result', st, 'Result')
    if mottle:
        big = b.noise(0.8, 4.0, 0.6)
        mt = b.ramp(big, 'Fac', [(0.3, (1 - mottle,) * 3), (0.7, (1 + mottle * 0.5,) * 3)])
        c2 = b.mul(c2, 'Result', mt, 'Color')
    b.l(c2, 'Result', b.bsdf, 'Base Color')
    rough = b.ramp(br, 'Fac', [(0.0, (0.55 - wet * 0.3,) * 3), (1.0, (0.92 - wet * 0.3,) * 3)])
    b.l(rough, 'Color', b.bsdf, 'Roughness')
    b.bump(br, 'Fac', 0.22, 0.01)
    if spec is not None and 'Specular IOR Level' in b.bsdf.inputs:
        b.bsdf.inputs['Specular IOR Level'].default_value = spec
    _set(b.m, 4.5, 0.8 - wet * 0.3, base=c_brick)   # 20 bricks x 60 courses: a 4.5 m repeat, so a blank wall shows no 2 m beat
    return b.m


def stone(name, c, rust_course=0.0, wet=0.3, grime=0.4, scale=3.0):
    """cast stone / sandstone: fine grain, soft mottling, weather streaks; optional rusticated courses (joint every rust_course m)"""
    b = NB(name)
    b.tile = 2.0 if not rust_course else rust_course * 4
    b.wallco()
    nz = b.noise(scale, 8.0, 0.65)
    mott = b.ramp(nz, 'Fac', [(0.3, tuple(v * 0.82 for v in c)), (0.7, tuple(min(1, v * 1.12) for v in c))])
    grain = b.noise(90.0, 4.0, 0.8)
    gr = b.ramp(grain, 'Fac', [(0.3, (0.9,) * 3), (0.7, (1.06,) * 3)])
    c1 = b.mul(mott, 'Color', gr, 'Color')
    st = b.streaks(grime)
    c2 = b.mul(c1, 'Result', st, 'Result')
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
    b.tile = 1.5
    b.wallco()
    nz = b.noise(6.0, 6.0, 0.6)
    base = b.ramp(nz, 'Fac', [(0.3, tuple(v * (1 - var) for v in c)), (0.7, tuple(min(1, v * (1 + var * 0.9)) for v in c))])
    st = b.streaks(grime)
    col = b.mul(base, 'Color', st, 'Result')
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
    b.tile = 1.0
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
    sl0 = b.ramp(wave, 'Fac', [(0.15, tuple(v * 0.45 for v in c)), (0.5, tuple(c))])
    weave = b.noise(1.0, 1.0, 0.5, stretch=(300.0, 40.0))      # the slats' fabric-tape grain
    wv = b.ramp(weave, 'Fac', [(0.35, (0.88,) * 3), (0.65, (1.0,) * 3)])
    sl = b.mul(sl0, 'Color', wv, 'Color')
    b.l(sl, 'Result', b.bsdf, 'Base Color')
    lt = b.n('ShaderNodeRGB')
    lt.name = 'LampTint'
    lt.outputs[0].default_value = tuple(light) + (1,)
    lc = b.mul(sl, 'Result', lt, 0)
    b.l(lc, 'Result', b.bsdf, 'Emission Color')
    gs = b.n('ShaderNodeValue')
    gs.name = 'GlowStrength'
    gs.outputs[0].default_value = strength
    b.l(gs, 0, b.bsdf, 'Emission Strength')
    b.bsdf.inputs['Roughness'].default_value = 0.6
    _set(b.m, 0.5, 0.6, emissive=tuple(v * l for v, l in zip(c, light)), emissive_strength=strength, base=c)
    return b.m


def curtain(name, c, strength=0.0, light=None):
    """gathered fabric: vertical folds, faintly glowing when the room behind is lit (in the lamp's colour, light, if given)"""
    b = NB(name)
    b.wallco()
    wave = b.n('ShaderNodeTexWave', wave_type='BANDS', bands_direction='X')
    wave.inputs['Scale'].default_value = 12.0
    wave.inputs['Distortion'].default_value = 1.5
    b.l(b.co, 0, wave, 'Vector')
    f0 = b.ramp(wave, 'Fac', [(0.0, tuple(v * 0.55 for v in c)), (1.0, tuple(c))])
    weave = b.noise(1.0, 1.0, 0.5, stretch=(260.0, 260.0))      # the cloth's weave, faint
    wv = b.ramp(weave, 'Fac', [(0.35, (0.86,) * 3), (0.65, (1.0,) * 3)])
    f = b.mul(f0, 'Color', wv, 'Color')
    b.l(f, 'Result', b.bsdf, 'Base Color')
    if 'Sheen Weight' in b.bsdf.inputs:
        b.bsdf.inputs['Sheen Weight'].default_value = 0.5
    b.bsdf.inputs['Roughness'].default_value = 0.9
    if strength:
        # 'LampTint' and 'GlowStrength' drive the glow: export.py sets them to the inspector's values and bakes an emission map,
        # so the fabric's folds and weave show in the glow (v6: a flat emissive colour, a flat pale plane)
        lt = b.n('ShaderNodeRGB')
        lt.name = 'LampTint'
        lt.outputs[0].default_value = tuple(light or (1.0, 1.0, 1.0)) + (1,)
        lc = b.mul(f, 'Result', lt, 0)
        b.l(lc, 'Result', b.bsdf, 'Emission Color')
        gs = b.n('ShaderNodeValue')
        gs.name = 'GlowStrength'
        gs.outputs[0].default_value = strength
        b.l(gs, 0, b.bsdf, 'Emission Strength')
    b.bump(wave, 'Fac', 0.4, 0.02)
    _set(b.m, 1.0, 0.9, emissive=c if strength else (0, 0, 0), emissive_strength=strength, base=c)
    return b.m


def glow_tex(mat, glb_tint, glb_strength, res=128):
    """export a self-lit material's glow as a baked emission map (its 'LampTint' / 'GlowStrength' nodes at the inspector's
    values) instead of a flat emissive colour"""
    g = dict(mat['gltf'].to_dict())
    g.update(emit_tex=True, glb_tint=list(glb_tint), glb_strength=glb_strength, no_pbr=True, bake_res=res)
    g.pop('emissive_glb', None)
    mat['gltf'] = g
    return mat


def roof(name):
    b = NB(name)
    b.tile = 2.0
    b.wallco()
    nz = b.noise(25.0, 8.0, 0.75)
    r = b.ramp(nz, 'Fac', [(0.3, (0.018, 0.018, 0.02)), (0.7, (0.05, 0.048, 0.045))])
    b.l(r, 'Color', b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.6
    b.bump(nz, 'Fac', 0.3, 0.01)
    _set(b.m, 2.0, 0.6, base=(0.03, 0.03, 0.03))
    return b.m


def membrane(name, c=(0.16, 0.152, 0.13), seam=(0.022, 0.02, 0.018), pitch=1.0):
    """a flat roof's granulated bitumen cap sheet (modified-bitumen roll roofing): mineral granules (fine speckle), the rolls'
    laps every `pitch` m (a dark bitumen bleed line and a low ridge), weathered in broad patches and darker ponding stains.
    Horizontal faces read (x, y): the laps run along x. Matte (granules), so the sky does not sheen on it"""
    import math
    b = NB(name)
    b.tile = 6.0
    b.wallco()
    gran = b.noise(140.0, 2.0, 0.5)
    g = b.ramp(gran, 'Fac', [(0.30, tuple(v * 0.78 for v in c)), (0.70, tuple(min(1, v * 1.18) for v in c))])
    patch = b.noise(0.6, 4.0, 0.55)
    pm = b.ramp(patch, 'Fac', [(0.30, (0.82,) * 3), (0.70, (1.08,) * 3)])
    col = b.mul(g, 'Color', pm, 'Color')
    pond = b.noise(0.9, 3.0, 0.5)
    pd = b.ramp(pond, 'Fac', [(0.64, (1.0,) * 3), (0.70, (0.84,) * 3), (0.76, (0.92,) * 3)])
    col = b.mul(col, 'Result', pd, 'Color')
    sep = b.n('ShaderNodeSeparateXYZ')
    b.l(b.co, 0, sep, 0)
    fr = _math(b, 'FRACT', _math(b, 'DIVIDE', sep, pitch, ao='Y'))
    lap = _math(b, 'LESS_THAN', fr, 0.018)              # the lap's edge: bitumen squeezed out
    mx = b.n('ShaderNodeMix', data_type='RGBA')
    b.l(lap, 0, mx, 'Factor')
    b.l(col, 'Result', mx, 'A')
    mx.inputs['B'].default_value = tuple(seam) + (1,)
    b.l(mx, 'Result', b.bsdf, 'Base Color')
    rr = b.ramp(lap, 0, [(0.0, (0.93,) * 3), (1.0, (0.55,) * 3)])
    b.l(rr, 'Color', b.bsdf, 'Roughness')
    ridge = _math(b, 'MULTIPLY', _math(b, 'LESS_THAN', fr, 0.06), 0.6)
    h = _math(b, 'ADD', ridge, _math(b, 'MULTIPLY', gran, 0.4, ao='Fac'))
    b.bump(h, 0, 0.25, 0.01)
    _set(b.m, 6.0, 0.92, base=c)
    return b.m


def lit_piece(name, c, pattern, glb_tint, glb_strength, c2=None, night=None):
    """a piece of furniture (or a picture) in a lit room: its own albedo pattern ('wood' grain, 'fabric' weave, 'leaf',
    'canvas' -- a painting's soft colour fields, 'mirror'), world-tiled (1 m). In the night scene the room's lamp lights it; in
    the inspector (no lamps) its emission bakes as the albedo under the lamp's colour (nodes 'LampTint', 'GlowStrength', set by
    export.py), so it reads dim and lamp-lit with its grain or weave, not as a flat black silhouette"""
    b = NB(name)
    b.tile = 1.0
    b.wallco()
    c2 = c2 or tuple(v * 0.6 for v in c)
    if pattern == 'wood':
        nz = b.noise(3.0, 6.0, 0.6, dist=1.5, stretch=(1.0, 14.0))
        alb = b.ramp(nz, 'Fac', [(0.35, tuple(c2)), (0.65, tuple(c))])
    elif pattern == 'fabric':
        nz = b.noise(70.0, 3.0, 0.6)          # the weave, coarse enough to survive the bake
        big = b.noise(4.0, 3.0, 0.5)
        a1 = b.ramp(nz, 'Fac', [(0.3, tuple(v * 0.8 for v in c)), (0.7, tuple(c))])
        a2 = b.ramp(big, 'Fac', [(0.3, (0.85,) * 3), (0.7, (1.05,) * 3)])
        alb = b.mul(a1, 'Color', a2, 'Color')
    elif pattern == 'leaf':
        nz = b.noise(18.0, 6.0, 0.7)
        alb = b.ramp(nz, 'Fac', [(0.35, tuple(c2)), (0.6, tuple(c)), (0.75, tuple(min(1, v * 1.5) for v in c))])
    elif pattern == 'canvas':
        nz = b.noise(3.0, 3.0, 0.5, dist=0.8)
        alb = b.ramp(nz, 'Fac', [(0.30, srgb((60, 74, 58))), (0.45, srgb((150, 128, 84))), (0.58, srgb((176, 150, 104))),
                                 (0.70, srgb((90, 104, 120)))])
    else:   # mirror: the lit room reflected, soft and dim
        nz = b.noise(2.0, 2.0, 0.4)
        alb = b.ramp(nz, 'Fac', [(0.3, tuple(c2)), (0.7, tuple(c))])
    out = (alb, 'Result') if pattern == 'fabric' else (alb, 'Color')
    b.l(out[0], out[1], b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.15 if pattern == 'mirror' else 0.75
    tint = b.n('ShaderNodeRGB')
    tint.name = 'LampTint'
    tint.outputs[0].default_value = tuple(glb_tint) + (1,)
    lit = b.mul(out[0], out[1], tint, 0)
    b.l(lit, 'Result', b.bsdf, 'Emission Color')
    gs = b.n('ShaderNodeValue')
    gs.name = 'GlowStrength'
    gs.outputs[0].default_value = 0.0      # the night scene: lit by the room's lamp itself
    if night:                              # ... unless it glows itself (a lamp shade): (colour, strength)
        tint.outputs[0].default_value = tuple(night[0]) + (1,)
        gs.outputs[0].default_value = night[1]
    b.l(gs, 0, b.bsdf, 'Emission Strength')
    _set(b.m, 1.0, 0.75, base=c)
    gl = dict(b.m['gltf'].to_dict())
    gl.update(no_pbr=True, bake_res=64, emit_tex=True, glb_tint=list(glb_tint), glb_strength=glb_strength,
              glb_base_scale=0.5)
    b.m['gltf'] = gl
    return b.m


# ------------------------------------------------------------------ surfaces mapped by their own UVs (rooms, decals)
# These read the mesh's UV map, not world coordinates: the build gives each face local UVs (a room's 0..1 across its width and
# floor to ceiling; a decal's metres along and 0..1 down). gltf['uv_local'] tells export.py to bake them over the unit square
# and keep the UVs as they are.
def _uv(b):
    tc = b.n('ShaderNodeTexCoord')
    sep = b.n('ShaderNodeSeparateXYZ')
    b.l(tc, 'UV', sep, 0)
    return tc, sep


def _math(b, op, a, c=None, ao=0, co=0):
    m = b.n('ShaderNodeMath', operation=op)
    if isinstance(a, (int, float)):
        m.inputs[0].default_value = a
    else:
        b.l(a, ao, m, 0)
    if c is not None:
        if isinstance(c, (int, float)):
            m.inputs[1].default_value = c
        else:
            b.l(c, co, m, 1)
    return m


def room_surface(name, kind, paper, paper2, lamp, spot, radius, strength, glb_tint, glb_strength, size=(3.0, 2.6),
                 ambient=0.18, pattern='plain', dado=0.0, seed=0.0):
    """a lit room's wall, ceiling or floor, self-lit by its lamp: albedo (wallpaper, plaster or boards) times the lamp's colour
    times an inverse-square falloff from the lamp's spot, so the room reads lamp-lit and deep (bright round the lamp, darker
    toward the corners and the floor), not as one even panel.
      kind     'wall' (u across the room, v floor -> ceiling), 'ceil' or 'floor' (u across, v back -> window)
      spot     the lamp's spot in UV (u, v); radius in metres; size the surface in metres (u, v)
      pattern  'plain', 'stripe', 'damask' or 'boards'; dado: a darker wainscot below this v (walls)
    Nodes 'LampTint' (RGB) and 'GlowStrength' (value) drive the emission; export.py sets them to gltf['glb_tint'] and
    ['glb_strength'] when it bakes the emission map for the GLB (the inspector has no scene light)."""
    b = NB(name)
    tc, sep = _uv(b)
    W, H = size
    # albedo
    if pattern == 'stripe':
        wv = b.n('ShaderNodeTexWave', wave_type='BANDS', bands_direction='X')
        wv.inputs['Scale'].default_value = W / 0.16 / 3.0
        wv.inputs['Distortion'].default_value = 0.0
        b.l(tc, 'UV', wv, 'Vector')
        alb = b.ramp(wv, 'Fac', [(0.35, tuple(paper2)), (0.40, tuple(paper)), (0.9, tuple(paper))])
    elif pattern == 'damask':
        # a trellis paper: two diagonal band patterns crossed, fine lines of the second colour on the ground
        waves = []
        for sx in (1.0, -1.0):
            mp = b.n('ShaderNodeMapping')
            mp.inputs['Scale'].default_value = (sx * W / 0.22, H / 0.22, 1.0)
            mp.inputs['Location'].default_value = (seed, 0.0, 0.0)
            b.l(tc, 'UV', mp, 'Vector')
            wv = b.n('ShaderNodeTexWave', wave_type='BANDS', bands_direction='DIAGONAL', wave_profile='SAW')
            wv.inputs['Scale'].default_value = 1.0 / 1.414
            b.l(mp, 0, wv, 'Vector')
            waves.append(wv)
        lat = _math(b, 'MINIMUM', waves[0], waves[1], ao='Fac', co='Fac')
        alb = b.ramp(lat, 0, [(0.08, tuple(paper2)), (0.16, tuple(paper))])
    elif pattern == 'boards':
        mp = b.n('ShaderNodeMapping')
        mp.inputs['Scale'].default_value = (W / 0.9, H / 0.12, 1.0)
        b.l(tc, 'UV', mp, 'Vector')
        br = b.n('ShaderNodeTexBrick', offset=0.37, offset_frequency=1, squash=1.0, squash_frequency=1)
        br.inputs['Scale'].default_value = 1.0
        br.inputs['Brick Width'].default_value = 1.0
        br.inputs['Row Height'].default_value = 1.0
        br.inputs['Mortar Size'].default_value = 0.03
        br.inputs['Color1'].default_value = tuple(paper) + (1,)
        br.inputs['Color2'].default_value = tuple(paper2) + (1,)
        br.inputs['Mortar'].default_value = tuple(v * 0.5 for v in paper) + (1,)
        b.l(mp, 0, br, 'Vector')
        alb = br
    else:
        nz = b.n('ShaderNodeTexNoise')
        nz.inputs['Scale'].default_value = 6.0
        b.l(tc, 'UV', nz, 'Vector')
        alb = b.ramp(nz, 'Fac', [(0.3, tuple(v * 0.92 for v in paper)), (0.7, tuple(paper))])
    alb_out = (alb, 'Color')
    if dado and kind == 'wall':
        step = _math(b, 'LESS_THAN', sep, dado, ao='Y')
        mx = b.n('ShaderNodeMix', data_type='RGBA')
        b.l(step, 0, mx, 'Factor')
        b.l(alb, 'Color', mx, 'A')
        mx.inputs['B'].default_value = tuple(v * 0.55 for v in paper2) + (1,)
        alb_out = (mx, 'Result')
    b.l(alb_out[0], alb_out[1], b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.85
    # falloff: ambient + (1 - ambient) / (1 + (d / r)^2), d in metres from the spot
    du = _math(b, 'MULTIPLY', _math(b, 'SUBTRACT', sep, spot[0], ao='X'), W)
    dv = _math(b, 'MULTIPLY', _math(b, 'SUBTRACT', sep, spot[1], ao='Y'), H)
    d2 = _math(b, 'ADD', _math(b, 'MULTIPLY', du, du), _math(b, 'MULTIPLY', dv, dv))
    q = _math(b, 'ADD', _math(b, 'DIVIDE', d2, radius * radius), 1.0)
    f = _math(b, 'ADD', _math(b, 'MULTIPLY', _math(b, 'DIVIDE', 1.0, q), 1.0 - ambient), ambient)
    if kind == 'wall':      # the lower wall lies in the furniture's and the sill's shadow
        f = _math(b, 'MULTIPLY', f, _math(b, 'ADD', _math(b, 'MULTIPLY', sep, 0.45, ao='Y'), 0.55))
    tint = b.n('ShaderNodeRGB')
    tint.name = 'LampTint'
    tint.outputs[0].default_value = tuple(lamp) + (1,)
    lit = b.mul(alb_out[0], alb_out[1], tint, 0)
    fc = b.n('ShaderNodeMix', data_type='RGBA', blend_type='MULTIPLY')
    fc.inputs['Factor'].default_value = 1.0
    b.l(lit, 'Result', fc, 'A')
    b.l(f, 0, fc, 'B')
    b.l(fc, 'Result', b.bsdf, 'Emission Color')
    gs = b.n('ShaderNodeValue')
    gs.name = 'GlowStrength'
    gs.outputs[0].default_value = strength
    b.l(gs, 0, b.bsdf, 'Emission Strength')
    _set(b.m, 1.0, 0.85, emissive=tuple(lamp), emissive_strength=strength, base=paper)
    g = dict(b.m['gltf'].to_dict())
    g.update(uv_local=True, no_pbr=True, bake_res=128, emit_tex=True, glb_tint=list(glb_tint), glb_strength=glb_strength,
             glb_base_scale=0.3)
    b.m['gltf'] = g
    return b.m


def decal(name, c, kind='soot', amount=0.6, seed=0.0, density=9.0, patchy=0.0):
    """weathering laid over a surface: an alpha-blended stain, UV u in metres along it, v 0 at its top edge -> 1 at its foot.
      soot    grime under a cornice: dense at the top, thinning down in soft irregular drips
      runoff  rain runoff under a sill: narrow streaks of dirt washed down from the ledge, fading out. density: streaks per
              metre; patchy (0..1): a slow mask along the ledge leaves stretches with no streaks and others heavy, and each
              streak runs its own length (the foot ragged), so a run of them reads as weather, not as a comb
    Node 'DecalAlpha' is the alpha: export.py bakes it into the colour image's alpha (PNG) for the GLB."""
    b = NB(name)
    tc, sep = _uv(b)
    mp = b.n('ShaderNodeMapping')
    if kind == 'runoff':
        mp.inputs['Scale'].default_value = (density, 0.6, 1.0)
    else:
        mp.inputs['Scale'].default_value = (3.5, 0.9, 1.0)
    mp.inputs['Location'].default_value = (seed, 0.0, 0.0)
    b.l(tc, 'UV', mp, 'Vector')
    nz = b.n('ShaderNodeTexNoise', noise_dimensions='2D')
    nz.inputs['Scale'].default_value = 1.0
    nz.inputs['Detail'].default_value = 6.0
    nz.inputs['Roughness'].default_value = 0.6
    b.l(mp, 0, nz, 'Vector')
    if kind == 'runoff':
        import math

        def ring_noise(per_m, z_src, z_scale, z_off, detail):
            """3D noise periodic in u (period 1 m, the baked tile): u wrapped onto a circle, v (or a constant) as the third
            axis -- the baked strip then repeats along a long ledge with no seam at each metre"""
            ang = _math(b, 'MULTIPLY', sep, 2 * math.pi, ao='X')
            R = per_m / (2 * math.pi)
            cx = _math(b, 'MULTIPLY', _math(b, 'COSINE', ang), R)
            cy = _math(b, 'MULTIPLY', _math(b, 'SINE', ang), R)
            cz = _math(b, 'ADD', _math(b, 'MULTIPLY', z_src, z_scale, ao='Y'), z_off) if z_src is not None else None
            comb = b.n('ShaderNodeCombineXYZ')
            b.l(cx, 0, comb, 'X')
            b.l(cy, 0, comb, 'Y')
            if cz is not None:
                b.l(cz, 0, comb, 'Z')
            else:
                comb.inputs['Z'].default_value = z_off
            n_ = b.n('ShaderNodeTexNoise', noise_dimensions='3D')
            n_.inputs['Scale'].default_value = 1.0
            n_.inputs['Detail'].default_value = detail
            n_.inputs['Roughness'].default_value = 0.6
            b.l(comb, 0, n_, 'Vector')
            return n_
        nz = ring_noise(density, sep, 0.6, seed, 6.0)
        st = b.ramp(nz, 'Fac', [(0.40, (0.1,) * 3), (0.60, (1.0,) * 3)])
        fall = _math(b, 'POWER', _math(b, 'SUBTRACT', 1.0, sep, co='Y'), 1.2)
        # each streak its own length: a fast noise along u alone sets where it ends (0.3 .. 1 of the decal)
        ln = ring_noise(density * 1.3, None, 0.0, seed + 17.0, 2.0)
        lenf = b.ramp(ln, 'Fac', [(0.32, (0.3,) * 3), (0.68, (1.0,) * 3)])
        cut = _math(b, 'MULTIPLY', _math(b, 'SUBTRACT', lenf, sep, ao='Color', co='Y'), 4.0)
        cut.use_clamp = True
        fall = _math(b, 'MULTIPLY', fall, cut)
        if patchy:
            pm = ring_noise(2.2, None, 0.0, seed + 41.0, 2.0)
            mask = b.ramp(pm, 'Fac', [(0.5 - 0.12 * patchy, (1.0 - patchy,) * 3), (0.5 + 0.08, (1.0,) * 3)])
            fall = _math(b, 'MULTIPLY', fall, mask, co='Color')
    else:
        st = b.ramp(nz, 'Fac', [(0.30, (0.45,) * 3), (0.70, (1.0,) * 3)])
        # the drips: the stain's foot ragged, from the noise
        fall = _math(b, 'POWER', _math(b, 'SUBTRACT', 1.0, sep, co='Y'), 1.4)
    edge = b.n('ShaderNodeMapRange')       # soft at the decal's top and side edges? only the foot fades; the top is under trim
    b.l(sep, 'Y', edge, 'Value')
    edge.inputs['From Min'].default_value = 0.0
    edge.inputs['From Max'].default_value = 0.04
    a = _math(b, 'MULTIPLY', _math(b, 'MULTIPLY', fall, st), edge, co='Result')
    a = _math(b, 'MULTIPLY', a, amount)
    a.name = 'DecalAlpha'
    b.bsdf.inputs['Base Color'].default_value = tuple(c) + (1,)
    b.l(a, 0, b.bsdf, 'Alpha')
    b.bsdf.inputs['Roughness'].default_value = 0.8
    try:
        b.m.surface_render_method = 'BLENDED'
    except Exception:
        b.m.blend_method = 'BLEND'
    b.m.use_backface_culling = True
    _set(b.m, 1.0, 0.8, base=c)
    g = dict(b.m['gltf'].to_dict())
    g.update(uv_local=True, no_pbr=True, bake_res=256, alpha_tex=True)
    b.m['gltf'] = g
    return b.m


def books(name, glb_tint=None, glb_strength=0.0):
    """a shelf of book spines: narrow vertical bands (3-4 cm) of mixed dull cloth colours, dark gaps. With glb_tint: in a lit
    room, its emission bakes for the inspector as the spines under the lamp (as mats.lit_piece)"""
    b = NB(name)
    b.tile = 1.0
    b.wallco()
    nz = b.noise(1.0, 0.0, 0.5, stretch=(28.0, 0.02))
    cols = [srgb(c) for c in ((70, 24, 20), (30, 44, 30), (28, 30, 52), (96, 80, 52), (52, 34, 22), (120, 108, 84))]
    r = b.ramp(nz, 'Fac', [(0.30 + 0.08 * k, c) for k, c in enumerate(cols)])
    r.color_ramp.interpolation = 'CONSTANT'
    b.l(r, 'Color', b.bsdf, 'Base Color')
    b.bsdf.inputs['Roughness'].default_value = 0.8
    _set(b.m, 1.0, 0.8, base=cols[0])
    if glb_tint:
        tint = b.n('ShaderNodeRGB')
        tint.name = 'LampTint'
        tint.outputs[0].default_value = tuple(glb_tint) + (1,)
        lit = b.mul(r, 'Color', tint, 0)
        b.l(lit, 'Result', b.bsdf, 'Emission Color')
        gs = b.n('ShaderNodeValue')
        gs.name = 'GlowStrength'
        gs.outputs[0].default_value = 0.0
        b.l(gs, 0, b.bsdf, 'Emission Strength')
        gl = dict(b.m['gltf'].to_dict())
        gl.update(emit_tex=True, glb_tint=list(glb_tint), glb_strength=glb_strength, glb_base_scale=0.5)
        b.m['gltf'] = gl
    return b.m
