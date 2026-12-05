"""Blender: the menus' UI pieces modelled and lit in Cycles, rendered straight into the game's texture space.

  Blender --background --disable-autoexec --python-exit-code 1 --python ui_render.py -- MESH_DIR OUT_DIR [RECORD ...] [--samples N]
          [--texels K]

MESH_DIR is ui_models.py's output (the N64 models, for their texture maps), OUT_DIR gets <record>.png (RGBA, the render as the
camera sees it: display orientation, square pixels) and <record>.json (the world rectangle it covers and the texture's size).
ui_pieces.py turns them into menu_hd.py's pieces (texel order, exact size, edges filled).

Why a render is a bake here. Every UI model maps its texture as a plane: s and t are linear in x and z (ui_meshes.py). So the
texture is exactly a picture of the piece seen straight on, framed on the rectangle s 0..W, t 0..H; the game's models are
unlit, so lighting goes into that picture. Each piece is built here as a real object of the game's size (1 Blender unit = 100
model units), seen from +Z by an orthographic camera framed on that rectangle: (X, Y, Z) = (x, z, y), as ui_common.py. The
shapes are smooth whatever the N64 mesh is: the A / B ball is a true sphere (the game's dome is 45 units high, its shading was
always painted), the pills and arrow are height fields of their outlines.

Pieces (original designs in Rush's colours):
  a1, b1          blue / green ball, its light painted in its own hue as the N64's (a cool lit top left, a deep shade lower
                  right, BALL_COLOURS), a faint tinted glint, a ring in the shade's tint, the letter engraved in the body's
                  colour with a bevelled groove (bump from a signed distance field of the letter drawn here);
  button          the blue pill, its colours sampled from the N64's (PILL_COLOURS): a dark outline, a pale grey-cyan bevel on
                  top and a thicker teal lower lip, a royal blue face with a lighter teal middle band (the original's sheen),
                  deeper at the ends, painted light plus a faint glossy layer tinted by the pill's hue (never white);
  button_select   the same in olive yellow with an amber bevel and a khaki lower lip; the selected pill is seen from its back
                  after its half turn, so its lights and lip are mirrored top to bottom (display = the texture unflipped,
                  references/front-end-screens.md "OPTIONS");
  button_title    the title pill: the blue pill, a teal stud at each end;
  cursor          a machined silver coin (concentric brushing, rounded bevel, a raised inner ring), its glints kept grey;
  cursor_b        the same, blue anodised;
  arrow_lrg_lr_fg the left arrow: a bevelled frame in the N64 arrow's blue around a glowing green glass core, cut out (alpha).
"""
import json
import math
import os
import sys

import bpy
import numpy as np
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ui_meshes  # noqa: E402

SCALE = 0.01            # Blender units per model unit
RENDER_TEXELS = 16      # render pixels per N64 texel (ui_pieces.py takes it to the install size)

argv = sys.argv[sys.argv.index('--') + 1:]
opts = {}
pos = []
i = 0
while i < len(argv):
    if argv[i].startswith('--'):
        opts[argv[i][2:]] = argv[i + 1]
        i += 2
    else:
        pos.append(argv[i])
        i += 1
MESH_DIR, OUT_DIR = pos[0], pos[1]
WANT = [r.lower() for r in pos[2:]]
SAMPLES = int(opts.get('samples', 128))
TEXELS = int(opts.get('texels', RENDER_TEXELS))
os.makedirs(OUT_DIR, exist_ok=True)


# ---------------------------------------------------------------- scene

def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.cycles.samples = SAMPLES
    sc.cycles.use_denoising = True
    sc.cycles.max_bounces = 8
    sc.cycles.glossy_bounces = 6
    sc.cycles.transparent_max_bounces = 8
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = 2
    sc.render.film_transparent = True
    sc.render.image_settings.file_format = 'PNG'
    sc.render.image_settings.color_mode = 'RGBA'
    sc.render.image_settings.color_depth = '8'
    sc.view_settings.view_transform = 'Standard'
    sc.view_settings.look = 'None'
    sc.view_settings.exposure = 0.0
    return sc


def world(strength=1.0, zenith=(0.012, 0.016, 0.03), horizon=(0.30, 0.36, 0.46), bottom=(0.004, 0.005, 0.008)):
    """a studio dome: dark overhead (a face looking at the camera reflects the zenith, so it keeps its colour), a bright band
    low around the horizon (the rims and the ball's edge catch it), dark below"""
    w = bpy.data.worlds.new('studio')
    bpy.context.scene.world = w
    w.use_nodes = True
    nt = w.node_tree
    nt.nodes.clear()
    tc = nt.nodes.new('ShaderNodeTexCoord')
    sep = nt.nodes.new('ShaderNodeSeparateXYZ')
    ramp = nt.nodes.new('ShaderNodeValToRGB')
    els = ramp.color_ramp.elements
    els[0].position, els[0].color = 0.0, (*bottom, 1)
    els[1].position, els[1].color = 1.0, (*zenith, 1)
    for p, c in ((0.48, bottom), (0.56, horizon), (0.70, tuple(0.25 * a + 0.75 * b for a, b in zip(horizon, zenith)))):
        e = els.new(p)
        e.color = (*c, 1)
    mp = nt.nodes.new('ShaderNodeMapRange')
    mp.inputs['From Min'].default_value = -1
    mp.inputs['From Max'].default_value = 1
    bg = nt.nodes.new('ShaderNodeBackground')
    bg.inputs['Strength'].default_value = strength
    out = nt.nodes.new('ShaderNodeOutputWorld')
    nt.links.new(tc.outputs['Generated'], sep.inputs[0])
    nt.links.new(sep.outputs['Z'], mp.inputs['Value'])
    nt.links.new(mp.outputs['Result'], ramp.inputs['Fac'])
    nt.links.new(ramp.outputs['Color'], bg.inputs['Color'])
    nt.links.new(bg.outputs['Background'], out.inputs['Surface'])


def area(name, loc, size, energy, color=(1, 1, 1), target=(0, 0, 0), shape='ELLIPSE', spread=None):
    l = bpy.data.lights.new(name, 'AREA')
    l.shape = shape
    l.size, l.size_y = size
    l.energy = energy
    l.color = color
    if spread:
        l.spread = spread
    o = bpy.data.objects.new(name, l)
    bpy.context.scene.collection.objects.link(o)
    o.location = loc
    d = Vector(target) - Vector(loc)
    o.rotation_euler = d.to_track_quat('-Z', 'Y').to_euler()
    return o


def lights(r, flip=1.0, strip_len=None, key=1.0, strip=0.0):
    """the light rig, scaled by the piece's size r: a large soft key top left (display), a cool rim light low at the bottom
    right, a soft fill from the right and, for the pills, a long strip above the top edge (their glossy band).
    flip = -1 mirrors it top to bottom (a piece seen from its back)."""
    s = r
    area('key', (-2.3 * s, flip * 2.7 * s, 2.3 * s), (2.2 * s, 1.5 * s), 900 * key * s * s)
    if strip:
        area('strip', (0, flip * 1.6 * s, 2.4 * s), (strip_len or 4.0 * s, 0.5 * s), strip * s * s, shape='RECTANGLE',
             target=(0, flip * 0.2 * s, 0))
    area('rim', (2.5 * s, -flip * 2.5 * s, 0.4 * s), (0.8 * s, 0.5 * s), 260 * s * s, color=(0.72, 0.86, 1.0))
    fill = area('fill', (3.0 * s, flip * 0.4 * s, 2.4 * s), (3.0 * s, 3.0 * s), 90 * s * s)
    fill.visible_glossy = False     # light only: no second highlight


def camera(rect, name):
    """orthographic, looking down -Z, framed on rect = (x0, x1, y0, y1) in Blender units; square pixels"""
    x0, x1, y0, y1 = rect
    w, h = x1 - x0, y1 - y0
    sc = bpy.context.scene
    cam = bpy.data.cameras.new(name)
    cam.type = 'ORTHO'
    cam.ortho_scale = max(w, h)
    cam.sensor_fit = 'HORIZONTAL' if w >= h else 'VERTICAL'
    cam.clip_start = 0.01
    cam.clip_end = 1000
    o = bpy.data.objects.new(name, cam)
    sc.collection.objects.link(o)
    o.location = ((x0 + x1) / 2, (y0 + y1) / 2, 50)
    sc.camera = o
    return o


def render(record, rect, size, extra=None):
    """render to OUT_DIR/<record>.png at TEXELS pixels per texel along the longer side, square pixels"""
    sc = bpy.context.scene
    x0, x1, y0, y1 = rect
    w, h = x1 - x0, y1 - y0
    tw, th = size
    if w >= h:
        rx = tw * TEXELS
        ry = max(1, round(rx * h / w))
    else:
        ry = th * TEXELS
        rx = max(1, round(ry * w / h))
    sc.render.resolution_x, sc.render.resolution_y = rx, ry
    sc.render.resolution_percentage = 100
    # the rounding of ry moves the frame's edge by under half a pixel: shift the camera so the frame's top-left corner is exact
    cam = sc.camera
    if w >= h:
        cam.location.y = y1 - (ry * w / rx) / 2
    else:
        cam.location.x = x0 + (rx * h / ry) / 2
    camera_rect = (x0, x0 + rx * max(w, h) / max(rx, ry) if w < h else x1,
                   y1 - ry * w / rx if w >= h else y0, y1)
    sc.render.filepath = os.path.join(OUT_DIR, record + '.png')
    bpy.ops.render.render(write_still=True)
    meta = {'record': record.upper(), 'texture_size': list(size), 'render_rect': [c / SCALE for c in camera_rect],
            'render_size': [rx, ry]}
    meta.update(extra or {})
    json.dump(meta, open(os.path.join(OUT_DIR, record + '.json'), 'w'), indent=1)
    print(f'[ui_render] {record}: {rx}x{ry} px, rect {[round(c / SCALE, 1) for c in camera_rect]}')


# ---------------------------------------------------------------- texture rectangles from the N64 maps

def texture_rect(model, size, pill=False):
    """the world rectangle (Blender units) under the texture's s 0..W, t 0..H, from the N64 model's planar map"""
    m = ui_meshes.load(os.path.join(MESH_DIR, model + '.json'))
    if pill:
        f, _, _ = ui_meshes.pill_map(m)
    else:
        f, _ = ui_meshes.planar_map(m)
    # s, t are linear in x and z here (y has ~0 weight): invert on the y = 0 plane
    s0, t0 = f((0, 0, 0))
    sx = f((1, 0, 0))[0] - s0
    tz = f((0, 0, 1))[1] - t0
    W, H = size
    if pill:    # s of |x|: the left half, s 0 at the tip; x = (s - s0) / sx with sx the slope for x > 0 (negative)
        xa, xb = (0 - s0) / sx, (W - s0) / sx
        xa, xb = -abs(xa), -abs(xa) + W / abs(sx)
    else:
        xa, xb = (0 - s0) / sx, (W - s0) / sx
    za, zb = (0 - t0) / tz, (H - t0) / tz
    return (min(xa, xb) * SCALE, max(xa, xb) * SCALE, min(za, zb) * SCALE, max(za, zb) * SCALE)


# ---------------------------------------------------------------- geometry helpers

def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def heightfield(name, rect, step, fn):
    """a grid mesh over rect with z = fn(X, Y)[0]; fn's other outputs are per-vertex colour attributes (name -> (N,) or
    (N, 3) arrays in 0..1)"""
    x0, x1, y0, y1 = rect
    xs = np.arange(x0, x1 + step * 0.5, step)
    ys = np.arange(y0, y1 + step * 0.5, step)
    X, Y = np.meshgrid(xs, ys)
    Z, attrs = fn(X, Y)
    nx, ny = len(xs), len(ys)
    verts = np.stack([X.ravel(), Y.ravel(), Z.ravel()], 1).astype(np.float32)
    ii, jj = np.meshgrid(np.arange(nx - 1), np.arange(ny - 1))
    a = (jj * nx + ii).ravel()
    quads = np.stack([a, a + 1, a + 1 + nx, a + nx], 1).astype(np.int32)
    me = bpy.data.meshes.new(name)
    me.vertices.add(len(verts))
    me.vertices.foreach_set('co', verts.ravel())
    me.loops.add(quads.size)
    me.loops.foreach_set('vertex_index', quads.ravel())
    me.polygons.add(len(quads))
    me.polygons.foreach_set('loop_start', np.arange(0, quads.size, 4, dtype=np.int32))
    me.update(calc_edges=True)
    me.polygons.foreach_set('use_smooth', np.ones(len(quads), bool))
    for an, v in attrs.items():
        v = np.asarray(v, np.float32).reshape(ny * nx, -1)
        if v.shape[1] == 1:
            v = np.repeat(v, 3, 1)
        col = np.concatenate([v, np.ones((len(v), 1), np.float32)], 1)
        ca = me.color_attributes.new(an, 'FLOAT_COLOR', 'POINT')
        ca.data.foreach_set('color', col.ravel())
    me.update()
    o = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(o)
    return o


def stadium_sdf(X, Y, c, r):
    """signed distance into a stadium (straight part |x| <= c, ends of radius r, centred on y = 0): positive inside"""
    q = np.abs(X) - c
    return np.where(q <= 0, r - np.abs(Y), r - np.hypot(np.maximum(q, 0), Y))


def seg_dist(X, Y, a, b):
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    t = np.clip(((X - ax) * dx + (Y - ay) * dy) / (dx * dx + dy * dy), 0, 1)
    return np.hypot(X - ax - t * dx, Y - ay - t * dy)


def arc_dist(X, Y, centre, r, a0, a1):
    """distance to an arc of radius r from angle a0 to a1 (radians, counter-clockwise)"""
    cx, cy = centre
    ang = np.arctan2(Y - cy, X - cx)
    span = (a1 - a0) % (2 * math.pi)
    rel = (ang - a0) % (2 * math.pi)
    on = rel <= span
    d_arc = np.abs(np.hypot(X - cx, Y - cy) - r)
    e0 = np.hypot(X - cx - r * math.cos(a0), Y - cy - r * math.sin(a0))
    e1 = np.hypot(X - cx - r * math.cos(a1), Y - cy - r * math.sin(a1))
    return np.where(on, d_arc, np.minimum(e0, e1))


def polygon_sdf(X, Y, pts):
    """signed distance to a closed polygon (positive inside)"""
    d = np.full(X.shape, np.inf)
    inside = np.zeros(X.shape, bool)
    n = len(pts)
    for k in range(n):
        a, b = pts[k], pts[(k + 1) % n]
        d = np.minimum(d, seg_dist(X, Y, a, b))
        cond = ((a[1] > Y) != (b[1] > Y)) & (X < (b[0] - a[0]) * (Y - a[1]) / (b[1] - a[1] + 1e-12) + a[0])
        inside ^= cond
    return np.where(inside, d, -d)


def letter_strokes(letter):
    """the letter's strokes in the unit ball (display space, y up): segments and arcs; a bold geometric design of our own"""
    if letter == 'A':
        return [('seg', (-0.30, -0.36), (-0.035, 0.36)), ('seg', (0.035, 0.36), (0.30, -0.36)), ('seg', (-0.035, 0.36), (0.035, 0.36)),
                ('seg', (-0.17, -0.10), (0.17, -0.10))]
    # B: a stem and two bowls, the lower one a little wider
    return [('seg', (-0.20, -0.36), (-0.20, 0.36)),
            ('seg', (-0.20, 0.36), (0.03, 0.36)), ('arc', (0.03, 0.185), 0.175, -math.pi / 2, math.pi / 2),
            ('seg', (0.03, 0.01), (-0.20, 0.01)),
            ('seg', (-0.20, 0.01), (0.06, 0.01)), ('arc', (0.06, -0.175), 0.185, -math.pi / 2, math.pi / 2),
            ('seg', (0.06, -0.36), (-0.20, -0.36))]


def letter_field(letter, n=1024, half_width=0.072):
    """an image (n x n over [-1, 1]^2, display space): R = the groove height (0 outside, 1 on the inlay), G = the edge
    shadow (a soft band just inside the outline), B = the inlay mask, antialiased"""
    u = (np.arange(n) + 0.5) / n * 2 - 1
    X, Y = np.meshgrid(u, u)
    d = np.full(X.shape, np.inf)
    for s in letter_strokes(letter):
        if s[0] == 'seg':
            d = np.minimum(d, seg_dist(X, Y, s[1], s[2]))
        else:
            d = np.minimum(d, arc_dist(X, Y, s[1], s[2], s[3], s[4]))
    sd = half_width - d                         # positive inside the stroke
    px = 2.0 / n
    inlay = np.clip(sd / px + 0.5, 0, 1)
    bevel = 0.018
    height = smoothstep(-bevel * 0.2, bevel, sd)  # the groove's wall: the inlay sits below the ball surface
    edge = np.exp(-((sd - 0.006) / 0.010) ** 2) * (sd > -0.004)
    img = np.stack([height, edge, inlay, np.ones_like(X)], -1).astype(np.float32)
    return img


def image_from_array(name, arr):
    h, w = arr.shape[:2]
    im = bpy.data.images.new(name, w, h, alpha=True, float_buffer=True)
    im.colorspace_settings.name = 'Non-Color'
    im.pixels.foreach_set(arr.ravel())
    im.pack()
    return im


# ---------------------------------------------------------------- materials

class M:
    """a small node-building helper"""

    def __init__(self, name):
        self.mat = bpy.data.materials.new(name)
        self.mat.use_nodes = True
        self.nt = self.mat.node_tree
        self.nt.nodes.clear()
        self.out = self.nt.nodes.new('ShaderNodeOutputMaterial')

    def node(self, kind, **inputs):
        n = self.nt.nodes.new(kind)
        for k, v in inputs.items():
            if isinstance(v, bpy.types.NodeSocket):
                self.nt.links.new(v, n.inputs[k])
            else:
                n.inputs[k].default_value = v
        return n

    def link(self, a, b):
        self.nt.links.new(a, b)

    def attr(self, name):
        a = self.nt.nodes.new('ShaderNodeAttribute')
        a.attribute_name = name
        sep = self.node('ShaderNodeSeparateColor', Color=a.outputs['Color'])
        return sep

    def mix(self, fac, a, b):
        n = self.nt.nodes.new('ShaderNodeMix')
        n.data_type = 'RGBA'
        self.link(fac, n.inputs['Factor']) if isinstance(fac, bpy.types.NodeSocket) else None
        if not isinstance(fac, bpy.types.NodeSocket):
            n.inputs['Factor'].default_value = fac
        for sock, v in ((n.inputs[6], a), (n.inputs[7], b)):
            if isinstance(v, bpy.types.NodeSocket):
                self.link(v, sock)
            else:
                sock.default_value = (*v, 1) if len(v) == 3 else v
        return n.outputs[2]

    def mix_shader(self, fac, a, b):
        n = self.node('ShaderNodeMixShader')
        if isinstance(fac, bpy.types.NodeSocket):
            self.link(fac, n.inputs['Fac'])
        else:
            n.inputs['Fac'].default_value = fac
        self.link(a, n.inputs[1])
        self.link(b, n.inputs[2])
        return n.outputs['Shader']

    def math(self, op, a, b=0.0):
        n = self.nt.nodes.new('ShaderNodeMath')
        n.operation = op
        for sock, v in ((n.inputs[0], a), (n.inputs[1], b)):
            if isinstance(v, bpy.types.NodeSocket):
                self.link(v, sock)
            else:
                sock.default_value = v
        return n.outputs[0]

    def done(self, shader):
        self.link(shader, self.out.inputs['Surface'])
        return self.mat


def enamel(m, color, roughness=0.22, coat=1.0, normal=None, sss=0.12):
    p = m.node('ShaderNodeBsdfPrincipled', **{'Roughness': roughness, 'Coat Weight': coat, 'Coat Roughness': 0.03,
                                              'Coat IOR': 1.55, 'Specular IOR Level': 0.5, 'Subsurface Weight': sss,
                                              'Subsurface Scale': 0.05})
    if isinstance(color, bpy.types.NodeSocket):
        m.link(color, p.inputs['Base Color'])
    else:
        p.inputs['Base Color'].default_value = (*color, 1)
    if normal is not None:
        m.link(normal, p.inputs['Normal'])
        m.link(normal, p.inputs['Coat Normal'])
    return p.outputs['BSDF']


def chrome(m, tint=(0.92, 0.94, 0.98), roughness=0.12, aniso=0.0, normal=None):
    p = m.node('ShaderNodeBsdfPrincipled', **{'Metallic': 1.0, 'Roughness': roughness, 'Anisotropic': aniso})
    p.inputs['Base Color'].default_value = (*tint, 1)
    if aniso:
        t = m.nt.nodes.new('ShaderNodeTangent')
        t.direction_type = 'RADIAL'
        t.axis = 'Z'
        m.link(t.outputs['Tangent'], p.inputs['Tangent'])
    if normal is not None:
        m.link(normal, p.inputs['Normal'])
    return p.outputs['BSDF']


def srgb(hexcode):
    """'#rrggbb' (the N64 art's colours as sampled) -> linear RGB for Blender's colour sockets"""
    c = [int(hexcode.lstrip('#')[k:k + 2], 16) / 255 for k in (0, 2, 4)]
    return tuple(v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in c)


def lambert(m, direction, lo, hi, normal=None):
    """a socket: lo .. hi with the surface normal's turn towards `direction` (Blender axes; display up is +Y), the painted
    light of the N64 art: a surface facing the light gets hi, one facing away lo, one facing the camera the middle. normal: a
    socket (a bump's) in place of the geometry's"""
    d = Vector(direction).normalized()
    dot = m.nt.nodes.new('ShaderNodeVectorMath')
    dot.operation = 'DOT_PRODUCT'
    if normal is None:
        normal = m.nt.nodes.new('ShaderNodeNewGeometry').outputs['Normal']
    m.link(normal, dot.inputs[0])
    dot.inputs[1].default_value = tuple(d)
    mr = m.node('ShaderNodeMapRange', **{'From Min': -1.0, 'From Max': 1.0, 'To Min': lo, 'To Max': hi})
    m.link(dot.outputs['Value'], mr.inputs['Value'])
    return mr.outputs['Result']


def painted(m, colour, gloss_tint, gloss=0.3, roughness=0.14, normal=None):
    """the N64 art's way of lighting, kept in the piece's own hue: the colour as painted light (emission: the camera sees it
    as given, so the face and bevel keep the original's tones) plus a clear glossy layer tinted by the piece's hue (the rig's
    strips and the dome show in it as coloured sheen, never white)"""
    em = m.node('ShaderNodeEmission', Strength=1.0)
    if isinstance(colour, bpy.types.NodeSocket):
        m.link(colour, em.inputs['Color'])
    else:
        em.inputs['Color'].default_value = (*colour, 1)
    gl = m.node('ShaderNodeBsdfGlossy', Roughness=roughness)
    gl.inputs['Color'].default_value = (*(c * gloss for c in gloss_tint), 1)
    if normal is not None:
        m.link(normal, gl.inputs['Normal'])
    add = m.node('ShaderNodeAddShader')
    m.link(em.outputs['Emission'], add.inputs[0])
    m.link(gl.outputs['BSDF'], add.inputs[1])
    return add.outputs['Shader']


def scale_colour(m, colour, fac):
    """a socket: colour (a socket or an RGB tuple) times fac (a socket)"""
    n = m.nt.nodes.new('ShaderNodeMix')
    n.data_type = 'RGBA'
    n.blend_type = 'MULTIPLY'
    n.inputs['Factor'].default_value = 1.0
    if isinstance(colour, bpy.types.NodeSocket):
        m.link(colour, n.inputs[6])
    else:
        n.inputs[6].default_value = (*colour, 1)
    comb = m.node('ShaderNodeCombineColor')
    for k in range(3):
        m.link(fac, comb.inputs[k])
    m.link(comb.outputs['Color'], n.inputs[7])
    return n.outputs[2]


# ---------------------------------------------------------------- the pieces

# the balls' colours, sampled from the N64 balls as the game shows them (1920 x 1080, the pack off): the body, its lit top
# left (the original's highlight: a cool tint of the body, never white) and its shaded lower right
BALL_COLOURS = {'a1': (dict(body='2828d4', light='7ba8d6', shade='120a3e'), 'A'),
                'b1': (dict(body='22cc38', light='73d6c0', shade='0e3c08'), 'B')}


def piece_ball(record):
    pal, letter = BALL_COLOURS[record]
    pal = {k: srgb(v) for k, v in pal.items()}
    colour = pal['body']
    sc = reset()
    world()
    rect = texture_rect('AB_BUTTONG1', (64, 64))
    m64 = ui_meshes.load(os.path.join(MESH_DIR, 'AB_BUTTONG1.json'))
    R = max(math.hypot(p[0], p[2]) for t in m64['triangles'] for p in t['p']) * SCALE     # 2.18: the dome's rim
    ring_w = 0.075
    rs = R - ring_w
    bpy.ops.mesh.primitive_uv_sphere_add(segments=192, ring_count=96, radius=rs, location=(0, 0, 0))
    ball = bpy.context.active_object
    bpy.ops.object.shade_smooth()
    bpy.ops.mesh.primitive_torus_add(major_radius=R - ring_w * 0.55, minor_radius=ring_w * 0.55, major_segments=256,
                                     minor_segments=48, location=(0, 0, 0))
    ring = bpy.context.active_object
    bpy.ops.object.shade_smooth()
    # the letter: engraved, the body's own colour in a bevelled groove (bump from the letter's distance field) with a dark line
    # at its inner edge, as the N64 ball's
    field = image_from_array('letter_' + letter, letter_field(letter))
    m = M('ball_' + record)
    tc = m.nt.nodes.new('ShaderNodeTexCoord')
    mp = m.nt.nodes.new('ShaderNodeMapping')
    mp.inputs['Scale'].default_value = (0.5 / rs, 0.5 / rs, 1)
    mp.inputs['Location'].default_value = (0.5, 0.5, 0)
    m.link(tc.outputs['Object'], mp.inputs['Vector'])
    tex = m.nt.nodes.new('ShaderNodeTexImage')
    tex.image = field
    tex.extension = 'CLIP'
    tex.interpolation = 'Cubic'
    m.link(mp.outputs['Vector'], tex.inputs['Vector'])
    sep = m.node('ShaderNodeSeparateColor', Color=tex.outputs['Color'])
    height, edge = sep.outputs[0], sep.outputs[1]
    bump = m.node('ShaderNodeBump', Strength=0.9, Distance=0.035)
    m.link(m.math('MULTIPLY', height, -1.0), bump.inputs['Height'])
    # painted light in the body's hue (the N64 ball's): the shade on the lower right, the body, a cool lit top left, no white
    light = (-0.55, 0.62, 0.56)
    turn = lambert(m, light, 0.0, 1.0, normal=bump.outputs['Normal'])
    lit = m.mix(m.math('POWER', turn, 6.0), colour, pal['light'])
    tone = m.mix(m.math('POWER', m.math('SUBTRACT', 1.0, turn), 1.2), lit, pal['shade'])
    tone = m.mix(m.math('MINIMUM', m.math('MULTIPLY', edge, 1.6), 1.0), tone, pal['shade'])   # the letter's line, plainly drawn
    shader = painted(m, tone, pal['light'], gloss=0.012, roughness=0.25, normal=bump.outputs['Normal'])
    ball.data.materials.append(m.done(shader))
    mr = M('rim')
    ring.data.materials.append(mr.done(painted(mr, scale_colour(mr, pal['shade'], lambert(mr, light, 0.6, 1.6)),
                                               pal['light'], gloss=0.01, roughness=0.2)))
    lights(R)
    camera(rect, 'cam')
    render(record, rect, (64, 64), {'flip_rows': True})


# the pills' colours, sampled from the N64 pills as the game shows them (1920 x 1080, the pack off; track select and main
# menu): the face's middle band, long edges and end (the original's sheen is that lighter middle band, in the face's own hue),
# the bevel on the display's top side (pale grey-cyan, amber on the selected pill) and the thicker lower lip (teal, khaki),
# the dark grooves, the walls (wall_hi on the pill's high-t side: the pale band over each blue pill; wall_lo on its low-t
# side: the dark band under the title pill and over the selected pill; ui_pieces.py, ui_meshes.py WALL_T) and the hue of the
# glossy layer
PILL_COLOURS = {
    'button': dict(face_mid='0073a5', face_edge='0026a0', face_end='001890', bevel_top='94a2a3', bevel_low='3a7c86',
                   groove_top='061428', groove_low='00147e', outline='010309', wall_hi='93b0b0', wall_lo='152126',
                   sheen='2a9ec0'),
    'button_title': dict(face_mid='006ba0', face_edge='0028a3', face_end='001890', bevel_top='94a2a3', bevel_low='3a7c86',
                         groove_top='061428', groove_low='00147e', outline='010309', wall_hi='93b0b0', wall_lo='152126',
                         sheen='2a9ec0'),
    'button_select': dict(face_mid='a8a82a', face_edge='8c8c00', face_end='4e1a00', bevel_top='7a5226', bevel_low='8e8a7c',
                          groove_top='231804', groove_low='3e3500', outline='070400', wall_hi='7c776a', wall_lo='261a0a',
                          sheen='c8a838'),
}
# the bands across the rim, distances in from the outline (Blender units; the pill's radius is 2.72), on the lit top and on the
# lower lip, from the N64 art's rows (a texel is 0.244 here): the top a narrow lit bevel and a dark line before the face, the
# bottom a dark outline, a wide teal (amber) lip and a dark groove, so the pill reads as a raised lozenge with a bevelled lip
PILL_BANDS = {'top': (0.05, 0.36, 0.58), 'low': (0.14, 0.64, 0.86)}


def piece_pill(record):
    """the pills' texture is the left half (s 0 at the tip, the middle at s 63, mirrored by the game)"""
    sc = reset()
    world()
    rect = texture_rect('BUTTON_S1G1', (64, 32), pill=True)
    m64 = ui_meshes.load(os.path.join(MESH_DIR, 'BUTTON_S1G1.json'))
    vs = [p for t in m64['triangles'] for p in t['p']]
    ro = max(abs(p[2]) for p in vs) * SCALE              # 2.72
    co = max(abs(p[0]) for p in vs) * SCALE - ro         # 13.27
    select = record == 'button_select'
    title = record == 'button_title'
    # the selected pill is seen from its back after its half turn about the screen's horizontal axis (row_pill: the X tilt by
    # its angle), which shows its texture upside down: its rig, its painted light and its lower lip are mirrored top to bottom
    # (flip) so that on the screen they sit where the blue pills' do
    flip = -1.0 if select else 1.0
    pal = {k: srgb(v) for k, v in PILL_COLOURS[record].items()}
    (e_t, b_t, f_t), (e_l, b_l, f_l) = PILL_BANDS['top'], PILL_BANDS['low']

    def fn(X, Y):
        d = stadium_sdf(X, Y, co, ro)
        # 0 on the display's top side, 1 on the lower lip; the selected pill's amber runs further round its ends (the N64's)
        low = smoothstep(0.25, 0.85, -flip * Y / ro) if select else smoothstep(-0.45, 0.45, -flip * Y / ro)
        edge_w = e_t + (e_l - e_t) * low
        bead_in = b_t + (b_l - b_t) * low
        face_in = f_t + (f_l - f_t) * low
        bc, bh = (edge_w + bead_in) / 2, (bead_in - edge_w) / 2
        bead = 0.16 * np.sqrt(np.clip(1 - ((d - bc) / bh) ** 2, 0, 1))
        pillow = 0.05 + 0.55 * np.sqrt(np.clip(1 - (1 - np.clip(d / ro, 0, 1)) ** 2, 0, 1))
        Z = np.where(d < 0, -1.0, np.maximum(bead, pillow * smoothstep(face_in - 0.06, face_in + 0.04, d)))
        outline = 1 - smoothstep(edge_w - 0.03, edge_w + 0.01, d)
        groove = smoothstep(bead_in - 0.02, bead_in + 0.01, d) * (1 - smoothstep(face_in - 0.03, face_in + 0.01, d))
        rimm = smoothstep(edge_w - 0.01, edge_w + 0.03, d) * (1 - smoothstep(bead_in - 0.02, bead_in + 0.01, d))
        inside = (d >= 0).astype(np.float32)
        return Z, {'mask': np.stack([outline, rimm, groove], -1).reshape(-1, 3), 'inside': inside.reshape(-1),
                   'side': np.broadcast_to(low, d.shape).reshape(-1),
                   'end': (smoothstep(co - 0.5 * ro, co + 0.9 * ro, np.abs(X)) ** 1.5).reshape(-1)}

    x0, x1, y0, y1 = rect
    hf = heightfield('pill', (x0 - 0.05, x1 + 0.05, -ro - 0.05, ro + 0.05), 0.012, fn)
    m = M(record)
    mk = m.attr('mask')
    ins = m.attr('inside')
    side = m.attr('side').outputs[0]
    end = m.attr('end').outputs[0]
    outline, rimm, groove = mk.outputs[0], mk.outputs[1], mk.outputs[2]
    light = (-0.45, 0.80 * flip, 0.45)       # the painted light: top left on the screen
    # the face: the original's soft vertical gradient, a deeper royal blue (olive) at both long edges to a lighter middle band,
    # centred on the face between its two bands
    tc = m.nt.nodes.new('ShaderNodeTexCoord')
    sxyz = m.node('ShaderNodeSeparateXYZ', Vector=tc.outputs['Object'])
    f_top, f_low = ro - f_t, -(ro - f_l)
    yc, yh = flip * (f_top + f_low) / 2, (f_top - f_low) / 2
    yy = m.math('ABSOLUTE', m.math('MULTIPLY', m.math('SUBTRACT', sxyz.outputs['Y'], yc), 1.0 / yh))
    ramp = m.node('ShaderNodeMapRange', **{'From Min': 0.12, 'From Max': 1.0, 'To Min': 0.0, 'To Max': 1.0})
    ramp.interpolation_type = 'SMOOTHSTEP'
    m.link(yy, ramp.inputs['Value'])
    tone = m.mix(ramp.outputs['Result'], pal['face_mid'], pal['face_edge'])
    # the face deepens towards the pill's end, to a dark royal blue (an orange brown on the selected pill), as the N64's
    tone = m.mix(end, tone, pal['face_end'])
    face_sh = painted(m, scale_colour(m, tone, lambert(m, light, 0.95, 1.0)), pal['sheen'], gloss=0.015, roughness=0.35)
    # the bevel: lit top, the thicker lower lip a deeper tint; shaded by its slope (the bead's upper side catches the light)
    bevel = m.mix(side, pal['bevel_top'], pal['bevel_low'])  # side: fn's lower-lip weight
    rim_sh = painted(m, scale_colour(m, bevel, lambert(m, light, 0.40, 1.40)), pal['sheen'], gloss=0.04, roughness=0.28)
    darkc = m.mix(side, pal['groove_top'], pal['groove_low'])
    groove_sh = painted(m, darkc, pal['sheen'], gloss=0.03, roughness=0.3)
    out_sh = painted(m, pal['outline'], pal['sheen'], gloss=0.02, roughness=0.3)
    s1 = m.mix_shader(rimm, face_sh, rim_sh)
    s2 = m.mix_shader(groove, s1, groove_sh)
    s2 = m.mix_shader(outline, s2, out_sh)
    hold = m.node('ShaderNodeHoldout')
    s3 = m.mix_shader(ins.outputs[0], hold.outputs['Holdout'], s2)
    hf.data.materials.append(m.done(s3))
    if title:
        # the title pill's stud: a ball in a collar on the centre of each end (the pack's title art has one there; the game
        # mirrors the texture, so both ends get it), in the lower lip's teal (no pale or white glint: the original pill
        # has no stud)
        kx, kr = -co, 0.30 * ro
        bpy.ops.mesh.primitive_uv_sphere_add(segments=96, ring_count=48, radius=kr, location=(kx, 0, 0.42))
        knob = bpy.context.active_object
        bpy.ops.object.shade_smooth()
        mk = M('stud')
        knob.data.materials.append(mk.done(painted(mk, scale_colour(mk, pal['bevel_low'], lambert(mk, light, 0.35, 1.30)),
                                                   pal['sheen'], gloss=0.03, roughness=0.25)))
        bpy.ops.mesh.primitive_torus_add(major_radius=kr * 1.08, minor_radius=kr * 0.14, major_segments=128,
                                         minor_segments=32, location=(kx, 0, 0.56))
        collar = bpy.context.active_object
        bpy.ops.object.shade_smooth()
        mc = M('collar')
        collar.data.materials.append(mc.done(painted(mc, scale_colour(mc, pal['bevel_low'], lambert(mc, light, 0.25, 1.0)),
                                                     pal['sheen'], gloss=0.03, roughness=0.25)))
    # one rig for every pill (only the colours differ), mirrored with the selected pill (flip); the lights show only in the
    # glossy layer, tinted by the pill's hue
    lights(ro * 1.3, flip=flip, strip_len=2 * (co + ro) * 1.1, key=0.28, strip=200)
    camera(rect, 'cam')
    wall = [[round(v / 255, 4) for v in bytes.fromhex(PILL_COLOURS[record][k])] for k in ('wall_hi', 'wall_lo')]
    render(record, rect, (64, 32), {'flip_rows': True, 'dark_rows': 9, 'wall_rgb': wall})


def piece_coin(record):
    sc = reset()
    # brushed metal shows its surroundings: a brighter dome overhead than the enamel pieces get
    world(1.0, zenith=(0.16, 0.17, 0.20), horizon=(0.32, 0.35, 0.42))
    rect = texture_rect('CURSORG1', (16, 16))
    m64 = ui_meshes.load(os.path.join(MESH_DIR, 'CURSORG1.json'))
    R = max(math.hypot(p[0], p[2]) for t in m64['triangles'] for p in t['p']) * SCALE      # 3.2
    blue = record == 'cursor_b'

    def fn(X, Y):
        r = np.hypot(X, Y)
        edge = np.clip((r - (R - 0.75)) / 0.75, 0, 1)
        Z = 0.30 * np.sqrt(np.clip(1 - edge ** 2, 0, 1)) + 0.05
        ring = np.exp(-((r - 0.62 * R) / 0.07) ** 2) * 0.05
        Z = np.where(r > R, -1.0, Z + ring)
        inside = (r <= R).astype(np.float32)
        return Z, {'inside': inside.reshape(-1), 'mask': np.stack([np.clip(r / R, 0, 1)] * 3, -1).reshape(-1, 3)}

    x0, x1, y0, y1 = rect
    hf = heightfield('coin', (x0 - 0.05, x1 + 0.05, y0 - 0.05, y1 + 0.05), 0.01, fn)
    m = M(record)
    ins = m.attr('inside')
    # concentric machining: a fine radial ripple as bump
    tc = m.nt.nodes.new('ShaderNodeTexCoord')
    ln = m.nt.nodes.new('ShaderNodeVectorMath')
    ln.operation = 'LENGTH'
    m.link(tc.outputs['Object'], ln.inputs[0])
    ripple = m.math('SINE', m.math('MULTIPLY', ln.outputs['Value'], 70.0))
    bump = m.node('ShaderNodeBump', Strength=0.03, Distance=0.004)
    m.link(ripple, bump.inputs['Height'])
    tint = (0.08, 0.26, 0.85) if blue else (0.30, 0.31, 0.34)     # the N64 coin's silver peaks at c7c7c8: never white
    sh = chrome(m, tint=tint, roughness=0.24 if blue else 0.2, aniso=0.6, normal=bump.outputs['Normal'])
    hold = m.node('ShaderNodeHoldout')
    hf.data.materials.append(m.done(m.mix_shader(ins.outputs[0], hold.outputs['Holdout'], sh)))
    lights(R, key=0.10)     # the N64 coin's silver peaks at c7c7c8: the key's and the rim light's glints on its edge kept grey
    bpy.data.objects['rim'].data.energy *= 0.3
    # two diagonal light streaks across the face (the coin's look in the N64 art), from thin strips straight above
    for k, off in enumerate((-0.35, 0.35)):
        st = area('streak%d' % k, (off * R, -off * R, 4 * R), (5 * R, 0.22 * R), 8 * R * R, shape='RECTANGLE',
                  target=(off * R, -off * R, 0))
        st.rotation_euler[2] += math.pi / 4
    camera(rect, 'cam')
    render(record, rect, (16, 16), {'flip_rows': True})


def piece_arrow(record):
    sc = reset()
    world()
    rect = texture_rect('ARROW_FGG1', (16, 16))
    x0, x1, y0, y1 = rect
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    hw = (x1 - x0) / 2
    # a left-pointing arrowhead with a notched back, inside the quad with a texel to spare
    pts = [(cx - 0.90 * hw, cy), (cx + 0.86 * hw, cy + 0.84 * hw), (cx + 0.50 * hw, cy), (cx + 0.86 * hw, cy - 0.84 * hw)]

    def fn(X, Y):
        d = polygon_sdf(X, Y, pts)
        fw = 0.20 * hw
        bead = 0.06 * np.sqrt(np.clip(1 - ((d - fw / 2) / (fw / 2)) ** 2, 0, 1))
        core = 0.035 + 0.03 * smoothstep(fw, 0.55 * hw, d)
        Z = np.where(d < 0, -1.0, np.where(d < fw, bead, core))
        frame = 1 - smoothstep(fw - 0.01 * hw, fw + 0.01 * hw, d)
        outline = 1 - smoothstep(0.012 * hw, 0.03 * hw, d)
        inside = np.clip(d / 0.004 + 0.5, 0, 1)
        return Z, {'mask': np.stack([frame, outline, np.zeros_like(d)], -1).reshape(-1, 3), 'inside': inside.reshape(-1)}

    hf = heightfield('arrow', (x0 - 0.02, x1 + 0.02, y0 - 0.02, y1 + 0.02), 0.002, fn)
    m = M(record)
    mk = m.attr('mask')
    ins = m.attr('inside')
    # the frame painted in the N64 arrow's blue, lit from the top left, a faint glint in its own hue (the original's frame has
    # no white); the glass a glowing green with a light coat
    frame_sh = painted(m, scale_colour(m, srgb('2c54cc'), lambert(m, (-0.45, 0.8, 0.45), 0.55, 1.30)), srgb('5a8ae0'),
                       gloss=0.08, roughness=0.22)
    glass = m.node('ShaderNodeBsdfPrincipled', **{'Roughness': 0.1, 'Coat Weight': 0.15, 'Coat Roughness': 0.05,
                                                  'Emission Strength': 0.9})
    glass.inputs['Base Color'].default_value = (0.01, 0.55, 0.02, 1)
    glass.inputs['Emission Color'].default_value = (0.02, 0.70, 0.03, 1)
    dark = m.node('ShaderNodeBsdfPrincipled', **{'Roughness': 0.3})
    dark.inputs['Base Color'].default_value = (0.0, 0.01, 0.03, 1)
    s1 = m.mix_shader(mk.outputs[0], glass.outputs['BSDF'], frame_sh)
    s2 = m.mix_shader(mk.outputs[1], s1, dark.outputs['BSDF'])
    tr = m.node('ShaderNodeBsdfTransparent')
    hf.data.materials.append(m.done(m.mix_shader(ins.outputs[0], tr.outputs['BSDF'], s2)))
    lights(hw * 2.5)
    camera(rect, 'cam')
    render(record, rect, (16, 16), {'flip_rows': True, 'alpha': True})


PIECES = {'a1': piece_ball, 'b1': piece_ball, 'button': piece_pill, 'button_select': piece_pill, 'button_title': piece_pill,
          'cursor': piece_coin, 'cursor_b': piece_coin, 'arrow_lrg_lr_fg': piece_arrow}

for rec, fn in PIECES.items():
    if WANT and rec not in WANT:
        continue
    fn(rec)
