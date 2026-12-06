"""tools/rebuild/oneframe.py -- one frame of the corner at race time 4.41 s (field 1429), rebuilt on top of the original track model in
Blender: the original's geometry around the view as the base (every piece keeps its id), new geometry and new materials over it on
the same outlines, the look and the light in Cycles, from the game's own camera.

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/oneframe.py -- STAGE OUT_DIR [options]
    base      the original's pieces around the view (from the local dump; never in git): OUT/base.blend, and OUT/base_view.png (its
              texels, unlit) from the frame's camera, to line up against the game's frame
    remaster  the rebuilt scene on top of the base: OUT/remaster.blend (every new object tagged with the piece it replaces)
    render    OUT/remaster_<res>.png (Cycles)      clay  OUT/clay.png (the new geometry, grey, Cycles under an even sky)
    --camera JSON   render2's capture of the frame (eye, forward, up in its world: game feet x -1 times 0.3048; default
                    tools/rebuild/oneframe_camera_f1429.json)
    --dump NPZ      tools/rebuild/extract.py's dump      --radius FT (default 900)   --samples N   --res WxH
    --eyes JSON     the whole stretch: pieces within --radius of any of the drive's eyes (tools/rebuild/ingame_eyes.json, radius 600)

A piece: the original's triangles of one texture joined by shared corners (the dump has no draw-list object ids; a piece's id is its
texture key and its index among that key's pieces, and the road segment of the collision resource nearest it: n64_tex, n64_piece,
n64_seg). See oneframe_reslice.md.
"""
import glob
import json
import math
import zlib
import os
import sys

import bpy
import bmesh
import numpy as np
from mathutils import Vector, Matrix
from mathutils.bvhtree import BVHTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import common as C  # noqa: E402
import n64_remaster as NR  # noqa: E402
import oneframe_facade as F  # noqa: E402

argv = sys.argv[sys.argv.index('--') + 1:]
STAGE, OUT = argv[0], argv[1]
os.makedirs(OUT, exist_ok=True)
bpy.context.preferences.filepaths.save_version = 0   # (no remaster.blend1 beside the scene)


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


FT = C.FT
L = C.load_layout()
S = C.Space(L)
CAM = json.load(open(opt('--camera', os.path.join(HERE, 'oneframe_camera_f1429.json'))))
DUMP = opt('--dump', os.path.join(C.LANE, 'work', 'layout.npz'))
RADIUS = float(opt('--radius', '900'))
# --eyes JSON (tools/rebuild/ingame_eyes.json): the drive's cameras in game feet; with it the base is the whole stretch the drive sees
EYES = np.array([e['eye_game_ft'] for e in json.load(open(opt('--eyes', '')))['eyes']]) if '--eyes' in argv else None
ART = opt('--art', os.path.join(C.LANE, 'art2'))
TEX = os.path.join(OUT, 'tex')
# the dump's passing effects, not the track: the cars' tyre smoke and dust puffs, the skid streaks (drawn without depth, white)
EFFECTS = [0xd8f97efb9856d4d9, 0xdedd5ed8cef68dd1, 0x18104563321b19ed]   # smoke, dust, skid marks
NOT_EFFECTS = []
LAMP_SPRITE = 0xa304fcba4572ba0e   # the original's street lamp: a sprite of a post with its light   # (+ the lamps' glow sprite: our lamps light)
os.makedirs(TEX, exist_ok=True)


def r2_to_game(p):
    return (-p[0] / FT, p[1] / FT, p[2] / FT)


def camera():
    """the frame's camera in Blender: render2's capture (its world: x = -game x * FT, y, z = game * FT)"""
    eye = Vector(S.b(r2_to_game(CAM['eye'])))
    f, u = CAM['forward'], CAM['up']
    fwd = Vector((f[0], -f[2], f[1]))   # r2 dir -> game (-x, y, z) -> Blender (-gx, -gz, gy)
    up = Vector((u[0], -u[2], u[1]))
    return eye, fwd.normalized(), up.normalized(), CAM['fovY']


def add_camera(name='frame'):
    sc = bpy.context.scene
    eye, fwd, up, fov = camera()
    cd = bpy.data.cameras.new(name)
    cd.sensor_fit = 'VERTICAL'
    cd.angle_y = fov
    cd.clip_start, cd.clip_end = 0.2, 6000
    ob = bpy.data.objects.new(name, cd)
    sc.collection.objects.link(ob)
    z = -fwd
    x = up.cross(z).normalized()
    y = z.cross(x)
    ob.matrix_world = Matrix.Translation(eye) @ Matrix((x, y, z)).transposed().to_4x4()
    sc.camera = ob
    return ob


# ---------------------------------------------------------------- the original's pieces
def pieces():
    """the original's triangles around the view, joined into pieces: [{'key', 'idx', 'tris' (game ft), 'uvs', 'kind', 'seg'}]"""
    d = np.load(DUMP, allow_pickle=True)
    T, M, U = d['tris'], d['meta'], d['uvs']
    eye = np.array(r2_to_game(CAM['eye']))
    f = np.array([-CAM['forward'][0], CAM['forward'][1], CAM['forward'][2]])
    c = T.mean(1)
    v = c - eye
    fx = set(EFFECTS)
    for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):   # grey see-through sprites drawn without depth: smoke
        a = np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(int(h), int(w), 4).astype(np.float32) / 255
        rgb = a[..., :3][a[..., 3] > 0.5]
        if int(w) <= 16 and int(h) <= 32 and (a[..., 3] < 0.5).mean() > 0.6 and len(rgb) and float(np.ptp(rgb.mean(0))) < 0.06:
            if (M[M[:, 0] == k, 1] == 0).all() and int(k) not in NOT_EFFECTS:
                fx.add(int(k))
    area = np.linalg.norm(np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]), axis=1) / 2
    smoke = np.isin(M[:, 0], np.array(sorted(fx), np.uint64)) & ((area < 60) | np.isin(M[:, 0], np.array(EFFECTS, np.uint64)))   # (a fence panel is big)
    if EYES is not None:   # the whole stretch: every piece within RADIUS of any of the drive's eyes (front and back)
        near = np.min(np.linalg.norm(c[:, None, :] - EYES[None], axis=2), axis=1) < RADIUS
    else:
        near = (np.linalg.norm(v, axis=1) < RADIUS) & ((v @ f) > -80)
    sel = near & (M[:, 2] == 0) & ~smoke
    out = []
    for key in sorted(set(M[sel, 0].tolist())):
        idx = np.flatnonzero(sel & (M[:, 0] == key))
        parent = {i: i for i in idx}

        def find(a):
            while parent[a] != a:
                parent[a] = parent[parent[a]]
                a = parent[a]
            return a
        vmap = {}
        for i in idx:
            for p in T[i]:
                kk = tuple(np.round(p * 4).astype(int))
                j = vmap.setdefault(kk, i)
                if j != i:
                    ra, rb = find(i), find(j)
                    if ra != rb:
                        parent[ra] = rb
        groups = {}
        for i in idx:
            groups.setdefault(find(i), []).append(i)
        for n, g in enumerate(sorted(groups.values(), key=lambda g: g[0])):
            out.append({'key': int(key), 'idx': n, 'tris': T[g], 'uvs': U[g], 'kind': int(M[g[0], 3])})
    return out, d


def piece_props(ob, p, road_segs):
    c = p['tris'].reshape(-1, 3).mean(0)
    ob['n64_tex'] = '%016x' % p['key']
    ob['n64_piece'] = p['idx']
    ob['n64_seg'] = int(np.argmin(np.hypot(road_segs[:, 0] - c[0], road_segs[:, 2] - c[2])))


def road_segments():
    sys.path.insert(0, os.path.join(C.ROOT, 'tools', 'xtrack'))
    import n64road
    return n64road.parse(open(os.path.join(C.ROOT, 'Rush2049-Mac', 'Resources', 'data', 'res', '142_road_TRACK4.bin'), 'rb').read())['segs']


def n64_image(d, key):
    for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):
        if int(k) == key:
            a = np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(int(h), int(w), 4).astype(np.float32) / 255
            im = bpy.data.images.new('n64tex_%x' % key, int(w), int(h), alpha=True)
            im.pixels.foreach_set(a[::-1].ravel())
            return im, int(w), int(h)
    return None, 1, 1


def mesh_from(name, tris, uvs=None, uv_scale=(1, 1), flipv=True):
    vs, fs = [], []
    for t in tris:
        b = len(vs)
        vs += [S.b(tuple(q)) for q in t]
        fs.append((b, b + 1, b + 2))
    me = bpy.data.meshes.new(name)
    me.from_pydata(vs, [], fs)
    if uvs is not None:
        ul = me.uv_layers.new(name='UVMap')
        for poly, uv in zip(me.polygons, uvs):
            for li, q in zip(poly.loop_indices, uv):
                ul.data[li].uv = (q[0] / uv_scale[0], (1 - q[1] / uv_scale[1]) if flipv else q[1] / uv_scale[1])
    me.update()
    return me


def base():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    ps, d = pieces()
    segs = road_segments()
    col = bpy.data.collections.new('n64_base')
    sc.collection.children.link(col)
    mats = {}
    for p in ps:
        if p['key'] not in mats:
            im, w, h = n64_image(d, p['key'])
            m = bpy.data.materials.new('n64_%016x' % p['key'])
            m.use_nodes = True
            nt = m.node_tree
            for n in list(nt.nodes):
                if n.type != 'OUTPUT_MATERIAL':
                    nt.nodes.remove(n)
            out = next(n for n in nt.nodes if n.type == 'OUTPUT_MATERIAL')
            em, tr, mix = nt.nodes.new('ShaderNodeEmission'), nt.nodes.new('ShaderNodeBsdfTransparent'), nt.nodes.new('ShaderNodeMixShader')
            if im:
                t = nt.nodes.new('ShaderNodeTexImage')
                t.image = im
                t.interpolation = 'Closest'
                t.extension = 'MIRROR'
                nt.links.new(t.outputs['Color'], em.inputs['Color'])
                gt = nt.nodes.new('ShaderNodeMath')
                gt.operation = 'GREATER_THAN'
                gt.inputs[1].default_value = 0.5
                nt.links.new(t.outputs['Alpha'], gt.inputs[0])
                nt.links.new(gt.outputs[0], mix.inputs['Fac'])
            else:
                mix.inputs['Fac'].default_value = 1.0
            nt.links.new(tr.outputs[0], mix.inputs[1])
            nt.links.new(em.outputs[0], mix.inputs[2])
            nt.links.new(mix.outputs[0], out.inputs['Surface'])
            mats[p['key']] = (m, w, h)
        m, w, h = mats[p['key']]
        me = mesh_from('n64_%016x_%03d' % (p['key'], p['idx']), p['tris'], p['uvs'], (w, h))
        me.materials.append(m)
        ob = bpy.data.objects.new(me.name, me)
        piece_props(ob, p, segs)
        ob['n64_kind'] = p['kind']
        col.objects.link(ob)
    add_camera()
    sc.world = bpy.data.worlds.new('sky')
    sc.world.color = (0.02, 0.03, 0.12)
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = int(opt('--threads', '4'))
    sc.cycles.samples = 4
    sc.cycles.max_bounces = 0
    sc.view_settings.view_transform = 'Standard'
    sc.render.resolution_x, sc.render.resolution_y = 1280, 720
    sc.render.filepath = os.path.join(OUT, 'base_view.png')
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'base.blend'))
    bpy.ops.render.render(write_still=True)
    print('BASE pieces', len(ps), 'objects', len(col.objects))


if STAGE == 'base':
    base()


# ---------------------------------------------------------------- the remaster (new geometry and materials on the original's outlines)
# what each of the original's textures in this view is (read off the base render: reference only)
ROLE = {
    0xfcf42347fee8b9d9: 'road', 0x53ab51a762c94273: 'road', 0xad6e4008eb97e856: 'road',
    0xd9cdd6c7882e5d82: 'pavement', 0x2602d4e774b9758d: 'road', 0x3c5a401bc051ffc4: 'road', 0xd94461d5d70a356f: 'pavement', 0xeee5f209c51829b8: 'plaza',
    0x9d23a7c879f00371: 'grass', 0x3ff9b9145841e9a5: 'far_ground', 0x32cb6a77b706656f: 'pavement',   # (the last: concrete ground the facade builder took for a wall)
    0xe7f327177090157a: 'retaining_wall', 0x88860846c4b67f2d: 'fence',
    0x41711a7a961379d0: 'chevron', 0x49e34e91ae84d792: 'chevron_frame', 0x707571ccecbb7523: 'chevron_frame', 0xe5e55af3a9b651dd: 'chevron_frame',
    0x751e15adfd210ae3: 'tree', 0x18ba175ba2d14107: 'tree_wall', LAMP_SPRITE: 'lamp',
    0x12496cbe854befb4: 'hazard_band', 0xce0daf2ec2ad2ba1: 'sign',
}
# single pieces whose texture serves elsewhere as something else: the concrete strip in front of the chevron board is, in the
# original's frame, the road running on up to the board (full width, wet, the board's light in it)
ROLE_PIECE = {'n64_d9cdd6c7882e5d82_002': 'sidewalk_road'}
POLYHAVEN = os.path.join(ART)   # the CC0 sets prepared by gen_art.py (tools/rebuild/manifest.json: Poly Haven, CC0)


def img(path, colour=True):
    im = bpy.data.images.load(path, check_existing=True)
    if not colour:
        im.colorspace_settings.name = 'Non-Color'
    return im


def save_png(name, rgba):
    h, w = rgba.shape[:2]
    im = bpy.data.images.new(name, w, h, alpha=True)
    im.pixels.foreach_set(np.ascontiguousarray(rgba[::-1]).astype(np.float32).ravel())
    im.filepath_raw = os.path.join(TEX, name + '.png')
    im.file_format = 'PNG'
    im.save()
    return im


def chevron_textures(rng=None):
    """the chevron board's cell textures (albedo, emission)"""
    rng = rng or np.random.default_rng(7)
    # the chevron board, one cell (one chevron, its full height): a dark steel panel framed by seams, a bold "<" of LEDs (a dot
    # grid, the stroke's edges soft), a thin inner line of the same light
    N = 256
    yy, xx = (np.mgrid[0:N, 0:N].astype(np.float32) + 0.5) / N
    xx = 1.0 - xx   # ("<" as the board reads from the road)
    xc = 0.28 + 0.9 * np.abs(yy - 0.5)
    dist = np.abs(xx - xc)
    stroke = np.clip(1.0 - (dist - 0.17) / 0.02, 0, 1)
    dots = (((xx * 64) % 1 - 0.5) ** 2 + ((yy * 64) % 1 - 0.5) ** 2) < 0.16
    led = stroke * (0.55 + 0.45 * dots)
    seam = (xx < 0.02) | (xx > 0.98) | (yy < 0.03) | (yy > 0.97)
    a = np.ones((N, N, 4), np.float32)
    # (phase 1h lane 6: the board in the game's colours, from 4171's own texels: an olive panel (its commonest texels, 49,49,8) and
    # olive-yellow chevrons (its lit stroke, 189,181,66 -- not orange), the unlit stroke a dim olive as the texture draws its other
    # chevrons)
    panel = 0.17 + 0.015 * rng.random((N, N))   # (4171's commonest texels, 49,49,8: the board reads olive, not black)
    a[..., 0] = panel; a[..., 1] = panel; a[..., 2] = panel * 0.2
    a[seam, :3] = 0.015
    col = np.array([1.0, 0.96, 0.35])
    a[..., :3] = np.maximum(a[..., :3], led[..., None] * np.array([0.45, 0.45, 0.1]) * 0.75)   # (the unlit stroke: 49e3's dark olive)
    chev = save_png('of_chevron', a)
    em = np.ones((N, N, 4), np.float32)
    em[..., :3] = led[..., None] * col
    chev_e = save_png('of_chevron_emit', em)
    return chev, chev_e


def chevron_retexture():
    """(phase 1h lane 6) the scene's of_chevron (made by the v2 base stage) takes this code's board textures: the olive board"""
    m = bpy.data.materials.get('of_chevron')
    if not m:
        return
    chev, chev_e = chevron_textures()
    for n in m.node_tree.nodes:
        if n.type == 'TEX_IMAGE' and n.image:
            n.image = chev_e if n.image.name.startswith('of_chevron_emit') else chev
            n.image.pack()
    print('CHEVRON_RETEXTURE', chev.name, chev_e.name)


def make_textures():
    """the new textures this frame needs, drawn here (ours: no texel of the original's): the road's paint strip (laid out by the
    original's u: its lines where its lines are), a chain-link panel, the chevron board's light strip"""
    rng = np.random.default_rng(1429)
    # chain link: diamond mesh of wire, transparent between; a post and a bottom rail as the original's panel has them
    W, H = 256, 512
    yy, xx = np.mgrid[0:H, 0:W] / 20.0
    wire = (np.abs(((xx + yy) % 1.0) - 0.5) > 0.44) | (np.abs(((xx - yy) % 1.0) - 0.5) > 0.44)
    a = np.zeros((H, W, 4), np.float32)
    a[..., :3] = 0.8
    a[..., 3] = wire.astype(np.float32)
    a[:, :10, 3] = 1; a[:, :10, :3] = 0.55                                     # the post
    a[:12, :, 3] = 1; a[:12, :, :3] = 0.55                                     # the top rail
    a[-12:, :, 3] = 1; a[-12:, :, :3] = 0.55                                    # the bottom rail
    fence = save_png('of_chainlink', a)
    chev, chev_e = chevron_textures(rng)
    return fence, chev, chev_e


def sock(sockets, name, kind='RGBA'):
    """a node's socket by name and type (the Mix node has a float, a vector and a colour socket of each name)"""
    return next(x for x in sockets if x.name == name and x.type == kind)


# --paint-rails: the rails also in the road's paint layer and brighter steel (the in-game round of 2026-12-04); off: v2's road and rails
PAINT_RAILS = '--paint-rails' in argv
RAILS = {0xfcf42347fee8b9d9, 0x53ab51a762c94273}   # the road textures the cable car rails run through (at the same u)
GUTTER = {0xfcf42347fee8b9d9}
KERB = {0x3c5a401bc051ffc4, 0x2602d4e774b9758d}   # (their light edges are kerbs: concrete, not paint)
TRACKS = (104.0, 152.0)   # the cable car tracks' centre lines, in the road texture's mirrored texels (the original's rails at 97/111 and 145/159)
GAUGE = 1.067             # 3 ft 6 in


def road_paint(d, key):
    """our paint for one of the original's road textures, laid out as its markings are: where its texels are white or yellow
    (the layout only, read at its texel size, mirrored at u 128 as the game draws it), redrawn as clean paint lines at 8 times its
    resolution with rounded ends and wear, our colours; the rails, their slots and the gutters as bands at the u the original's
    have them"""
    for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):
        if int(k) == key:
            break
    w, h = int(w), int(h)
    t = np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(h, w, 4).astype(np.float32) / 255
    rgb = t[..., :3]
    mx, mn = rgb.max(-1), rgb.min(-1)
    white = (mn > 0.62) & (mx - mn < 0.16)
    yellow = (rgb[..., 0] > 0.45) & (rgb[..., 1] > 0.3) & (rgb[..., 2] < 0.3) & (rgb[..., 0] - rgb[..., 2] > 0.3)
    full = lambda m: np.concatenate([m, m[:, ::-1]], 1)   # mirrored: 2w across
    if key == 0xd9cdd6c7882e5d82:   # (plain concrete used as road: no markings; its light grain is not paint)
        white[:] = False
        yellow[:] = False
    if key in RAILS:   # (the rails' shine is not paint)
        white[:, 88:120] = False
        yellow[:, 88:120] = False
    white, yellow = full(white), full(yellow)
    S_ = 8
    def up(m):
        u = np.kron(m.astype(np.float32), np.ones((S_, S_), np.float32))
        k_ = np.exp(-0.5 * (np.arange(-6, 7) / 2.5) ** 2); k_ /= k_.sum()
        u = np.apply_along_axis(lambda r: np.convolve(np.pad(r, 6, mode='wrap'), k_, 'valid'), 1, u)
        u = np.apply_along_axis(lambda r: np.convolve(np.pad(r, 6, mode='wrap'), k_, 'valid'), 0, u)
        return np.clip((u - 0.5) * 4 + 0.5, 0, 1)
    W, H = 2 * w * S_, h * S_
    a = np.zeros((H, W, 4), np.float32)
    x = (np.arange(W) + 0.5) / S_
    def band(u0, u1, col):
        m = (x >= u0) & (x < u1)
        a[:, m, :3] = col
        a[:, m, 3] = 1.0
    if key in GUTTER:
        band(0, 9.5, (0.34, 0.34, 0.36)); band(2 * w - 9.5, 2 * w, (0.34, 0.34, 0.36))
    if key in RAILS:
        # the tracks' bed: a concrete strip either side of each track (the rails, the grooves and the slot are geometry: see
        # cable_tracks), with a darker joint at its edges
        for c in TRACKS:
            band(c - 13, c + 13, (0.40, 0.39, 0.37))
            band(c - 13.4, c - 13, (0.12, 0.12, 0.12)); band(c + 13, c + 13.4, (0.12, 0.12, 0.12))
            # the rails as the paint layer carries them too (the original's read from far off as its texels' bright lines; a 6.5 cm
            # strip of geometry alone thins to nothing past 15 m): each rail's polished head, its flangeway groove inside it, the
            # cable slot's lips and slot; at the gauge (14 of the original's texels: 3 ft 6 in)
            for side in ((-1, 1) if PAINT_RAILS else ()):
                r_ = c + side * 7.0
                band(r_ - 0.45, r_ + 0.45, (0.74, 0.74, 0.76))
                g0 = r_ - side * 0.45
                band(min(g0, g0 - side * 0.5), max(g0, g0 - side * 0.5), (0.03, 0.03, 0.03))
            if PAINT_RAILS:
                band(c - 0.75, c - 0.2, (0.6, 0.6, 0.62)); band(c + 0.2, c + 0.75, (0.6, 0.6, 0.62)); band(c - 0.2, c + 0.2, (0.02, 0.02, 0.02))
    wcol = (0.45, 0.45, 0.43) if key in KERB else (0.86, 0.86, 0.84)
    for m, col in ((up(white), wcol), (up(yellow), (0.95, 0.66, 0.06))):
        a[..., :3] = a[..., :3] * (1 - m[..., None]) + np.array(col) * m[..., None]
        a[..., 3] = np.maximum(a[..., 3], m)
    rng = np.random.default_rng(key & 0xffff)
    a[..., :3] *= (1 + rng.normal(0, 0.05, (H, W, 1)))
    keep = np.zeros(W, bool)   # (the rails and slots: not worn away)
    if key in RAILS:
        for c in TRACKS:
            keep |= np.abs(x - c) < 7.9
    a[..., 3] = np.where(keep[None, :], a[..., 3], a[..., 3] * np.clip(1 - rng.random((H, W)) ** 6 * 0.6, 0, 1))   # worn
    return save_png('of_road_paint_%016x' % key, np.clip(a, 0, 1)), w, h


def pbr(name, tid, tile, tint=(1, 1, 1), rough=0.7, metal=0.0, world=True, root=None):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    b.inputs['Roughness'].default_value = rough
    b.inputs['Metallic'].default_value = metal
    if tid:
        tc = nt.nodes.new('ShaderNodeTexCoord')
        mp = nt.nodes.new('ShaderNodeMapping')
        mp.inputs['Scale'].default_value = (1 / tile, 1 / tile, 1 / tile)
        nt.links.new(tc.outputs['Object' if world else 'UV'], mp.inputs['Vector'])
        def tex(suffix, colour=True):
            t = nt.nodes.new('ShaderNodeTexImage')
            t.image = img(os.path.join(root or POLYHAVEN, f'{tid}_{suffix}.png'), colour)
            t.projection = 'BOX'
            t.projection_blend = 0.25
            nt.links.new(mp.outputs['Vector'], t.inputs['Vector'])
            return t
        a = tex('albedo')
        mix = nt.nodes.new('ShaderNodeMix'); mix.data_type = 'RGBA'; mix.blend_type = 'MULTIPLY'
        mix.inputs['Factor'].default_value = 1.0
        sock(mix.inputs, 'B').default_value = (*tint, 1)
        nt.links.new(a.outputs['Color'], sock(mix.inputs, 'A'))
        nt.links.new(sock(mix.outputs, 'Result'), b.inputs['Base Color'])
        n = tex('normal', False)
        nm = nt.nodes.new('ShaderNodeNormalMap')
        nt.links.new(n.outputs['Color'], nm.inputs['Color'])
        nt.links.new(nm.outputs['Normal'], b.inputs['Normal'])
        r = tex('rough', False)
        mr = nt.nodes.new('ShaderNodeMath'); mr.operation = 'MULTIPLY'; mr.inputs[1].default_value = rough / 0.6
        nt.links.new(r.outputs['Color'], mr.inputs[0])
        nt.links.new(mr.outputs[0], b.inputs['Roughness'])
    else:
        b.inputs['Base Color'].default_value = (*tint, 1)
    return m


def slab_material(name, grey, slab):
    """a city sidewalk (ours, drawn here): light grey concrete slabs `slab` m square in world space, 9 mm joints, a scored line across
    each slab's middle, each slab its own tone, the grain of a CC0 brushed concrete, wear and old stains; matte (roughness 0.75-0.9,
    damp patches to 0.55, never a mirror); the joints as grooves in its normal map. grey: the slabs' sRGB grey"""
    N = 1024
    P = 2 * slab                       # the tile: 2 x 2 slabs
    yy, xx = (np.mgrid[0:N, 0:N] + 0.5) / N * P
    rng = np.random.default_rng(zlib.crc32(name.encode()))
    im = img(os.path.join(POLYHAVEN, 'brushed_concrete_albedo.png'))
    dw, dh = im.size
    det = np.empty(dw * dh * 4, np.float32)
    im.pixels.foreach_get(det)
    det = det.reshape(dh, dw, 4)[..., :3].mean(-1)
    gy = (yy / 1.5 * dh).astype(int) % dh
    gx = (xx / 1.5 * dw).astype(int) % dw
    grain = det[gy, gx] / max(float(det.mean()), 1e-4)
    sx, sy = (xx // slab).astype(int), (yy // slab).astype(int)
    tone = (1 + rng.normal(0, 0.05, (2, 2)))[sy, sx]
    fx, fy = xx % slab, yy % slab
    dj = np.minimum(np.minimum(fx, slab - fx), np.minimum(fy, slab - fy))   # to the joint
    joint = np.clip(1 - (dj - 0.0045) / 0.003, 0, 1)
    ds = np.abs(fy - slab / 2)
    score = np.clip(1 - (ds - 0.0015) / 0.002, 0, 1) * 0.5
    nz = np.zeros((N, N))
    for f_, a_ in ((4, 0.5), (9, 0.3), (21, 0.2)):   # (a periodic noise: sums of waves of whole periods)
        for _ in range(4):
            kx, ky, ph = rng.integers(1, f_ + 1), rng.integers(-f_, f_ + 1), rng.uniform(0, 6.3)
            nz += a_ * np.sin(2 * np.pi * (kx * xx + ky * yy) / P + ph) / 4
    stain = np.clip((nz - 0.25) * 3, 0, 1)
    srgb2lin = lambda c: np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    lin2srgb = lambda c: np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(np.maximum(c, 0), 1 / 2.4) - 0.055)
    base = float(srgb2lin(grey)) * tone * (0.65 + 0.35 * grain) * (1 - 0.25 * stain) * (1 - 0.7 * joint) * (1 - 0.3 * score)
    spots = rng.random((N, N)) > 0.99985   # (old gum)
    base[spots] *= 0.55
    alb = np.repeat(lin2srgb(np.clip(base, 0, 1))[..., None], 3, -1) * np.array([1.0, 1.0, 1.02])
    rough = np.clip(0.85 - 0.3 * np.clip((nz - 0.35) * 4, 0, 1) + 0.05 * (grain - 1), 0.55, 0.95)
    h = -(joint * 1.0 + score * 0.4) + 0.08 * grain
    gx_, gy_ = np.gradient(h, axis=1), np.gradient(h, axis=0)
    nrm = np.stack([-gx_ * 6, gy_ * 6, np.ones_like(h)], -1)
    nrm /= np.linalg.norm(nrm, axis=-1, keepdims=True)
    for nm, a, colour in ((name + '_albedo', alb, True), (name + '_normal', nrm * 0.5 + 0.5, False), (name + '_rough', np.repeat(rough[..., None], 3, -1), False)):
        rgba = np.ones((N, N, 4), np.float32)
        rgba[..., :3] = a
        save_png(nm, rgba)
    return pbr(name, name, P, (1, 1, 1), 0.6, root=TEX)   # (rough 0.6: its roughness map as it is)


def road_material(paint, name='of_road'):
    """the road: the paint strip on the original's uv (its lines where its lines are) over real asphalt (Poly Haven asphalt_02 in
    world space: grain, normal), wet: low roughness, puddles where the noise lies low"""
    # (lane 7: darker and warmer, as GL draws the road -- its texels under the road's dark violet-brown vertex light (62, 51, 69); GL's
    # road reads (31, 23, 20) at field 1150 where ours read light grey (42, 43, 46))
    m = pbr(name, 'asphalt_02', 4.0, (0.36, 0.32, 0.31), 0.2)
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    mul = next(n for n in nt.nodes if n.type == 'MIX')
    uv = nt.nodes.new('ShaderNodeUVMap'); uv.uv_map = 'UVMap'
    t = nt.nodes.new('ShaderNodeTexImage'); t.image = paint; t.extension = 'REPEAT'
    nt.links.new(uv.outputs['UV'], t.inputs['Vector'])
    over = nt.nodes.new('ShaderNodeMix'); over.data_type = 'RGBA'
    nt.links.new(sock(mul.outputs, 'Result'), sock(over.inputs, 'A'))
    nt.links.new(t.outputs['Color'], sock(over.inputs, 'B'))
    nt.links.new(t.outputs['Alpha'], sock(over.inputs, 'Factor', 'VALUE'))
    nt.links.new(sock(over.outputs, 'Result'), b.inputs['Base Color'])
    # puddles: low places of a noise, glossy and darker
    tc = nt.nodes.new('ShaderNodeTexCoord')
    nz = nt.nodes.new('ShaderNodeTexNoise'); nz.inputs['Scale'].default_value = 0.08; nz.inputs['Detail'].default_value = 4
    nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
    rr = nt.nodes.new('ShaderNodeMapRange')
    rr.inputs['From Min'].default_value, rr.inputs['From Max'].default_value = 0.45, 0.55
    rr.inputs['To Min'].default_value, rr.inputs['To Max'].default_value = 0.07, 0.3   # (lane 7: wetter: GL's strong reflections)
    nt.links.new(nz.outputs['Fac'], rr.inputs['Value'])
    nt.links.new(rr.outputs['Result'], b.inputs['Roughness'])
    return m


def tagged(name, me, mat, src, col, extra=None):
    if mat is not None:
        me.materials.append(mat)
    ob = bpy.data.objects.new(name, me)
    for k in ('n64_tex', 'n64_piece', 'n64_seg'):
        ob[k] = src[k]
    ob['replaces'] = src.name
    if extra:
        for k, v in extra.items():
            ob[k] = v
    col.objects.link(ob)
    return ob


def world_tris(src):
    mw = src.matrix_world
    me = src.data
    return [[mw @ me.vertices[i].co for i in p.vertices] for p in me.polygons], me


def copy_mesh(src, name, uv_scale=None):
    me = src.data.copy()
    me.name = name
    me.materials.clear()
    if uv_scale:
        ul = me.uv_layers[0]
        for d in ul.data:
            d.uv = (d.uv[0] * uv_scale[0], d.uv[1] * uv_scale[1])
    return me


def street_sides(base_col):
    """each building piece's faces: which side is the street (the game's own wheel ground query finds drivable ground at the face's
    foot on that side: tools/rebuild/keepout_flags.py --ground, through a Python with numpy and scipy). The facade builders put windows,
    set-backs and projections on that side; a face seen from the frame's camera with the street behind it (the lap comes back past it
    there) is no longer built inside out"""
    import subprocess
    pieces = [o for o in base_col.objects if ROLE_PIECE.get(o.name, ROLE.get(int(o['n64_tex'], 16))) is None]
    asks, where = [], []
    for o in pieces:
        for gi, t in enumerate(F.street_sides(o)):
            if t is None:
                continue
            where.append((o.name, gi, t[2], len(asks), len(t[0])))
            asks += [S.game(tuple(q)) for q in t[0]] + [S.game(tuple(q)) for q in t[1]]
    if not asks:
        return {}
    src, dst = os.path.join(TEX, '_street_in.npy'), os.path.join(TEX, '_street_out.npy')
    np.save(src, np.array(asks, np.float64))
    py = opt('--pil-python', os.environ.get('REBUILD_PYTHON', 'python3'))
    r = subprocess.run([py, '-I', os.path.join(HERE, 'keepout_flags.py'), src, dst, '--ground'], capture_output=True, text=True)
    print(r.stdout.strip() or r.stderr[-400:])
    if not os.path.exists(dst):
        return {}
    ok = np.load(dst)[:, 0]
    out = {}
    for name, gi, n0, at, m in where:
        lst = out.setdefault(name, [])
        while len(lst) <= gi:
            lst.append(None)
        lst[gi] = (bool(ok[at:at + m].any()), bool(ok[at + m:at + 2 * m].any()), n0)
    os.remove(src); os.remove(dst)
    flips = sum(1 for v in out.values() for t in v if t and t[0] != t[1])
    print('STREET sides', len(where), 'faces;', flips, 'with drivable ground on one side only')
    return out


def remaster():
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'base.blend'), load_ui=False)
    sc = bpy.context.scene
    base_col = bpy.data.collections['n64_base']
    col = bpy.data.collections.new('remaster')
    sc.collection.children.link(col)
    fence_t, chev_t, chev_e = make_textures()
    M = {
        'pavement': slab_material('of_pavement', 0.62, 1.35),
        'plaza': slab_material('of_plaza', 0.5, 1.5),
        'grass': pbr('of_grass', 'leafy_grass', 2.0, (0.9, 1.4, 0.6), 0.85),
        'far_ground': pbr('of_far', 'brushed_concrete', 8.0, (0.25, 0.27, 0.3), 0.8),
        'retaining_wall': pbr('of_wall', 'concrete_wall_003', 2.6, (0.55, 0.6, 0.55), 0.8),
        'facade': None,
    }
    tw = {}
    # the original's texture sizes (its uv are in its texels)
    sizes = {}
    d = np.load(DUMP, allow_pickle=True)
    for k, w, h in zip(d['texkeys'], d['texw'], d['texh']):
        sizes[int(k)] = (int(w), int(h))
    fam = NR.texture_info(d)
    street = street_sides(base_col)
    trees, lamps, frames, chevrons = [], [], [], []
    grass_obs = []
    fac_obs = []
    for src in list(base_col.objects):
        key = int(src['n64_tex'], 16)
        role = ROLE_PIECE.get(src.name, ROLE.get(key))
        w, h = sizes.get(key, (1, 1))
        if role == 'chevron_frame':
            frames.append(src)
            continue   # (the original animates its chevrons through four textures over one board: ours is one board)
        if role == 'sidewalk_road':
            sidewalk_and_road(src, d, M, col)
            continue
        if role in ('road',):
            # the base's uv are the original's normalised by its size (u 0..2 across: mirrored); our paint spans the mirrored 2w
            if key not in M:
                img_, w_, h_ = road_paint(d, key)
                M[key] = road_material(img_, 'of_road_%016x' % key)
            me = copy_mesh(src, 'of_' + src.name, (0.5, 1.0))
            tagged(me.name, me, M[key], src, col)
            if key in RAILS:
                cable_tracks(src, w, col)
        elif role in ('pavement', 'plaza', 'grass', 'far_ground', 'retaining_wall'):
            ob = tagged('of_' + src.name, copy_mesh(src, 'of_' + src.name), M[role], src, col)
            if role == 'pavement':
                kerb(ob, src, col)   # (its edges along the road: a kerb, its gutter)
            if role == 'grass':
                grass_obs.append(ob)   # (the blades last: after every operator, which would re-evaluate them)
        elif role == 'fence':
            build_fence(src, col)
        elif role == 'chevron':
            me = copy_mesh(src, 'of_' + src.name)
            if 'of_chevron' not in M:
                m = bpy.data.materials.new('of_chevron')
                m.use_nodes = True
                nt = m.node_tree
                b = nt.nodes['Principled BSDF']
                # the original's uv on this board: u across its height (0..2, the height once), v along it (a chevron each 40 of its
                # 128 texels)
                uvn = nt.nodes.new('ShaderNodeUVMap'); uvn.uv_map = 'UVMap'
                sep = nt.nodes.new('ShaderNodeSeparateXYZ')
                nt.links.new(uvn.outputs['UV'], sep.inputs[0])
                mx = nt.nodes.new('ShaderNodeMath'); mx.operation = 'MULTIPLY'; mx.inputs[1].default_value = 128 / 40.0
                my = nt.nodes.new('ShaderNodeMath'); my.operation = 'MULTIPLY'; my.inputs[1].default_value = 0.5
                nt.links.new(sep.outputs['Y'], mx.inputs[0])
                nt.links.new(sep.outputs['X'], my.inputs[0])
                cb = nt.nodes.new('ShaderNodeCombineXYZ')
                nt.links.new(mx.outputs[0], cb.inputs['X'])
                nt.links.new(my.outputs[0], cb.inputs['Y'])
                t = nt.nodes.new('ShaderNodeTexImage'); t.image = chev_t
                te = nt.nodes.new('ShaderNodeTexImage'); te.image = chev_e
                for tt in (t, te):
                    nt.links.new(cb.outputs[0], tt.inputs['Vector'])
                nt.links.new(t.outputs['Color'], b.inputs['Base Color'])
                nt.links.new(te.outputs['Color'], b.inputs['Emission Color'])
                b.inputs['Emission Strength'].default_value = float(opt('--chevron', CHEVRON_EMIT))
                b.inputs['Roughness'].default_value = 0.35
                b.inputs['Metallic'].default_value = 0.6
                M['of_chevron'] = m
            ob = tagged(me.name, me, M['of_chevron'], src, col)
            chevrons.append(ob)
            chevron_light(ob, col)
        elif role == 'tree' or role == 'tree_wall':
            trees.append((src, role))
        elif role == 'lamp':
            lamps.append(src)
        elif role in ('sign', 'hazard_band'):
            sign_board(src, role, col)
        else:
            # a building face: the original's facade at this spot, remastered (oneframe_facade.py): from its structural spec
            # where it has one (storeys, bays, openings, cornices read off the original), else from its windows found in it
            seed = zlib.crc32(src.name.encode()) & 0xffff
            if key in F.STRUCT:
                if ('sfac', key) not in M:
                    M[('sfac', key)] = F.struct_materials('%016x' % key, tex_array(d, key), F.STRUCT[key], pbr, ART)[:2]
                mats, kind = M[('sfac', key)]
                res = F.build_struct('of_' + src.name, src, key, tex_array(d, key), camera()[0], mats, seed=seed, street=street.get(src.name))
                if res:
                    fac_obs.append(tagged(res[0].name, res[0], None, src, col, {'facade_kind': kind, 'windows': res[1]}))
                    continue
            if ('fac', key) not in M:
                sp = F.spec(tex_array(d, key))
                gs = F.face_groups(src)
                tile_m = (float(np.median([g['T'].length for g in gs])), float(np.median([g['B'].length for g in gs]))) if gs else (4.0, 12.0)
                M[('fac', key)] = (sp,) + F.materials('%016x' % key, sp, pbr, ART, facade_src(d, key), tile_m, TEX)
            sp, mats, kind = M[('fac', key)]
            me, nwin = F.build('of_' + src.name, src, sp, camera()[0], mats, seed=seed, street=street.get(src.name))
            ob = tagged(me.name, me, None, src, col, {'facade_kind': kind, 'windows': nwin})
            fac_obs.append(ob)
    centre = lambda o: sum((o.matrix_world @ v.co for v in o.data.vertices), Vector()) / len(o.data.vertices)
    for ob in chevrons:   # the board's other animation frames: the same faces, replaced by the same board
        c = centre(bpy.data.objects[ob['replaces']])
        same = [f.name for f in frames if (centre(f) - c).length < 0.5]
        ob['replaces_all'] = ','.join([ob['replaces']] + same)
    build_trees(trees, col)
    build_lamps(lamps, col)
    for ob in grass_obs:
        grass_blades(ob)
    lighting(sc)
    facade_lights(fac_obs, col)
    for o in base_col.objects:
        o.hide_render = True
        o.hide_viewport = True
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'remaster.blend'))
    print('REMASTER objects', len(col.objects))


def facade_material(fam, inf):
    """a building's new facade: our window wall at real scale (gen_art skyline facade tiles: frames, glass with the sky in it, rooms
    lit in clusters), in the family of the original's texture"""
    kind = {'glass': 'glass', 'concrete': 'concrete', 'brick': 'brick', 'brick_brown': 'brick', 'stucco': 'apartment',
            'stucco_warm': 'apartment', 'stucco_colour': 'apartment', 'sign': 'concrete', 'grass': 'concrete'}.get(fam, 'concrete')
    name = 'of_facade_' + kind
    m = bpy.data.materials.get(name)
    if m:
        return m
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    tc = nt.nodes.new('ShaderNodeTexCoord')
    mp = nt.nodes.new('ShaderNodeMapping'); mp.inputs['Scale'].default_value = (1 / 12.0, 1 / 12.0, 1 / 28.0)
    nt.links.new(tc.outputs['Object'], mp.inputs['Vector'])
    for suffix, sock in (('albedo', 'Base Color'), ('emit', 'Emission Color')):
        t = nt.nodes.new('ShaderNodeTexImage')
        t.image = img(os.path.join(ART, f'skyline_{kind}_{suffix}.png'))
        t.projection = 'BOX'
        nt.links.new(mp.outputs['Vector'], t.inputs['Vector'])
        nt.links.new(t.outputs['Color'], b.inputs[sock])
    b.inputs['Emission Strength'].default_value = 3.0
    b.inputs['Roughness'].default_value = 0.15 if kind == 'glass' else 0.75
    return m


def fence_posts(src, col):
    """the fence's posts: a steel tube at every vertical edge of the original's panel strip"""
    me = src.data
    mw = src.matrix_world
    pts = [mw @ v.co for v in me.vertices]
    cols_ = {}
    for p in pts:
        k = (round(p.x, 1), round(p.y, 1))
        cols_.setdefault(k, []).append(p.z)
    bm = bmesh.new()
    for (x, y), zs in cols_.items():
        if max(zs) - min(zs) < 1.0:
            continue
        r = bmesh.ops.create_cone(bm, cap_ends=True, segments=10, radius1=0.04, radius2=0.04, depth=max(zs) - min(zs))
        bmesh.ops.translate(bm, verts=r['verts'], vec=(x, y, (max(zs) + min(zs)) / 2))
    pm = bpy.data.meshes.new('of_fenceposts_' + src.name)
    bm.to_mesh(pm)
    bm.free()
    m = bpy.data.materials.get('of_steel') or pbr('of_steel', None, 1, (0.3, 0.31, 0.33), 0.35, 0.9)
    tagged(pm.name, pm, m, src, col)


CHEVRON_EMIT = '1.6'   # the chevron boards' emission strength (render's --chevron overrides it)
# (phase 1h lane 6) the boards' light is the game's animation: four textures over one board in turn -- 49e3 every chevron dim, 4171
# the last of its three lit, e5e5 the last two, 7075 all three -- a chase of 63.75 fields (the GL captures 1147-1753: the lit
# chevrons' pixel count builds up and falls at 1189, 1252, 1315, 1381 and 1444), the same for every board: field 1387 shows them all
# dim, 1150 one in three lit, 1429 all lit, as GL does. A lit chevron's emission is CHEVRON_LIT, a dim one's CHEVRON_DIM of it
CHEVRON_CHASE = (1379.5, 63.75)   # a reset field (the drop between 1378 and 1381), the period
CHEVRON_LIT = float(os.environ.get('CHEVRON_LIT', '7.0'))   # (14 read white-hot: AgX takes a lit chevron to white; 8 keeps GL's yellow)
CHEVRON_LIGHT = float(os.environ.get('CHEVRON_LIGHT', '1.0'))   # (lane 7: the board's area light on the street, scaled)
CHEVRON_BASE = float(os.environ.get('CHEVRON_BASE', '2.0'))   # (the board's own texels, fullbright)
CHEVRON_DIM = 0.04   # (0.02 still read as yellow strokes at 1387 where GL draws them dark olive)


def chevron_lit_count(field):
    f0, per = CHEVRON_CHASE
    return min(3, int(4 * (((field - f0) % per) / per)))


def chevron_chase(m, nlit):
    """the board's chevrons lit as the game's texture of the chase draws them (CHEVRON_CHASE): of each texture period's three
    chevrons the last nlit lit, the rest at CHEVRON_DIM. Our board's cells are a chevron each 40 of the period's 128 texels; a cell
    takes the state of the texture's chevron under its middle"""
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    te = next(n for n in nt.nodes if n.type == 'TEX_IMAGE' and n.image and n.image.name.startswith('of_chevron_emit'))
    mx = next(n for n in nt.nodes if n.type == 'MATH' and n.operation == 'MULTIPLY' and abs(n.inputs[1].default_value - 128 / 40.0) < 1e-6)
    def math_(op, *vals):
        n = nt.nodes.new('ShaderNodeMath'); n.operation = op
        for i, v in enumerate(vals):
            if isinstance(v, (int, float)):
                n.inputs[i].default_value = v
            else:
                nt.links.new(v, n.inputs[i])
        return n.outputs[0]
    cell = math_('FLOOR', mx.outputs[0])
    t = math_('FRACT', math_('DIVIDE', math_('ADD', cell, 0.5), 128 / 40.0))
    j = math_('FLOOR', math_('MULTIPLY', t, 3.0))
    lit = math_('GREATER_THAN', j, 2.5 - nlit)
    k = math_('MULTIPLY_ADD', lit, 1.0 - CHEVRON_DIM, CHEVRON_DIM)
    # (the game draws the board fullbright -- its vertex colours white, its texels as they are: GL's panel olive and its dim
    # chevrons olive at 1387, never black under the night -- so the board is light, not lit: the board's texels (the albedo
    # image) at CHEVRON_BASE, its lit chevrons' light added at CHEVRON_LIT)
    ta = next(n for n in nt.nodes if n.type == 'TEX_IMAGE' and n.image and n.image is not te.image)
    lit_c = nt.nodes.new('ShaderNodeMix'); lit_c.data_type = 'RGBA'; lit_c.blend_type = 'MULTIPLY'
    lit_c.inputs['Factor'].default_value = 1.0
    nt.links.new(te.outputs['Color'], lit_c.inputs[6])
    nt.links.new(lit, lit_c.inputs[7])
    em1 = nt.nodes.new('ShaderNodeEmission'); em1.inputs['Strength'].default_value = CHEVRON_BASE
    nt.links.new(ta.outputs['Color'], em1.inputs['Color'])
    em2 = nt.nodes.new('ShaderNodeEmission'); em2.inputs['Strength'].default_value = CHEVRON_LIT
    nt.links.new(lit_c.outputs[2], em2.inputs['Color'])
    ad = nt.nodes.new('ShaderNodeAddShader')
    nt.links.new(em1.outputs[0], ad.inputs[0]); nt.links.new(em2.outputs[0], ad.inputs[1])
    out = next(n for n in nt.nodes if n.type == 'OUTPUT_MATERIAL')
    nt.links.new(ad.outputs[0], out.inputs['Surface'])


def chevron_light(ob, col, eye=None):
    """the board's light on the wet road: an area light in front of it, its size and colour"""
    bb = [ob.matrix_world @ Vector(c) for c in ob.bound_box]
    c = sum(bb, Vector()) / 8
    me = ob.data
    n = sum((p.normal * p.area for p in me.polygons), Vector()).normalized()
    if eye is None:
        eye, *_ = camera()
    if (eye - c).dot(n) < 0:
        n = -n
    ld = bpy.data.lights.new('of_chevron_light', 'AREA')
    ld.shape = 'RECTANGLE'
    ld.size = max(0.5, (max(p.x for p in bb) - min(p.x for p in bb)) * 0.9 + (max(p.y for p in bb) - min(p.y for p in bb)) * 0.9)
    ld.size_y = max(0.5, max(p.z for p in bb) - min(p.z for p in bb))
    ld.energy = 15.0 * ld.size * float(opt('--chevron', CHEVRON_EMIT)) / 1.6   # (the board's light follows its emission)
    ld.color = (1.0, 0.95, 0.35)
    lo = bpy.data.objects.new('of_chevron_light', ld)
    lo.location = c + n * 0.4
    lo.rotation_euler = n.to_track_quat('-Z', 'Y').to_euler()
    for k in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces'):
        lo[k] = ob[k]
    col.objects.link(lo)


def conifer(G, base, h, seed):
    """a tall conifer (the forest walls' trees): a straight tapering trunk; whorls of branches up it, longest low, sloping down
    and out, each carrying fronds (leaf cards) along it; a dark solid cone inside for the crown's mass"""
    import random
    r = random.Random(seed)
    B = _build()
    B.tube(G, base, base + Vector((0, 0, h)), 0.025 * h + 0.05, 0.03, 'bark', 7)
    R0 = 0.2 * h * r.uniform(0.85, 1.15)
    z1 = h * r.uniform(0.12, 0.22)
    # the crown's mass: a cone, slightly lumpy
    seg = 9
    ring = lambda z, rad: [base + Vector((math.cos(2 * math.pi * j / seg) * rad * r.uniform(0.85, 1.1), math.sin(2 * math.pi * j / seg) * rad * r.uniform(0.85, 1.1), z)) for j in range(seg)]
    lo_ = ring(z1 + 0.4, R0 * 0.62)
    top = base + Vector((0, 0, h * 0.97))
    for j in range(seg):
        G.quad([lo_[j], lo_[(j + 1) % seg], top], 'foliage')
    G.quad(list(reversed(lo_)), 'foliage')
    tiers = max(5, int((h - z1) / 0.75))
    for i in range(tiers):
        t = i / tiers
        z = z1 + (h - z1) * t
        L = R0 * (1 - t) ** 0.95 + 0.25
        nb = 7 if t < 0.6 else 5
        ph = r.uniform(0, math.tau)
        for j in range(nb):
            ang = ph + math.tau * j / nb + r.uniform(-0.2, 0.2)
            d = Vector((math.cos(ang), math.sin(ang), -r.uniform(0.15, 0.45))).normalized()
            p0 = base + Vector((0, 0, z))
            for q in range(3):
                pp = p0 + d * L * (0.15 + 0.3 * q)
                fd = (d + Vector((r.uniform(-0.4, 0.4), r.uniform(-0.4, 0.4), -0.35))).normalized()
                B.frond(G, pp, fd, L * r.uniform(0.45, 0.65), r)


_B = []


def _build():
    if not _B:
        sys.argv = [sys.argv[0], '--', 'import', OUT, '--art', ART]   # (build.py reads its argv on import)
        import importlib
        _B.append(importlib.import_module('build'))
    return _B[0]


FOREST = [('forest_tall', 3), ('forest_mid', 3), ('forest_small', 1)]   # the forest walls' front row: the pack's conifers
FAR = [('forest_far_1', 1), ('forest_far_3', 1), ('forest_far_4', 1), ('forest_far_6', 1), ('forest_far_7', 1), ('forest_far_8', 1)]
STREET = [('broad_green04', 2), ('broad_stylized01', 1)]            # the tree sprites: street broadleaves


def build_trees(trees, col):
    """our trees where the original's stand, from the owner's tree packs (tools/rebuild/tree_assets.py: obj and fbx only; the
    choice is tools/remaster/tree_models.py's for these tree textures): a street tree at each tree sprite's foot at its height;
    along each forest wall's foot (each face's lowest edge, so walls on the slope keep theirs all the way) conifers every 3.4 m as
    tall as the wall stands there, and behind them two rows of the pack's far trees, taller. Each tree an instance of its model
    (shared mesh), turned and sized at random about the original's height."""
    import random
    import tree_assets as TA
    tcol = bpy.data.collections.new('tree_templates')
    bpy.context.scene.collection.children.link(tcol)
    tpl = TA.load([n for n, _ in FOREST + FAR + STREET])
    for o in tpl.values():
        for c in o.users_collection:
            c.objects.unlink(o)
        tcol.objects.link(o)
        o.hide_render = True
        o.hide_viewport = True
    eye, *_ = camera()
    r = random.Random(1429)
    pick = lambda lst: r.choices([n for n, _ in lst], [w_ for _, w_ in lst])[0]
    n = 0

    def place(src, name, p, h):
        nonlocal n
        t = tpl[name]
        ob = bpy.data.objects.new(f'of_tree_{n:03d}_{name}', t.data)
        s_ = h / t['height']
        ob.scale = (s_ * r.uniform(0.9, 1.1), s_ * r.uniform(0.9, 1.1), s_)
        ob.rotation_euler = (0, 0, r.uniform(0, math.tau))
        ob.location = p
        for k in ('n64_tex', 'n64_piece', 'n64_seg'):
            ob[k] = src[k]
        ob['replaces'] = src.name
        ob['model'] = name
        col.objects.link(ob)
        n += 1

    for src, role in trees:
        mw = src.matrix_world
        vs = [mw @ v.co for v in src.data.vertices]
        z0 = min(v.z for v in vs)
        h = max(v.z for v in vs) - z0
        if role == 'tree':
            foot = [v for v in vs if v.z < z0 + 0.3]
            c = sum(foot, Vector()) / len(foot)
            place(src, pick(STREET), Vector((c.x, c.y, z0)), max(5.0, h * r.uniform(0.92, 1.02)))
            continue
        spots = []
        for poly in src.data.polygons:
            P = [mw @ src.data.vertices[i].co for i in poly.vertices]
            top = max(q.z for q in P)
            edges = [(P[i], P[(i + 1) % len(P)]) for i in range(len(P))]
            edges = [e for e in edges if (e[0].xy - e[1].xy).length > 0.5]
            if not edges:
                continue
            e0, e1 = min(edges, key=lambda e: e[0].z + e[1].z)
            if top - max(e0.z, e1.z) < 3.0:
                continue
            along = (e1 - e0); along.z = 0
            back = Vector((-along.y, along.x, 0)).normalized()
            if back.dot((e0 + e1) / 2 - eye) < 0:
                back = -back
            L = along.length
            for row, (off, step) in enumerate(((0.0, 3.4), (4.5, 4.2), (9.0, 4.6))):
                k = max(1, int(L / step))
                for i in range(k):
                    t = (i + 0.5 + 0.37 * row) / k
                    if t > 1:
                        continue
                    q = e0.lerp(e1, t)
                    if any((q.xy - o_.xy).length < step * 0.75 and r_ == row for o_, r_, *_ in spots):
                        continue
                    spots.append((q, row, back, top - q.z, off))
        for q, row, back, hh, off in spots:
            p = q + back * (off + r.uniform(-0.8, 0.8)) + Vector((-back.y, back.x, 0)) * r.uniform(-0.6, 0.6)
            name = pick(FOREST) if row == 0 else pick(FAR)
            place(src, name, Vector((p.x, p.y, q.z - 0.2)), max(6.0, hh * (1.0 + 0.12 * row) * r.uniform(0.85, 1.08)))
    print('trees', n)


def build_lamps(lamps, col):
    """our street lights where the original's lamp sprites stand (its crossed sprites: one lamp each place): a tapered steel mast
    to the sprite's height, the original's curved arm out over the road to a bell-housed head (its warm light down on the road and the grass), and
    the original's amber glow low on the mast as a lit amber sleeve"""
    eye, *_ = camera()
    groups = []
    for src in lamps:
        mw = src.matrix_world
        vs = [mw @ v.co for v in src.data.vertices]
        c = sum(vs, Vector()) / len(vs)
        for g in groups:
            if (g['c'].xy - c.xy).length < 2.0:
                g['src'].append(src)
                g['vs'] += vs
                break
        else:
            groups.append({'c': c, 'src': [src], 'vs': vs})
    print('lamps', len(groups), 'from', len(lamps), 'sprites')
    for gi, g in enumerate(groups):
        # the original's sprite (a post with an arm to a floodlight): of the place's crossed sprites, the one facing the camera;
        # its post, its arm's end and its top at the uv they are drawn at (the post at u 0.3, from its foot to row 28 of 32;
        # the head at u 0.55, row 27.5), mapped through the face's uv to the world
        def facing(o):
            pl = o.data.polygons[0]
            n = (o.matrix_world.to_3x3() @ pl.normal).normalized()
            return abs(n.dot((eye - o.matrix_world @ pl.center).normalized()))
        src = max(g['src'], key=facing)
        mw = src.matrix_world
        me_ = src.data
        pl = me_.polygons[0]
        li = list(pl.loop_indices)
        P = [mw @ me_.vertices[me_.loops[i].vertex_index].co for i in li]
        U = [me_.uv_layers[0].data[i].uv.copy() for i in li]
        e1, e2, d1, d2 = P[1] - P[0], P[2] - P[0], U[1] - U[0], U[2] - U[0]
        det = d1.x * d2.y - d1.y * d2.x
        T, Bv = (e1 * d2.y - e2 * d1.y) / det, (e2 * d1.x - e1 * d2.x) / det
        at = lambda u, v: P[0] + T * (u - U[0].x) + Bv * (v - U[0].y)
        rowv = lambda r: 1 - r / 32.0
        foot, top = at(0.3, rowv(0)), at(0.3, rowv(28.5))
        if foot.z > top.z:
            foot, top = at(0.3, rowv(32 - 0)), at(0.3, rowv(32 - 28.5))
        z0 = min(v.z for v in g['vs'])
        base = Vector((foot.x, foot.y, z0))
        h = top.z - z0
        hd = at(0.55, rowv(27.5)) if foot.z < top.z else at(0.55, rowv(4.5))
        to = hd - top; to.z = 0
        arm = max(0.6, to.length)
        to.normalize()
        head = base + Vector((0, 0, h)) + to * arm
        bm = bmesh.new()
        def cyl(p0, p1, r0, r1, seg=16):
            d = p1 - p0
            rr = bmesh.ops.create_cone(bm, cap_ends=True, segments=seg, radius1=r0, radius2=r1, depth=d.length)
            q = d.normalized().to_track_quat('Z', 'Y')
            bmesh.ops.rotate(bm, cent=(0, 0, 0), matrix=q.to_matrix(), verts=rr['verts'])
            bmesh.ops.translate(bm, verts=rr['verts'], vec=tuple((p0 + p1) / 2))
        cyl(base, base + Vector((0, 0, h)), 0.12, 0.065)
        cyl(base, base + Vector((0, 0, 0.35)), 0.24, 0.2)
        # the original's curved arm (a crook: up off the mast top, over and down to the head), as a chain of short tubes along a
        # quadratic curve; a collar where it leaves the mast
        top_ = base + Vector((0, 0, h - 0.45))
        p1 = base + Vector((0, 0, h + 0.55)) + to * (arm * 0.35)
        p2 = head + Vector((0, 0, 0.42))
        q = lambda t: top_ * (1 - t) ** 2 + p1 * (2 * t * (1 - t)) + p2 * t * t
        for k in range(10):
            cyl(q(k / 10), q((k + 1) / 10), 0.05, 0.05, 10)
        cyl(top_ - Vector((0, 0, 0.12)), top_ + Vector((0, 0, 0.12)), 0.085, 0.085, 12)
        # the head: a drop from the arm's end, a bell housing over the lens, a cap
        cyl(p2, head + Vector((0, 0, 0.3)), 0.035, 0.035, 8)
        cyl(head + Vector((0, 0, 0.02)), head + Vector((0, 0, 0.3)), 0.34, 0.14, 20)
        cyl(head + Vector((0, 0, 0.3)), head + Vector((0, 0, 0.36)), 0.1, 0.05, 12)
        me = bpy.data.meshes.new(f'of_lamp_{gi:02d}')
        bm.to_mesh(me)
        bm.free()
        me.shade_smooth()
        m = bpy.data.materials.get('of_lamp_paint') or pbr('of_lamp_paint', None, 1, (0.05, 0.055, 0.06), 0.35, 0.8)
        extra = {'replaces_all': ','.join(o.name for o in g['src'])}
        tagged(me.name, me, m, src, col, extra)
        # the lens (under the head) and the amber sleeve (emissive)
        bm = bmesh.new()
        cyl(head + Vector((0, 0, -0.04)), head + Vector((0, 0, 0.03)), 0.3, 0.32, 20)   # (the lens: a disc under the bell)
        lens = bpy.data.meshes.new(f'of_lamp_lens_{gi:02d}')
        bm.to_mesh(lens)
        bm.free()
        bm = bmesh.new()
        cyl(base + Vector((0, 0, h * 0.12)), base + Vector((0, 0, h * 0.36)), 0.135, 0.125)
        sleeve = bpy.data.meshes.new(f'of_lamp_sleeve_{gi:02d}')
        bm.to_mesh(sleeve)
        bm.free()
        for me_, name, colr, strength in ((lens, 'lens', (1.0, 0.86, 0.66), 150.0), (sleeve, 'sleeve', (1.0, 0.33, 0.03), float(opt('--sleeve-glow', '2.5')))):
            mm = bpy.data.materials.get('of_lamp_' + name)
            if not mm:
                mm = bpy.data.materials.new('of_lamp_' + name)
                mm.use_nodes = True
                bb_ = mm.node_tree.nodes['Principled BSDF']
                bb_.inputs['Base Color'].default_value = (*colr, 1)
                bb_.inputs['Emission Color'].default_value = (*colr, 1)
                bb_.inputs['Emission Strength'].default_value = strength
            tagged(me_.name, me_, mm, src, col, extra)
        for name, kind, pos, energy, colr in (('flood', 'SPOT', head - Vector((0, 0, 0.08)), float(opt('--lamp', '3500')), (1.0, 0.78, 0.52)),
                                               ('sleeve', 'POINT', base + Vector((0, 0, h * 0.24)) + to * 0.35, 120.0, (1.0, 0.42, 0.06))):
            ld = bpy.data.lights.new(f'of_lamp_{name}_{gi:02d}', kind)
            ld.energy, ld.color = energy, colr
            ld.shadow_soft_size = 0.25
            if kind == 'SPOT':
                ld.spot_size = math.radians(125)
                ld.spot_blend = 0.6
            lo = bpy.data.objects.new(ld.name, ld)
            lo.location = pos
            lo.rotation_euler = (to * 0.35 + Vector((0, 0, -1))).normalized().to_track_quat('-Z', 'Y').to_euler()
            for k in ('n64_tex', 'n64_piece', 'n64_seg'):
                lo[k] = src[k]
            lo['replaces'] = src.name
            lo['replaces_all'] = extra['replaces_all']
            col.objects.link(lo)



def tex_array(d, key):
    """the original's texels (as a reference for structure and colour only), in the palette GL draws them in (F2.DRAWN_AS)"""
    import oneframe_facade2 as F2
    key = F2.DRAWN_AS.get(key, key)
    for k, w, h, hx in zip(d['texkeys'], d['texw'], d['texh'], d['texhex']):
        if int(k) == key:
            return np.frombuffer(bytes.fromhex(str(hx)), np.uint8).reshape(int(h), int(w), 4).astype(np.float32) / 255
    a = np.ones((16, 16, 4), np.float32)   # (an untextured piece: a plain wall)
    a[..., :3] = 0.3
    return a


PACK_TEX = os.path.join(C.ROOT, 'Rush2049-Mac', 'Resources', 'pack', 'textures')


def pack_tex(d, key):
    """(phase 1h lane 7) a STRUCT facade's texels as GL draws them -- the Dreamcast pack's texture where the pack replaces the key
    (RUSH_HQ=1, the references and the players' default), else the original's: (tex, full). tex is the pack's art area-resampled
    to the original's texel grid (the element lists and the mirrored period are in the original's texels; the game samples the
    pack with the same texture coordinates), its alpha the original's; full the pack's art at its own size (None without a pack
    texture), which lit_of reads so a narrow light is not averaged away"""
    import oneframe_facade2 as F2
    n = tex_array(d, key)
    dk = F2.DRAWN_AS.get(key, key)
    for nm in ('%016X' % dk, '%016x' % dk):
        p = os.path.join(PACK_TEX, nm + '.png')
        if os.path.exists(p):
            full = F._image_rgb(p).astype(np.float32)
            h, w = n.shape[:2]
            H, W = full.shape[:2]
            ys = (np.arange(H) * h) // H
            xs = (np.arange(W) * w) // W
            acc = np.zeros((h, w, 3), np.float64)
            cnt = np.zeros((h, w, 1), np.float64)
            np.add.at(acc, (ys[:, None], xs[None, :]), full)
            np.add.at(cnt, (ys[:, None], xs[None, :]), 1)
            out = n.copy()
            out[..., :3] = (acc / np.maximum(cnt, 1)).astype(np.float32)
            return out, full
    return n, None


def facade_src(d, key):
    """a facade's texels for its wall's colour: the remaster pack's texture for the key where it has one (the Dreamcast's, as the game
    draws it with the pack on), else the original's; (h, w, 3) sRGB, row 0 the top"""
    for nm in ('%016X' % key, '%016x' % key):
        p = os.path.join(PACK_TEX, nm + '.png')
        if os.path.exists(p):
            return F._image_rgb(p)
    return tex_array(d, key)[..., :3].copy()


def iso_u(src, texel, w):
    """the line where the road's texture coordinate across (in the original's texels, mirrored: 0..2w) equals texel: segments
    [(p0, p1, across unit, normal)] through the piece's triangles"""
    me = src.data
    mw = src.matrix_world
    ul = me.uv_layers[0].data
    segs = []
    for p in me.polygons:
        li = list(p.loop_indices)
        P = [mw @ me.vertices[me.loops[i].vertex_index].co for i in li]
        U = [ul[i].uv[0] * w for i in li]
        hits = []
        for a in range(len(P)):
            b = (a + 1) % len(P)
            if (U[a] - texel) * (U[b] - texel) < 0:
                t = (texel - U[a]) / (U[b] - U[a])
                hits.append(P[a].lerp(P[b], t))
        if len(hits) == 2:
            n = (P[1] - P[0]).cross(P[2] - P[0]).normalized()
            if n.z < 0:
                n = -n
            # across: in the surface, perpendicular to the line, toward growing u (the gradient of u on the triangle)
            e1, e2 = P[1] - P[0], P[2] - P[0]
            du1, du2 = U[1] - U[0], U[2] - U[0]
            a11, a12, a22 = e1.dot(e1), e1.dot(e2), e2.dot(e2)
            det = a11 * a22 - a12 * a12
            G = e1 * ((du1 * a22 - du2 * a12) / det) + e2 * ((du2 * a11 - du1 * a12) / det)
            along = (hits[1] - hits[0]).normalized()
            across = n.cross(along).normalized()
            if across.dot(G) < 0:
                across = -across
            segs.append((hits[0], hits[1], across, n))
    return segs


def cable_tracks(src, w, col):
    """the cable car tracks at the original's positions, as San Francisco's are: per track two steel rails set flush in the road
    at 3 ft 6 in gauge, each with its flangeway groove on the inside, the cable slot between them (two steel lips and the dark slot);
    worn polished steel. Strips laid along the lines of constant texture-u through the road's own triangles (so they follow its
    curve and grade exactly), 4 mm proud of the surface."""
    m_steel = bpy.data.materials.get('of_rail_steel')
    if not m_steel:
        m_steel = bpy.data.materials.new('of_rail_steel')
        m_steel.use_nodes = True
        nt = m_steel.node_tree
        b = nt.nodes['Principled BSDF']
        b.inputs['Base Color'].default_value = (0.78, 0.77, 0.75, 1) if PAINT_RAILS else (0.56, 0.55, 0.53, 1)   # (--paint-rails: brighter)
        b.inputs['Metallic'].default_value = 1.0
        tc = nt.nodes.new('ShaderNodeTexCoord')
        nz = nt.nodes.new('ShaderNodeTexNoise'); nz.inputs['Scale'].default_value = 3.0; nz.inputs['Detail'].default_value = 6
        nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
        mr = nt.nodes.new('ShaderNodeMapRange')
        mr.inputs['To Min'].default_value, mr.inputs['To Max'].default_value = (0.1, 0.3) if PAINT_RAILS else (0.12, 0.42)
        nt.links.new(nz.outputs['Fac'], mr.inputs['Value'])
        nt.links.new(mr.outputs['Result'], b.inputs['Roughness'])
        m_dark = bpy.data.materials.new('of_rail_groove')
        m_dark.use_nodes = True
        bd = m_dark.node_tree.nodes['Principled BSDF']
        bd.inputs['Base Color'].default_value = (0.008, 0.008, 0.008, 1)
        bd.inputs['Roughness'].default_value = 0.6
    m_dark = bpy.data.materials['of_rail_groove']
    # metres per texel across, from the piece (its first triangle)
    me = src.data
    ul = me.uv_layers[0].data
    p0 = me.polygons[0]
    li = list(p0.loop_indices)
    P = [src.matrix_world @ me.vertices[me.loops[i].vertex_index].co for i in li]
    U = [Vector(ul[i].uv) * 1.0 for i in li]
    e1, e2, d1, d2 = P[1] - P[0], P[2] - P[0], U[1] - U[0], U[2] - U[0]
    det = d1.x * d2.y - d1.y * d2.x
    T = (e1 * d2.y - e2 * d1.y) / det
    mpt = T.length / w     # metres per texel
    strips = []   # (texel centre, width m, offset m from that line along +across, material)
    for c in TRACKS:
        for side in (-1, 1):
            rail = c + side * (GAUGE / 2) / mpt
            strips.append((rail, 0.065, 0.0, 0))
            strips.append((rail, 0.035, -side * 0.05, 1))          # the flangeway, inside the rail
        strips += [(c, 0.05, -0.0375, 0), (c, 0.05, 0.0375, 0), (c, 0.025, 0.0, 1)]   # the slot's lips and the slot
    verts, faces, mats = [], [], []
    for texel, wid, off, mi in strips:
        for a, b, ac, n in iso_u(src, texel, w):
            lift = n * (0.004 if mi == 0 else 0.0035)
            o = ac * off
            q = [a + o - ac * wid / 2 + lift, b + o - ac * wid / 2 + lift, b + o + ac * wid / 2 + lift, a + o + ac * wid / 2 + lift]
            if (q[1] - q[0]).cross(q[3] - q[0]).dot(n) < 0:
                q = q[::-1]
            k = len(verts)
            verts += [tuple(x) for x in q]
            faces.append((k, k + 1, k + 2, k + 3))
            mats.append(mi)
    if not faces:
        return None
    me2 = bpy.data.meshes.new('of_tracks_' + src.name)
    me2.from_pydata(verts, [], faces)
    me2.materials.append(m_steel)
    me2.materials.append(m_dark)
    for poly, mi in zip(me2.polygons, mats):
        poly.material_index = mi
    me2.update()
    return tagged(me2.name, me2, None, src, col)


def grass_tuft():
    """one tuft of grass (shared by every instance): 14 blades from a 6 cm patch, each a tapered, bent strip of 4 segments,
    0.22 to 0.42 m long, leaning out; uv v from root (0) to tip (1)"""
    import random
    me = bpy.data.meshes.get('of_grass_tuft')
    if me:
        return bpy.data.objects['of_grass_tuft']
    r = random.Random(7)
    vs, fs, uvs = [], [], []
    for k in range(14):
        a0 = r.uniform(0, math.tau)
        base = Vector((math.cos(a0), math.sin(a0), 0)) * r.uniform(0, 0.06)
        lean = Vector((math.cos(a0 + r.uniform(-0.6, 0.6)), math.sin(a0 + r.uniform(-0.6, 0.6)), 0))
        L, w0 = r.uniform(0.22, 0.42), r.uniform(0.004, 0.007)
        side = Vector((-lean.y, lean.x, 0)).normalized()
        bend = r.uniform(0.25, 0.6)
        idx = []
        for i in range(5):
            t = i / 4
            c = base + Vector((0, 0, L * t)) + lean * (bend * L * t * t)
            w = w0 * (1 - t) + 0.0004
            for sgn in (-1, 1):
                idx.append(len(vs))
                vs.append(c + side * w * sgn)
                uvs.append((0.5 + 0.5 * sgn, t))
        for i in range(4):
            q = idx[2 * i:2 * i + 4]
            fs.append((q[0], q[1], q[3], q[2]))
    me = bpy.data.meshes.new('of_grass_tuft')
    me.from_pydata([tuple(v) for v in vs], [], fs)
    ul = me.uv_layers.new(name='UVMap')
    for poly in me.polygons:
        for li in poly.loop_indices:
            ul.data[li].uv = uvs[me.loops[li].vertex_index]
    me.update()
    # the blades' material: green to straw by tuft, darker toward the root, a little translucent
    m = bpy.data.materials.new('of_grass_blade')
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    oi = nt.nodes.new('ShaderNodeObjectInfo')
    ramp = nt.nodes.new('ShaderNodeValToRGB')
    el = ramp.color_ramp.elements
    el[0].position, el[0].color = 0.0, (0.045, 0.12, 0.022, 1)
    el[1].position, el[1].color = 1.0, (0.2, 0.24, 0.07, 1)
    e = el.new(0.7); e.color = (0.08, 0.2, 0.04, 1)
    nt.links.new(oi.outputs['Random'], ramp.inputs['Fac'])
    uvn = nt.nodes.new('ShaderNodeUVMap'); uvn.uv_map = 'UVMap'
    sep = nt.nodes.new('ShaderNodeSeparateXYZ')
    nt.links.new(uvn.outputs['UV'], sep.inputs[0])
    gr = nt.nodes.new('ShaderNodeMapRange')
    gr.inputs['To Min'].default_value, gr.inputs['To Max'].default_value = 0.3, 1.0
    nt.links.new(sep.outputs['Y'], gr.inputs['Value'])
    mul = nt.nodes.new('ShaderNodeMix'); mul.data_type = 'RGBA'; mul.blend_type = 'MULTIPLY'
    sock(mul.inputs, 'Factor', 'VALUE').default_value = 1.0
    nt.links.new(ramp.outputs['Color'], sock(mul.inputs, 'A'))
    cg = nt.nodes.new('ShaderNodeCombineColor')
    for i in range(3):
        nt.links.new(gr.outputs['Result'], cg.inputs[i])
    nt.links.new(cg.outputs[0], sock(mul.inputs, 'B'))
    nt.links.new(sock(mul.outputs, 'Result'), b.inputs['Base Color'])
    b.inputs['Roughness'].default_value = 0.5
    b.inputs['Transmission Weight'].default_value = 0.15
    me.materials.append(m)
    ob = bpy.data.objects.new('of_grass_tuft', me)
    bpy.context.scene.collection.objects.link(ob)
    ob.hide_render = True
    ob.hide_viewport = True
    return ob


def grass_blades(ob):
    """real grass on the bank (Geometry Nodes): tufts of modelled blades scattered on its faces, ~DENS a square metre within 45 m
    of the frame's eye, thinning to none by 160 m (beyond, the bank's texture carries it); each tuft turned at random, its height
    varying over the bank (a noise: taller tussocks, short worn patches) and tuft to tuft"""
    tuft = grass_tuft()
    eye = camera()[0]
    inv = ob.matrix_world.inverted()
    e = inv @ eye
    ng = bpy.data.node_groups.new('of_grass_' + ob.name, 'GeometryNodeTree')
    ng.interface.new_socket('Geometry', in_out='INPUT', socket_type='NodeSocketGeometry')
    ng.interface.new_socket('Geometry', in_out='OUTPUT', socket_type='NodeSocketGeometry')
    N = ng.nodes
    L = ng.links.new
    gi, go = N.new('NodeGroupInput'), N.new('NodeGroupOutput')
    dist = N.new('GeometryNodeDistributePointsOnFaces')
    dist.distribute_method = 'RANDOM'
    dist.inputs['Density'].default_value = float(opt('--grass-density', '160'))
    dist.inputs['Seed'].default_value = zlib.crc32(ob.name.encode()) & 0xffff
    L(gi.outputs[0], dist.inputs['Mesh'])
    pos = N.new('GeometryNodeInputPosition')
    vd = N.new('ShaderNodeVectorMath'); vd.operation = 'DISTANCE'
    vd.inputs[1].default_value = tuple(e)
    L(pos.outputs[0], vd.inputs[0])
    fall = N.new('ShaderNodeMapRange')
    fall.inputs['From Min'].default_value, fall.inputs['From Max'].default_value = 45.0, 160.0
    fall.inputs['To Min'].default_value, fall.inputs['To Max'].default_value = 1.0, 0.0
    L(vd.outputs['Value'], fall.inputs['Value'])
    rnd = N.new('FunctionNodeRandomValue'); rnd.data_type = 'FLOAT'
    rnd.inputs['Seed'].default_value = 3
    gt = N.new('ShaderNodeMath'); gt.operation = 'GREATER_THAN'
    L(sock(rnd.outputs, 'Value', 'VALUE'), gt.inputs[0])
    L(fall.outputs['Result'], gt.inputs[1])
    dele = N.new('GeometryNodeDeleteGeometry'); dele.domain = 'POINT'
    L(dist.outputs['Points'], dele.inputs['Geometry'])
    L(gt.outputs[0], dele.inputs['Selection'])
    info = N.new('GeometryNodeObjectInfo'); info.inputs['Object'].default_value = tuft
    inst = N.new('GeometryNodeInstanceOnPoints')
    L(dele.outputs['Geometry'], inst.inputs['Points'])
    L(info.outputs['Geometry'], inst.inputs['Instance'])
    # turned at random about the vertical
    rz = N.new('FunctionNodeRandomValue'); rz.data_type = 'FLOAT'
    sock(rz.inputs, 'Max', 'VALUE').default_value = math.tau
    rz.inputs['Seed'].default_value = 11
    eu = N.new('ShaderNodeCombineXYZ')
    L(sock(rz.outputs, 'Value', 'VALUE'), eu.inputs['Z'])
    e2r = N.new('FunctionNodeEulerToRotation')
    L(eu.outputs[0], e2r.inputs['Euler'])
    L(e2r.outputs[0], inst.inputs['Rotation'])
    # height: a noise over the bank (tussocks and worn patches) times a random per tuft; width a little random
    nz = N.new('ShaderNodeTexNoise')
    nz.inputs['Scale'].default_value = 0.35
    nz.inputs['Detail'].default_value = 3.0
    L(pos.outputs[0], nz.inputs['Vector'])
    hm = N.new('ShaderNodeMapRange')
    hm.inputs['From Min'].default_value, hm.inputs['From Max'].default_value = 0.3, 0.7
    hm.inputs['To Min'].default_value, hm.inputs['To Max'].default_value = 0.35, 1.6
    L(nz.outputs['Fac'], hm.inputs['Value'])
    rs = N.new('FunctionNodeRandomValue'); rs.data_type = 'FLOAT'
    sock(rs.inputs, 'Min', 'VALUE').default_value = 0.7
    sock(rs.inputs, 'Max', 'VALUE').default_value = 1.3
    rs.inputs['Seed'].default_value = 5
    hz = N.new('ShaderNodeMath'); hz.operation = 'MULTIPLY'
    L(hm.outputs['Result'], hz.inputs[0])
    L(sock(rs.outputs, 'Value', 'VALUE'), hz.inputs[1])
    sc_ = N.new('ShaderNodeCombineXYZ')
    sxy = N.new('ShaderNodeMath'); sxy.operation = 'MULTIPLY_ADD'
    L(hz.outputs[0], sxy.inputs[0]); sxy.inputs[1].default_value = 0.4; sxy.inputs[2].default_value = 0.6
    L(sxy.outputs[0], sc_.inputs['X']); L(sxy.outputs[0], sc_.inputs['Y']); L(hz.outputs[0], sc_.inputs['Z'])
    L(sc_.outputs[0], inst.inputs['Scale'])
    join = N.new('GeometryNodeJoinGeometry')
    L(gi.outputs[0], join.inputs[0])
    L(inst.outputs['Instances'], join.inputs[0])
    L(join.outputs[0], go.inputs[0])
    mod = ob.modifiers.new('grass', 'NODES')
    mod.node_group = ng
    # the ground under the blades: darker (soil and old growth between them)
    print('GRASS', ob.name, 'tufts up to', int(sum(p.area for p in ob.data.polygons) * dist.inputs['Density'].default_value))


PIL_PY = opt('--pil-python', os.environ.get('REBUILD_PYTHON', 'python3'))   # a Python with Pillow (Blender's has none)
FONTS = os.path.join(C.LANE, 'assets', 'download', 'fonts')   # (OFL fonts: tools/rebuild/manifest.json)


def sign_board(src, role, col):
    """the original's sign and its band at their places and sizes, every graphic our own design: the band a dark steel kick panel
    with an amber reflector strip, the sign a box sign with our own wording and layout in the original's colour family (yellow
    letters, a red sweep, a dark ground), lit from within"""
    import subprocess
    me = copy_mesh(src, 'of_' + src.name)
    m = bpy.data.materials.new('of_' + role)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    if role == 'hazard_band':
        path = os.path.join(TEX, 'of_hazard.png')
        code = ("from PIL import Image, ImageDraw\nW, H = 512, 128\nim = Image.new('RGB', (W, H), (30, 31, 34))\n"
                "dr = ImageDraw.Draw(im)\ndr.rectangle((0, 44, W, 84), fill=(214, 150, 20))\n"
                "for x in range(16, W, 32):\n    dr.ellipse((x - 7, 57, x + 7, 71), fill=(255, 236, 170))\n"
                "for x in range(0, W, 128):\n    dr.rectangle((x, 0, x + 3, H), fill=(12, 12, 14))\n"
                "    for y in (14, 114):\n        dr.ellipse((x + 8, y - 4, x + 16, y + 4), fill=(90, 92, 96))\n"
                f"im.transpose(Image.FLIP_TOP_BOTTOM).save({path!r})\n")   # (the original's uv run up its texel rows, which the dump stores bottom-up)
        b.inputs['Roughness'].default_value = 0.45
    else:
        path = os.path.join(TEX, 'of_sign.png')
        font = os.path.join(FONTS, 'BebasNeue-Regular.ttf')
        code = ("from PIL import Image, ImageDraw, ImageFont\nW, H = 1024, 512\nim = Image.new('RGB', (W, H), (14, 10, 12))\n"
                "dr = ImageDraw.Draw(im)\ndr.arc((W * 0.55, -H * 0.2, W * 1.15, H * 0.95), 250, 110, fill=(200, 30, 24), width=36)\n"
                f"fnt = ImageFont.truetype({font!r}, 210)\n"
                "dr.text((60, 120), 'GAS + GO', fill=(245, 196, 30), font=fnt)\n"
                "dr.rectangle((40, H - 90, W - 40, H - 70), fill=(200, 30, 24))\n"
                f"im.transpose(Image.FLIP_TOP_BOTTOM).save({path!r})\n")
    subprocess.run([PIL_PY, '-I', '-c', code], check=True)
    if role == 'sign':
        te = nt.nodes.new('ShaderNodeTexImage')
        te.image = img(path)
        nt.links.new(te.outputs['Color'], b.inputs['Emission Color'])
        b.inputs['Emission Strength'].default_value = 1.5
    t = nt.nodes.new('ShaderNodeTexImage')
    t.image = img(path)
    nt.links.new(t.outputs['Color'], b.inputs['Base Color'])
    ob = tagged(me.name, me, m, src, col)
    # depth: a back box behind the face (the sign's body)
    sol = ob.modifiers.new('depth', 'SOLIDIFY')
    sol.thickness = 0.12 if role == 'sign' else 0.05
    return ob

def sidewalk_and_road(src, d, M, col):
    """the original's concrete strip d9cdd6c7…_002 is two things in its frame: along the curve, the sidewalk the street lamps
    stand on (as the N64 frame shows it: light concrete with a kerb to the road); in front of the chevron board, the road running
    on to the board, full width. Split at the board's left end as the frame sees it (screen x 1300 of 1920: the grass bank's end):
    the sidewalk in our pavement concrete with scored joints and a granite kerb along its road edge; the rest road."""
    from bpy_extras.object_utils import world_to_camera_view
    sc = bpy.context.scene
    key = int(src['n64_tex'], 16)
    me = src.data
    mw = src.matrix_world
    side = [p.index for p in me.polygons if world_to_camera_view(sc, sc.camera, mw @ p.center).x * 1920 < 1300]
    for name, keep in (('sidewalk', set(side)), ('road', set(p.index for p in me.polygons) - set(side))):
        m2 = src.data.copy()
        m2.name = f'of_{src.name}_{name}'
        m2.materials.clear()
        bm = bmesh.new()
        bm.from_mesh(m2)
        bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in keep], context='FACES')
        bm.to_mesh(m2)
        bm.free()
        if name == 'road':
            if key not in M:
                img_, _, _ = road_paint(d, key)
                M[key] = road_material(img_, 'of_road_%016x' % key)
            ul = m2.uv_layers[0]
            for dd in ul.data:
                dd.uv = (dd.uv[0] * 0.5, dd.uv[1])
            tagged(m2.name, m2, M[key], src, col)
        else:
            if 'of_sidewalk' not in M:
                M['of_sidewalk'] = pbr('of_sidewalk', 'concrete_pavement', 1.6, (0.62, 0.61, 0.6), 0.35)
            sw = tagged(m2.name, m2, M['of_sidewalk'], src, col)
            kerb(sw, src, col)


def kerb(sw, src, col):
    """a granite kerb along the sidewalk's road edge: its boundary edges that meet the road's pieces, a 0.18 m wide stone
    standing 0.12 m proud, its top edge rounded by a bevel"""
    roads = [o for o in bpy.data.collections['n64_base'].objects if ROLE.get(int(o['n64_tex'], 16)) == 'road']
    pts = set()
    for o in roads:
        for v in o.data.vertices:
            q = o.matrix_world @ v.co
            pts.add((round(q.x, 1), round(q.y, 1), round(q.z, 1)))
    me = sw.data
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.edges.ensure_lookup_table()
    on_road = lambda q: (round(q.x, 1), round(q.y, 1), round(q.z, 1)) in pts
    edges = [e for e in bm.edges if e.is_boundary and on_road(e.verts[0].co) and on_road(e.verts[1].co)]
    out = bmesh.new()
    for e in edges:
        a, b = e.verts[0].co.copy(), e.verts[1].co.copy()
        f = e.link_faces[0]
        inward = (f.calc_center_median() - (a + b) / 2)
        inward -= f.normal * inward.dot(f.normal)
        inward.normalize()
        along = (b - a)
        L = along.length
        if L < 0.05:
            continue
        r = bmesh.ops.create_cube(out, size=1.0)
        bmesh.ops.scale(out, vec=(L + 0.02, 0.18, 0.14), verts=r['verts'])
        ex = along.normalized()
        ey = inward
        ez = ex.cross(ey).normalized()
        if ez.z < 0:
            ez = -ez
        ey = ez.cross(ex)
        bmesh.ops.transform(out, matrix=Matrix((ex, ey, ez)).transposed().to_4x4(), verts=r['verts'])
        bmesh.ops.translate(out, vec=tuple((a + b) / 2 + ey * 0.09 + ez * 0.05), verts=r['verts'])
        # the gutter: a 0.3 m band of smoother, darker concrete on the road at the kerb's foot
        g = [a + ez * 0.003, b + ez * 0.003, b - ey * 0.3 + ez * 0.003, a - ey * 0.3 + ez * 0.003]
        gv = [out.verts.new(tuple(q)) for q in g]
        gf = out.faces.new(gv)
        if gf.normal.dot(ez) < 0:
            gf.normal_flip()
        gf.material_index = 1
    bm.free()
    km = bpy.data.meshes.new('of_kerb_' + src.name)
    out.to_mesh(km)
    out.free()
    m = bpy.data.materials.get('of_kerb') or pbr('of_kerb', 'concrete_wall_003', 1.2, (0.75, 0.74, 0.72), 0.55)
    mg = bpy.data.materials.get('of_kerb_gutter') or pbr('of_kerb_gutter', 'brushed_concrete', 1.5, (0.3, 0.3, 0.31), 0.6)
    km.materials.append(m)
    ob = tagged(km.name, km, mg, src, col)
    mod = ob.modifiers.new('round', 'BEVEL')
    mod.width = 0.02
    mod.segments = 2
    print('KERB', len(edges), 'edges')


def iso_line(src, axis, value):
    """the line where the piece's texture coordinate (axis 0 u, 1 v, in its uv units) equals value: segments [(p0, p1)]"""
    me = src.data
    mw = src.matrix_world
    ul = me.uv_layers[0].data
    segs = []
    for p in me.polygons:
        li = list(p.loop_indices)
        P = [mw @ me.vertices[me.loops[i].vertex_index].co for i in li]
        U = [ul[i].uv[axis] for i in li]
        hits = []
        for a in range(len(P)):
            b = (a + 1) % len(P)
            if (U[a] - value) * (U[b] - value) < 0:
                t = (value - U[a]) / (U[b] - U[a])
                hits.append(P[a].lerp(P[b], t))
        if len(hits) == 2 and (hits[1] - hits[0]).length > 0.02:
            segs.append((hits[0], hits[1]))
    return segs


def build_fence(src, col):
    """the chain-link as the original has it, built for real: the original's strip as the mesh panel (its diamonds where its
    texture has them: 8 across a post bay's half and 16 up a storey of it, the wire covering about a quarter, as the original's
    see-through), sagging a little between the posts and bowed out a touch at mid-bay; galvanised wire (zinc grey, sharp
    highlights, rough where it has weathered); posts as steel tubes on the original's post lines (every 2 in u: its texture's post
    column, mirrored), a tube top rail and a tension wire at the foot along its rail rows"""
    me = src.data.copy()
    me.name = 'of_' + src.name
    me.materials.clear()
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.subdivide_edges(bm, edges=bm.edges[:], cuts=10, use_grid_fill=True)
    uvl = bm.loops.layers.uv.active
    nrm = sum((f.normal * f.calc_area() for f in bm.faces), Vector()).normalized()
    eye, *_ = camera()
    if nrm.dot(eye - sum((v.co for v in bm.verts), Vector()) / len(bm.verts)) < 0:
        nrm = -nrm
    for v in bm.verts:
        if not v.link_loops:
            continue
        u, w = v.link_loops[0][uvl].uv
        fu = (u / 2.0) % 1.0
        fv = min(max((w - 1.0) / 2.0, 0.0), 1.0)
        bay = math.sin(math.pi * fu)
        v.co.z -= 0.05 * bay * fv                  # sag toward the top between posts
        v.co += nrm * 0.03 * bay * math.sin(math.pi * fv)   # bowed out mid-bay
    bm.to_mesh(me)
    bm.free()
    m = bpy.data.materials.get('of_chainlink')
    if not m:
        m = bpy.data.materials.new('of_chainlink')
        m.use_nodes = True
        nt = m.node_tree
        b = nt.nodes['Principled BSDF']
        uvn = nt.nodes.new('ShaderNodeUVMap'); uvn.uv_map = 'UVMap'
        sep = nt.nodes.new('ShaderNodeSeparateXYZ')
        nt.links.new(uvn.outputs['UV'], sep.inputs[0])
        def mul(x, k):
            n_ = nt.nodes.new('ShaderNodeMath'); n_.operation = 'MULTIPLY'; n_.inputs[1].default_value = k
            nt.links.new(x, n_.inputs[0]); return n_.outputs[0]
        def op(o_, a_, b_):
            n_ = nt.nodes.new('ShaderNodeMath'); n_.operation = o_
            nt.links.new(a_, n_.inputs[0])
            if isinstance(b_, float):
                n_.inputs[1].default_value = b_
            else:
                nt.links.new(b_, n_.inputs[1])
            return n_.outputs[0]
        x = mul(sep.outputs['X'], 8.0)
        y = mul(sep.outputs['Y'], 16.0)
        wire = None
        for s_ in ('ADD', 'SUBTRACT'):
            t_ = op('FRACT', op(s_, x, y), 0.0)
            dist = op('ABSOLUTE', op('SUBTRACT', t_, 0.5), 0.0)
            # a wire where the distance to the cell's middle line is within its half width (soft edge: no stair-steps)
            w_ = nt.nodes.new('ShaderNodeMapRange')
            w_.inputs['From Min'].default_value, w_.inputs['From Max'].default_value = 0.445, 0.462
            nt.links.new(dist, w_.inputs['Value'])
            wire = w_.outputs['Result'] if wire is None else op('MAXIMUM', wire, w_.outputs['Result'])
        nt.links.new(wire, b.inputs['Alpha'])
        b.inputs['Base Color'].default_value = (0.42, 0.43, 0.44, 1)
        b.inputs['Metallic'].default_value = 0.85
        tc = nt.nodes.new('ShaderNodeTexCoord')
        nz = nt.nodes.new('ShaderNodeTexNoise'); nz.inputs['Scale'].default_value = 0.6
        nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
        rr = nt.nodes.new('ShaderNodeMapRange')
        rr.inputs['To Min'].default_value, rr.inputs['To Max'].default_value = 0.22, 0.5
        nt.links.new(nz.outputs['Fac'], rr.inputs['Value'])
        nt.links.new(rr.outputs['Result'], b.inputs['Roughness'])
    tagged(me.name, me, m, src, col)
    # posts, top rail, tension wire
    steel = bpy.data.materials.get('of_steel') or pbr('of_steel', None, 1, (0.36, 0.37, 0.39), 0.3, 0.9)
    ul = src.data.uv_layers[0].data
    us = [dd.uv[0] for dd in ul]
    vs = [dd.uv[1] for dd in ul]
    bm = bmesh.new()
    def tube(p0, p1, r):
        dv = p1 - p0
        if dv.length < 0.02:
            return
        rr_ = bmesh.ops.create_cone(bm, cap_ends=True, segments=12, radius1=r, radius2=r, depth=dv.length)
        q = dv.normalized().to_track_quat('Z', 'Y')
        bmesh.ops.rotate(bm, cent=(0, 0, 0), matrix=q.to_matrix(), verts=rr_['verts'])
        bmesh.ops.translate(bm, verts=rr_['verts'], vec=tuple((p0 + p1) / 2))
    nposts = 0
    for k in range(math.ceil(min(us) / 2) * 2, math.floor(max(us)) + 1, 2):
        segs = iso_line(src, 0, float(k) + 1e-4)
        for a_, b_ in segs:
            tube(a_ - Vector((0, 0, 0.3)), b_ + Vector((0, 0, 0.15)), 0.045)
        nposts += bool(segs)
    vt, vb_ = max(vs) - 0.04, min(vs) + 0.04
    zt = lambda segs: sum(((a_ + b_) / 2).z for a_, b_ in segs) / max(1, len(segs))
    s1, s2 = iso_line(src, 1, vt), iso_line(src, 1, vb_)
    top, foot = (s1, s2) if zt(s1) > zt(s2) else (s2, s1)
    for a_, b_ in top:
        tube(a_, b_, 0.024)
    for a_, b_ in foot:
        tube(a_, b_, 0.006)
    pm = bpy.data.meshes.new('of_fenceposts_' + src.name)
    bm.to_mesh(pm)
    bm.free()
    pm.shade_smooth()
    tagged(pm.name, pm, steel, src, col)
    print('FENCE posts', nposts, 'rail segments', len(top), len(foot))


def facade_lights(obs, col):
    """the background facades by night, lit as a street lights them (light-linked to the facades only, so nothing else in the
    frame changes): the street lamps' warm spill up the lower storeys (spots at the pavement, aimed up the wall, one every 8 m),
    and a soft cool wash from the street side over the bays and the cornice (an area light the facade's size)"""
    if '--no-facade-light' in sys.argv or not obs:
        return
    eye = camera()[0]
    rc = bpy.data.collections.new('of_facade_receivers')
    for o in obs:
        rc.objects.link(o)
    up = Vector((0, 0, 1))
    k = float(opt('--facade-light', '3.5'))   # (v2b: the owner's note, the facades lit a little better)
    nl = 0
    for o in obs:
        src = bpy.data.objects[o['replaces']]
        mw = src.matrix_world
        vs = [mw @ v.co for v in src.data.vertices]
        polys = sorted(src.data.polygons, key=lambda p_: -p_.area)
        nrm = (mw.to_3x3() @ polys[0].normal).normalized()
        c = sum(vs, Vector()) / len(vs)
        if nrm.dot(eye - c) < 0:
            nrm = -nrm
        # the facade's street side as its builder chose it (oneframe_facade.street_side): its walls' outward normals, area-weighted
        out_ = sum((p_.normal * p_.area for p_ in o.data.polygons if p_.material_index == 0), Vector())
        if out_.length > 1e-6 and abs(out_.normalized().dot(nrm)) > 0.5:
            nrm = out_.normalized()
        nrm.z = 0
        if nrm.length < 1e-6:
            continue
        nrm.normalize()
        right = up.cross(nrm).normalized()
        xs = [(v - c).dot(right) for v in vs]
        z0, z1 = min(v.z for v in vs), max(v.z for v in vs)
        w, h = max(xs) - min(xs), z1 - z0
        if w < 2 or h < 2:
            continue
        # the street lamps' spill: warm, from the foot of the wall, fading up it
        m = max(1, int(w / 8))
        for i in range(m):
            x = min(xs) + w * (i + 0.5) / m
            ld = bpy.data.lights.new(f'of_facade_spill_{nl:03d}', 'SPOT')
            ld.energy = 900.0 * k
            ld.color = (1.0, 0.7, 0.42)
            ld.spot_size = math.radians(110)
            ld.spot_blend = 0.9
            ld.shadow_soft_size = 0.6
            lo = bpy.data.objects.new(ld.name, ld)
            base = c + right * x
            lo.location = Vector((base.x, base.y, z0 + 0.4)) + nrm * 3.0
            lo.rotation_euler = (-nrm * 0.55 + up * 0.85).normalized().to_track_quat('-Z', 'Y').to_euler()
            lo.light_linking.receiver_collection = rc
            for t in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces'):
                lo[t] = o[t]
            col.objects.link(lo)
            nl += 1
        # the wash: soft, cool, from across the street, the facade's size
        ld = bpy.data.lights.new(f'of_facade_wash_{nl:03d}', 'AREA')
        ld.shape = 'RECTANGLE'
        ld.size, ld.size_y = w, h
        ld.energy = 2.2 * 0.7 * w * h * k
        ld.color = (0.72, 0.78, 1.0)
        lo = bpy.data.objects.new(ld.name, ld)
        lo.location = Vector((c.x, c.y, (z0 + z1) / 2)) + nrm * 9.0
        lo.rotation_euler = (-nrm).to_track_quat('-Z', 'Y').to_euler()
        lo.light_linking.receiver_collection = rc
        for t in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces'):
            lo[t] = o[t]
        col.objects.link(lo)
        nl += 1
    print('FACADE_LIGHTS', nl, 'on', len(obs), 'facades')


# (phase 1g) the moon the original shows over the start (gl_f001150: its disc at (1090, 260), 65 px across the radius): its direction
# (Blender's axes) and angular radius; a pale grey disc, mottled, in the world
MOON_DIR = (0.6882, -0.7087, 0.1555)
MOON_RADIUS_DEG = 4.73
MOON_RGB = (0.30, 0.30, 0.32)


def moon_disc(nt):
    """the world's background plus the moon's disc (phase 1g)"""
    bg = nt.nodes['Background']
    src_ = bg.inputs['Color'].links[0].from_socket if bg.inputs['Color'].is_linked else None
    tc = nt.nodes.new('ShaderNodeTexCoord')
    dot = nt.nodes.new('ShaderNodeVectorMath')
    dot.operation = 'DOT_PRODUCT'
    nt.links.new(tc.outputs['Generated'], dot.inputs[0])
    dot.inputs[1].default_value = MOON_DIR
    disc = nt.nodes.new('ShaderNodeMapRange')
    c = math.cos(math.radians(MOON_RADIUS_DEG))
    disc.inputs['From Min'].default_value = c - 0.0004
    disc.inputs['From Max'].default_value = c + 0.0004
    nt.links.new(dot.outputs['Value'], disc.inputs['Value'])
    nz = nt.nodes.new('ShaderNodeTexNoise')
    nz.inputs['Scale'].default_value = 60.0
    nt.links.new(tc.outputs['Generated'], nz.inputs['Vector'])
    tone = nt.nodes.new('ShaderNodeMix')
    tone.data_type = 'RGBA'
    tone.inputs['A'].default_value = (MOON_RGB[0] * 0.7, MOON_RGB[1] * 0.7, MOON_RGB[2] * 0.7, 1)
    tone.inputs['B'].default_value = (*MOON_RGB, 1)
    nt.links.new(nz.outputs['Fac'], tone.inputs['Factor'])
    mix = nt.nodes.new('ShaderNodeMix')
    mix.data_type = 'RGBA'
    nt.links.new(disc.outputs['Result'], mix.inputs['Factor'])
    if src_ is not None:
        nt.links.new(src_, mix.inputs['A'])
    else:
        mix.inputs['A'].default_value = bg.inputs['Color'].default_value
    nt.links.new(tone.outputs['Result'], mix.inputs['B'])
    nt.links.new(mix.outputs['Result'], bg.inputs['Color'])


def lighting(sc):
    """the original's night, enhanced: a deep blue sky (lighter toward the horizon, a city glow low), a faint cool moon; the lamps',
    the board's and the windows' light are their own"""
    w = bpy.data.worlds.new('of_night')
    sc.world = w
    w.use_nodes = True
    nt = w.node_tree
    bg = nt.nodes['Background']
    tc = nt.nodes.new('ShaderNodeTexCoord')
    sep = nt.nodes.new('ShaderNodeSeparateXYZ')
    nt.links.new(tc.outputs['Generated'], sep.inputs[0])
    ramp = nt.nodes.new('ShaderNodeValToRGB')
    el = ramp.color_ramp.elements
    el[0].position, el[0].color = 0.48, (0.05, 0.025, 0.30, 1)
    el[1].position, el[1].color = 0.72, (0.006, 0.003, 0.05, 1)
    e2 = el.new(0.53); e2.color = (0.03, 0.014, 0.23, 1)
    nt.links.new(sep.outputs['Z'], ramp.inputs['Fac'])
    nt.links.new(ramp.outputs['Color'], bg.inputs['Color'])
    bg.inputs['Strength'].default_value = 1.0
    moon_disc(nt)
    sun = bpy.data.lights.new('of_moon', 'SUN')
    sun.energy = 0.35
    sun.color = (0.55, 0.65, 1.0)
    sun.angle = math.radians(2)
    so = bpy.data.objects.new('of_moon', sun)
    so.rotation_euler = (math.radians(50), 0, math.radians(140))
    sc.collection.objects.link(so)


def original_replaced(o):
    """(phase 1h) an original piece of the stretch (n64_base) that the scene rebuilds, or leaves out on purpose (a doubled piece, the
    bay prisms its front's bays stand in for): hidden in the drive's frames as in field 1429 -- only the game objects, drawn as the game
    draws them, stand as the original's pieces (the black slabs at fields 1150 and 1381 were these pieces, unhidden and unlit)"""
    if o.get('game_copy'):
        return True
    return any(o.name in c.objects for c in o.users_collection if c.name == 'n64_base') and not (o.get('game_object') or o.get('game_drawn'))


def render_stage(clay=False):
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    w, h = map(int, opt('--res', '1920x1080').split('x'))
    for o in sc.objects:   # (phase 1b: the stretch's pieces v2's scene lacks, only from the drive's other cameras)
        if o.get('stretch_only'):
            o.hide_render = '--stretch' not in argv or original_replaced(o)
        if o.get('game_object'):   # (phase 1d: a game object, as the original draws it: the context frames only)
            o.hide_render = '--stretch' not in argv or bool(o.get('game_copy'))
            o.hide_viewport = False
    if '--camera' in argv:   # (another of the drive's cameras)
        cam = add_camera('frame_' + os.path.basename(opt('--camera', '')).split('.')[0])
    if '--context-fill' in argv:   # (phase 1d: the drive's context frames only -- an even soft fill from over the camera so the
        # stand-in ground and the buildings past v2's frame can be judged; labelled CONTEXT FILL in the review; never field 1429)
        fd = bpy.data.lights.new('of_context_fill', 'SUN')
        fd.energy = float(opt('--context-fill', '0.6'))
        fd.angle = math.radians(60)
        # (lane 7: white -- the facades carry the game's light colour themselves (F2.gl_tint), the street's warm (1, 0.88, 0.70))
        fd.color = (1.0, 1.0, 1.0) if os.environ.get('GL_TINT', '1') != '0' else (0.85, 0.88, 1.0)
        fo = bpy.data.objects.new('of_context_fill', fd)
        cw = sc.camera.matrix_world
        fwd = (cw.to_3x3() @ Vector((0, 0, -1))).normalized()
        fo.rotation_euler = (fwd + Vector((0, 0, -0.8))).normalized().to_track_quat('-Z', 'Y').to_euler()
        if '--fill-stretch' in argv:   # (phase 1h lane 7: the fill lights the stretch's own pieces only -- past v2's frame, where v2 has
            # no lamps; v2's scene keeps its own street lamps, as field 1429 has them, unwashed by a sun over the camera)
            fc = bpy.data.collections.new('of_context_stretch')
            for ob in sc.objects:
                if ob.type == 'MESH' and ob.get('stretch_only'):
                    fc.objects.link(ob)
            fo.light_linking.receiver_collection = fc
        sc.collection.objects.link(fo)
        # (and the ground alone -- v2's wet road past its frame and the stand-in -- a stronger even fill from above: its dark glossy
        # asphalt takes little of the first)
        gc = bpy.data.collections.new('of_context_ground')
        for ob in sc.objects:
            if ob.type == 'MESH' and any(m and (m.name.startswith('of_road') or m.name.startswith('of_standin')) for m in ob.data.materials):
                gc.objects.link(ob)
        gd = bpy.data.lights.new('of_context_ground_fill', 'SUN')
        gd.energy = float(opt('--ground-fill', str(float(opt("--context-fill", "0.6")) * 1.5)))   # (phase 1h lane 5: settable alone)
        gd.angle = math.radians(80)
        gd.color = (0.85, 0.88, 1.0)
        go = bpy.data.objects.new('of_context_ground_fill', gd)
        go.rotation_euler = (fwd * 0.3 + Vector((0, 0, -1))).normalized().to_track_quat('-Z', 'Y').to_euler()
        go.light_linking.receiver_collection = gc
        sc.collection.objects.link(go)
    for flag_, pre_ in (('--wash-scale', 'of_facade_wash'), ('--flood-scale', 'of_lamp_flood')):
        if flag_ in argv:   # (lane 7: the facade washes / the street lamps' floods scaled, per frame region)
            k_ = float(opt(flag_, '1.0'))
            for o in sc.objects:
                if o.type == 'LIGHT' and o.name.startswith(pre_):
                    o.data.energy *= k_
    if '--light-white' in argv:   # (lane 7: the washes and floods white -- the facades carry the game's warm light (F2.gl_tint))
        for o in sc.objects:
            if o.type == 'LIGHT' and o.name.startswith(('of_facade_wash', 'of_lamp_flood')):
                o.data.color = (1.0, 1.0, 1.0)
    for flag_, pres_ in (('--road-dark', ('of_road',)), ('--walk-dark', ('of_pavement', 'of_plaza'))):
        if flag_ in argv:
            # (lane 7: the street's ground at GL's value -- near-black glossy asphalt and a dark pavement: GL's road (31, 23, 20) and
            # pavement at field 1150 where ours read mid-grey; their base colour scaled, the road wetter (its puddle roughness lower))
            k_ = float(opt(flag_, '1.0'))
            for mt in bpy.data.materials:
                if not (mt.name.startswith(pres_) and mt.use_nodes):
                    continue
                b_ = next((n_ for n_ in mt.node_tree.nodes if n_.type == 'BSDF_PRINCIPLED'), None)
                if b_ is None:
                    continue
                bc_ = b_.inputs['Base Color']
                if bc_.links:
                    src_ = bc_.links[0].from_socket
                    mul_ = mt.node_tree.nodes.new('ShaderNodeMix'); mul_.data_type = 'RGBA'; mul_.blend_type = 'MULTIPLY'
                    mul_.inputs['Factor'].default_value = 1.0
                    mul_.inputs[7].default_value = (k_, k_ * 0.92, k_ * 0.88, 1)
                    mt.node_tree.links.new(src_, mul_.inputs[6])
                    mt.node_tree.links.new(mul_.outputs[2], bc_)
                else:
                    c_ = bc_.default_value
                    bc_.default_value = (c_[0] * k_, c_[1] * k_ * 0.92, c_[2] * k_ * 0.88, 1)
                if flag_ == '--road-dark':
                    # (its sheen of the night sky down too -- GL's wet road is near-black between its reflections of the lights)
                    b_.inputs['Specular IOR Level'].default_value *= float(os.environ.get('ROAD_SPEC', '1.0'))
                    for n_ in mt.node_tree.nodes:
                        if n_.type == 'MAP_RANGE' and b_.inputs['Roughness'].links and b_.inputs['Roughness'].links[0].from_node == n_:
                            n_.inputs['To Min'].default_value, n_.inputs['To Max'].default_value = 0.05, 0.22
                    if not b_.inputs['Roughness'].links:
                        b_.inputs['Roughness'].default_value = min(b_.inputs['Roughness'].default_value, 0.15)
    if '--glass-spec' in argv:
        # (lane 7: the facades' unlit panes dark, as GL draws them -- their mirror of the night sky scaled: under the sky at GL's value
        # they read pale blue-white, lit-looking, where GL's unlit windows are dark slate)
        k_ = float(opt('--glass-spec', '1.0'))
        for mt in bpy.data.materials:
            if mt.use_nodes and mt.name.startswith('of_fac') and mt.name.endswith('_glass'):
                for n_ in mt.node_tree.nodes:
                    if n_.type == 'BSDF_PRINCIPLED':
                        n_.inputs['Metallic'].default_value *= k_
                        n_.inputs['Specular IOR Level'].default_value *= k_
    if '--piece-gain' in argv:
        # (lane 7: each facade piece's wall at GL's value -- the game's per-vertex light, which varies piece by piece (68a1_000 in
        # shadow at field 1381, 68a1_004 under the venue's light at 1429), measured from the references: a table {original piece:
        # gain} keyed by the rebuilt object (tools/rebuild/piece_gain.json, from lum_check's region map per piece) scales the base colour of the piece's rebuild
        # through an object attribute; 1 elsewhere. Lit panes and emission are not scaled)
        tbl = json.load(open(opt('--piece-gain', '')))
        for o in sc.objects:
            if o.type == 'MESH':
                o['lum_gain'] = float(tbl.get(o.name, 1.0))
            elif o.type == 'LIGHT' and o.name.startswith('of_facade_wash') and 'of_' + str(o.get('replaces')) in tbl:
                o.data.energy *= min(1.0, float(tbl['of_' + str(o.get('replaces'))]))   # (a dimmed piece's own wash dimmed with it)
        for mt in bpy.data.materials:
            if not (mt.use_nodes and mt.name.startswith(('of_fac', 'of_road', 'of_pavement', 'of_plaza', 'of_standin'))) or \
                    any(t in mt.name for t in ('_lit', '_room', '_glow', '_blind', '_sign')):
                continue
            b_ = next((n_ for n_ in mt.node_tree.nodes if n_.type == 'BSDF_PRINCIPLED'), None)
            if b_ is None:
                continue
            at_ = mt.node_tree.nodes.new('ShaderNodeAttribute'); at_.attribute_type = 'OBJECT'; at_.attribute_name = 'lum_gain'
            mul_ = mt.node_tree.nodes.new('ShaderNodeMix'); mul_.data_type = 'RGBA'; mul_.blend_type = 'MULTIPLY'
            mul_.inputs['Factor'].default_value = 1.0
            bc_ = b_.inputs['Base Color']
            if bc_.links:
                mt.node_tree.links.new(bc_.links[0].from_socket, mul_.inputs[6])
            else:
                mul_.inputs[6].default_value = tuple(bc_.default_value)
            mt.node_tree.links.new(at_.outputs['Fac'], mul_.inputs[7])
            mt.node_tree.links.new(mul_.outputs[2], bc_)
    m_ = bpy.data.materials.get('of_fac1c_5c07b56ad05c8a36_banner')
    if m_ is not None and m_.use_nodes and os.environ.get('CHECKER_GLOW', '1') != '0':
        # (lane 7: the start line's checker drawn as the game draws it -- its texels under the start's warm vertex light (255, 213, 151),
        # bright enough to glow: GL's white squares bloom and light the road round them, ours read flat black and white)
        b_ = next((n_ for n_ in m_.node_tree.nodes if n_.type == 'BSDF_PRINCIPLED'), None)
        if b_ is not None and b_.inputs['Base Color'].links:
            src_ = b_.inputs['Base Color'].links[0].from_socket
            mul_ = m_.node_tree.nodes.new('ShaderNodeMix'); mul_.data_type = 'RGBA'; mul_.blend_type = 'MULTIPLY'
            mul_.inputs['Factor'].default_value = 1.0
            mul_.inputs[7].default_value = (1.0, 0.84, 0.59, 1)
            m_.node_tree.links.new(src_, mul_.inputs[6])
            m_.node_tree.links.new(mul_.outputs[2], b_.inputs['Emission Color'])
            b_.inputs['Emission Strength'].default_value = float(os.environ.get('CHECKER_GLOW', '6.0'))
    if '--window-glow' in argv:   # (phase 1h lane 5: the lit windows' light against the night: the lit rooms and lit glass scaled)
        kg = float(opt('--window-glow', '1.0'))
        for m in bpy.data.materials:
            if m.use_nodes and any(t in m.name for t in ('_room0', '_room1', '_room2', '_lit0', '_lit1', '_lit2', '_blind')):
                for nd in m.node_tree.nodes:
                    if nd.type == 'BSDF_PRINCIPLED':
                        nd.inputs['Emission Strength'].default_value *= kg
                    elif nd.type == 'EMISSION':
                        nd.inputs['Strength'].default_value *= kg
    if ('--chevron' in argv or ('--camera' in argv and 'field' in CAM)) and 'of_chevron' in bpy.data.materials:
        # (lane 6: the chevron boards' emission and their light, set: --chevron, or the board's light at the camera's field)
        if '--chevron' in argv:
            kc = float(opt('--chevron', CHEVRON_EMIT))
            eff = kc
        else:
            kc = CHEVRON_LIT
            nl_ = chevron_lit_count(CAM['field'])
            chevron_chase(bpy.data.materials['of_chevron'], nl_)
            eff = CHEVRON_LIGHT * 1.6 * 0.5 * max(nl_ / 3.0, CHEVRON_DIM)   # (the board's light on the road: half the old light at its lit share; it lit the dim strokes orange)
        print('CHEVRON_EMIT', round(kc, 3), 'lit', chevron_lit_count(CAM['field']) if 'field' in CAM else '-')
        b_ = bpy.data.materials['of_chevron'].node_tree.nodes['Principled BSDF']
        was = b_.inputs['Emission Strength'].default_value
        b_.inputs['Emission Strength'].default_value = kc
        for o in sc.objects:   # (lane 7: the boards light nothing diffusely -- the game's boards are fullbright, not lamps: GL's
            # walls and road by them keep their own light, the road shows the boards only in its reflections)
            if o.type == 'MESH' and any(sl.material and sl.material.name.startswith('of_chevron') for sl in o.material_slots):
                o.visible_diffuse = False
        for o in sc.objects:
            if o.type == 'LIGHT' and o.name.startswith('of_chevron_light') and was > 0:
                o.data.energy *= eff / was
    if '--sky-gl' in argv and sc.world and sc.world.use_nodes:
        # (lane 7: the night sky as GL draws it -- an even deep blue, its median sRGB (31, 34, 110) at every elevation in the
        # references' sky (fields 1381-1429, skyfit.py), where v2b's ramp read violet with no green (34, 6, 102) and half GL's luma.
        # The colour is set in the scene's linear light before the view: the frame's exposure and the world scale undone)
        tgt = [((c_ / 255) / 12.92 if c_ <= 10 else ((c_ / 255 + 0.055) / 1.055) ** 2.4) for c_ in (31, 34, 110)]
        if opt('--view', 'AgX').startswith('Khronos'):
            # (Khronos PBR Neutral's toe takes min(r, g, b) - 6.25 min^2 off every channel below 0.08: the colour that leaves the view
            # as tgt enters as tgt + that offset, its min channel m where tgt's min = 6.25 m^2)
            m_ = (min(tgt) / 6.25) ** 0.5
            tgt = [c_ + m_ - 6.25 * m_ * m_ for c_ in tgt]
        k_ = float(opt('--sky-gl', '1.0')) / (2 ** float(opt('--exposure', '0.3'))) / float(opt('--world-scale', '1.0'))
        nt_ = sc.world.node_tree
        for nd in list(nt_.nodes):
            if nd.type == 'VALTORGB':
                for el_ in nd.color_ramp.elements:
                    el_.color = (tgt[0] * k_, tgt[1] * k_, tgt[2] * k_, 1)
                # (and brighter toward the start's heading -- GL's sky over the start (field 1150, heading +37 deg) reads 108 where
                # it reads 31-38 down the stretch (headings -8 to -35): x (1 + SKY_GLOW * max(0, cos(heading - 37 deg))^10))
                gain_ = float(os.environ.get('SKY_GLOW', '2.0'))
                if gain_ > 0 and nd.outputs['Color'].links:
                    tc_ = nt_.nodes.new('ShaderNodeTexCoord')
                    dt_ = nt_.nodes.new('ShaderNodeVectorMath'); dt_.operation = 'DOT_PRODUCT'
                    dt_.inputs[1].default_value = (0.801, -0.598, 0.0)
                    nt_.links.new(tc_.outputs['Generated'], dt_.inputs[0])
                    mx_ = nt_.nodes.new('ShaderNodeMath'); mx_.operation = 'MAXIMUM'; mx_.inputs[1].default_value = 0.0
                    nt_.links.new(dt_.outputs['Value'], mx_.inputs[0])
                    pw_ = nt_.nodes.new('ShaderNodeMath'); pw_.operation = 'POWER'; pw_.inputs[1].default_value = 10.0
                    nt_.links.new(mx_.outputs[0], pw_.inputs[0])
                    ma_ = nt_.nodes.new('ShaderNodeMath'); ma_.operation = 'MULTIPLY_ADD'
                    ma_.inputs[1].default_value = gain_; ma_.inputs[2].default_value = 1.0
                    nt_.links.new(pw_.outputs[0], ma_.inputs[0])
                    sm_ = nt_.nodes.new('ShaderNodeMix'); sm_.data_type = 'RGBA'; sm_.blend_type = 'MULTIPLY'
                    sm_.inputs['Factor'].default_value = 1.0
                    outs_ = [l_.to_socket for l_ in nd.outputs['Color'].links]
                    nt_.links.new(nd.outputs['Color'], sm_.inputs[6])
                    # (lane 8: and darker down the stretch's far end -- GL's sky reads 37 at 1381, 31 at 1429 and 14 at 1495 / 1600, whose
                    # headings turn toward +y (the view's y: 0.15, 0.57, 0.91, 0.98): x (1 - SKY_DIM * max(0, y)^SKY_DIM_POW))
                    dim_ = float(os.environ.get('SKY_DIM', '0.9'))
                    dy_ = nt_.nodes.new('ShaderNodeVectorMath'); dy_.operation = 'DOT_PRODUCT'
                    dy_.inputs[1].default_value = (0.0, 1.0, 0.0)
                    nt_.links.new(tc_.outputs['Generated'], dy_.inputs[0])
                    dm_ = nt_.nodes.new('ShaderNodeMath'); dm_.operation = 'MAXIMUM'; dm_.inputs[1].default_value = 0.0
                    nt_.links.new(dy_.outputs['Value'], dm_.inputs[0])
                    dp_ = nt_.nodes.new('ShaderNodeMath'); dp_.operation = 'POWER'
                    dp_.inputs[1].default_value = float(os.environ.get('SKY_DIM_POW', '1.07'))
                    nt_.links.new(dm_.outputs[0], dp_.inputs[0])
                    da_ = nt_.nodes.new('ShaderNodeMath'); da_.operation = 'MULTIPLY_ADD'
                    da_.inputs[1].default_value = -dim_; da_.inputs[2].default_value = 1.0
                    nt_.links.new(dp_.outputs[0], da_.inputs[0])
                    mm_ = nt_.nodes.new('ShaderNodeMath'); mm_.operation = 'MULTIPLY'
                    nt_.links.new(ma_.outputs[0], mm_.inputs[0])
                    nt_.links.new(da_.outputs[0], mm_.inputs[1])
                    nt_.links.new(mm_.outputs[0], sm_.inputs[7])
                    for t_ in outs_:
                        nt_.links.new(sm_.outputs[2], t_)
    if '--world-scale' in argv:   # (the night sky's light and its colour seen: the world's background scaled)
        ks = float(opt('--world-scale', '1.0'))
        if sc.world and sc.world.use_nodes:
            for nd in sc.world.node_tree.nodes:
                if nd.type == 'BACKGROUND':
                    nd.inputs['Strength'].default_value *= ks
    tag = opt('--tag', '')
    sc.render.resolution_x, sc.render.resolution_y = w, h
    if clay:
        # clay: every new surface one matte grey (the fence keeps its mesh's see-through), under an even sky and AO; lights off
        grey = bpy.data.materials.new('of_clay')
        grey.use_nodes = True
        grey.node_tree.nodes['Principled BSDF'].inputs['Base Color'].default_value = (0.62, 0.62, 0.6, 1)
        grey.node_tree.nodes['Principled BSDF'].inputs['Roughness'].default_value = 0.9
        for ob in sc.objects:
            if ob.type == 'LIGHT':
                ob.hide_render = True
            elif ob.type == 'MESH' and not ob.hide_render:
                for slot in ob.material_slots:
                    m = slot.material
                    if m and m.name in ('of_fence', 'of_chainlink'):
                        g = m.copy()
                        g.name = 'of_clay_fence'
                        bb_ = g.node_tree.nodes['Principled BSDF']
                        for l in list(bb_.inputs['Base Color'].links):
                            g.node_tree.links.remove(l)
                        bb_.inputs['Base Color'].default_value = (0.62, 0.62, 0.6, 1)
                        bb_.inputs['Metallic'].default_value = 0.0
                        bb_.inputs['Roughness'].default_value = 0.9
                        slot.material = g
                    else:
                        slot.material = grey
        w_ = bpy.data.worlds.new('of_clay_sky')
        w_.use_nodes = True
        w_.node_tree.nodes['Background'].inputs['Color'].default_value = (1, 1, 1, 1)
        w_.node_tree.nodes['Background'].inputs['Strength'].default_value = 1.0
        sc.world = w_
        sc.render.engine = 'CYCLES'
        sc.cycles.device = 'CPU'
        sc.render.threads_mode = 'FIXED'
        sc.render.threads = int(opt('--threads', '4'))
        sc.cycles.samples = 32
        sc.cycles.use_denoising = True
        sc.cycles.max_bounces = 3
        sc.view_settings.view_transform = 'Standard'
        sc.render.film_transparent = True
        sc.render.filepath = os.path.join(OUT, 'clay.png')
    else:
        sc.render.engine = 'CYCLES'
        sc.cycles.device = 'CPU'
        sc.render.threads_mode = 'FIXED'
        sc.render.threads = int(opt('--threads', '4'))
        sc.cycles.samples = int(opt('--samples', '128'))
        sc.cycles.use_denoising = True
        sc.cycles.max_bounces = 6
        sc.view_settings.view_transform = {'Khronos': 'Khronos PBR Neutral'}.get(opt('--view', 'AgX'), opt('--view', 'AgX'))
        try:
            sc.view_settings.look = 'AgX - Punchy' if sc.view_settings.view_transform == 'AgX' else 'None'
        except TypeError:
            pass
        sc.view_settings.exposure = float(opt('--exposure', '0.3'))
        sc.render.filepath = os.path.join(OUT, f'remaster{tag}_{w}x{h}.png')
        if '--daylight' in sys.argv:
            daylight(sc)
            sc.render.filepath = os.path.join(OUT, f'remaster_day_{w}x{h}.png')
    if not clay:
        glare(sc)
    bpy.ops.render.render(write_still=True)
    print('RENDERED', sc.render.filepath)


def glare(sc):
    """the lights' glow: a bloom of what is brighter than the lit scene (the chevrons, the lamp heads, lit windows)"""
    ng = bpy.data.node_groups.new('of_comp', 'CompositorNodeTree')
    ng.interface.new_socket('Image', in_out='OUTPUT', socket_type='NodeSocketColor')
    rl = ng.nodes.new('CompositorNodeRLayers')
    g = ng.nodes.new('CompositorNodeGlare')
    g.inputs['Type'].default_value = 'Bloom'
    g.inputs['Threshold'].default_value = float(opt('--glare-threshold', '0.3'))
    g.inputs['Strength'].default_value = float(opt('--glare', '1.2'))
    g.inputs['Size'].default_value = float(opt('--glare-size', '0.7'))   # (lane 7: settable; 0.7 fogged the whole frame)
    out = ng.nodes.new('NodeGroupOutput')
    if not any(o.pass_index == UNLIT_PASS and not o.hide_render for o in sc.objects):
        ng.links.new(rl.outputs['Image'], g.inputs['Image'])
        ng.links.new(g.outputs['Image'], out.inputs[0])
    else:
        # (phase 1h lane 6) the game's fullbright objects (the start flags: UNLIT_PASS) carry their display white as a large
        # emission (UNLIT_WHITE), which would bloom over the whole frame: the bloom is taken from the image with them held at
        # UNLIT_BLOOM (the soft halo GL draws round each flag against the sky), and only that bloom is added to the frame
        for vl in sc.view_layers:
            vl.use_pass_object_index = True
        def mix(kind, a, b):
            m = ng.nodes.new('ShaderNodeMix'); m.data_type = 'RGBA'; m.blend_type = kind
            m.inputs['Factor'].default_value = 1.0
            ng.links.new(a, m.inputs[6]); ng.links.new(b, m.inputs[7])
            return m.outputs[2]
        ix = ng.nodes.new('CompositorNodeIDMask')
        ix.inputs['Index'].default_value = UNLIT_PASS
        ng.links.new(next(o_ for o_ in rl.outputs if o_.name in ('Object Index', 'IndexOB')), ix.inputs['ID value'])
        k = ng.nodes.new('ShaderNodeMath'); k.operation = 'MULTIPLY_ADD'
        k.inputs[1].default_value = float(opt('--unlit-bloom', UNLIT_BLOOM)) / UNLIT_WHITE - 1.0; k.inputs[2].default_value = 1.0
        ng.links.new(ix.outputs['Alpha'], k.inputs[0])
        held = mix('MULTIPLY', rl.outputs['Image'], k.outputs[0])
        ng.links.new(held, g.inputs['Image'])
        bloom = mix('SUBTRACT', g.outputs['Image'], held)
        ng.links.new(mix('ADD', rl.outputs['Image'], bloom), out.inputs[0])
    sc.compositing_node_group = ng
    sc.render.use_compositing = True



def daylight(sc):
    """the same frame by day (a check that the far trees and the facades hold up in daylight): a clear sky and a sun, the night's
    lights off"""
    w_ = bpy.data.worlds.new('of_day')
    w_.use_nodes = True
    nt = w_.node_tree
    sky = nt.nodes.new('ShaderNodeTexSky')
    for t in ('MULTIPLE_SCATTERING', 'NISHITA', 'HOSEK_WILKIE'):
        try:
            sky.sky_type = t
            break
        except TypeError:
            continue
    try:
        sky.sun_elevation = math.radians(38)
        sky.sun_rotation = math.radians(200)
    except AttributeError:
        pass
    nt.links.new(sky.outputs['Color'], nt.nodes['Background'].inputs['Color'])
    nt.nodes['Background'].inputs['Strength'].default_value = 0.22
    sc.world = w_
    for ob in sc.objects:
        if ob.type == 'LIGHT':
            ob.hide_render = True
    sun = bpy.data.lights.new('of_day_sun', 'SUN')
    sun.energy = 3.2
    sun.angle = math.radians(0.6)
    so = bpy.data.objects.new('of_day_sun', sun)
    so.rotation_euler = (math.radians(52), 0, math.radians(200))
    sc.collection.objects.link(so)
    sc.view_settings.exposure = -0.6


def closeups():
    """facade by facade: a camera square-on to each building piece (its main plane, from the street's side), framing it; only
    that piece shown (the original's piece in base.blend, its texels unlit; the remaster's object(s) replacing it, by night and
    by day), against the sky"""
    names = opt('--pieces', '').split(',')
    which = opt('--blend', 'remaster')
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, which + '.blend'), load_ui=False)
    sc = bpy.context.scene
    day = '--daylight' in sys.argv
    if which == 'remaster':
        sc.render.engine = 'CYCLES'
        sc.cycles.samples = int(opt('--samples', '48'))
        sc.cycles.use_denoising = True
        sc.render.threads_mode = 'FIXED'
        sc.render.threads = int(opt('--threads', '4'))
        sc.view_settings.view_transform = 'AgX'
        sc.view_settings.exposure = float(opt('--exposure', '0.3'))
        if day:
            daylight(sc)
    else:
        # (the original's texels are not kept in base.blend: back from the dump, for this reference view only)
        d = np.load(DUMP, allow_pickle=True)
        for m in bpy.data.materials:
            if m.name.startswith('n64_') and m.node_tree:
                for n in m.node_tree.nodes:
                    if n.type == 'TEX_IMAGE':
                        im, _, _ = n64_image(d, int(m.name[4:20], 16))
                        if im:
                            n.image = im
    sc.render.resolution_x = sc.render.resolution_y = int(opt('--size', '640'))
    eye, fwd, up, fov = camera()
    cam = sc.camera
    cam.data.clip_start, cam.data.clip_end = 0.1, 8000
    for nm in names:
        src = bpy.data.objects.get(nm)
        if src is None:
            print('CLOSEUP missing', nm)
            continue
        show = {src.name} if which == 'base' else {o.name for o in sc.objects if o.get('replaces') == nm or nm in str(o.get('replaces_all', '')).split(',')}
        for o in sc.objects:
            if o.type in ('MESH', 'CURVES', 'EMPTY'):
                o.hide_render = o.name not in show
        mw = src.matrix_world
        vs = [mw @ v.co for v in src.data.vertices]
        # the main plane: the area-weighted normal of the faces most like the largest one
        polys = sorted(src.data.polygons, key=lambda p_: -p_.area)
        n0 = (mw.to_3x3() @ polys[0].normal).normalized()
        nrm = sum(((mw.to_3x3() @ p_.normal).normalized() * p_.area for p_ in polys if abs((mw.to_3x3() @ p_.normal).normalized().dot(n0)) > 0.9 and (mw.to_3x3() @ p_.normal).normalized().dot(n0) > 0), Vector())
        nrm.z = 0
        nrm = nrm.normalized() if nrm.length > 1e-6 else Vector((1, 0, 0))
        c = sum(vs, Vector()) / len(vs)
        if nrm.dot(eye - c) < 0:
            nrm = -nrm
        right = Vector((0, 0, 1)).cross(nrm).normalized()
        upv = nrm.cross(right)
        ext = max(max(abs((v - c).dot(right)) for v in vs), max(abs((v - c).dot(upv)) for v in vs))
        fov_ = math.radians(40)
        dist = ext / math.tan(fov_ / 2) * 1.12 + 1.0
        cam.data.sensor_fit = 'VERTICAL'
        cam.data.angle_y = fov_
        cam.matrix_world = Matrix.Translation(c + nrm * dist) @ Matrix((right, upv, nrm)).transposed().to_4x4()
        tag = 'base' if which == 'base' else ('day' if day else 'night')
        sc.render.filepath = os.path.join(OUT, 'closeups', f'{nm}_{tag}.png')
        bpy.ops.render.render(write_still=True)
        print('CLOSEUP', nm, tag, 'shown', len(show), 'size %.1f m' % (2 * ext))


# ---------------------------------------------------------------- phase 1: v2's scene with its sidewalks, a facade wash and the buildings
KERB_H = 0.13   # the sidewalk's height over the road at its kerb, m


def raised_kerb(sw, road_pts, col, src):
    """the sidewalk sw raised KERB_H (its surface), and along its edges that meet the road a kerb: a concrete kerbstone 0.16 m wide
    whose top lies flush with the sidewalk and whose face drops to the road (its top edge rounded), a 0.3 m gutter of smoother darker
    concrete on the road at its foot; its other edges a skirt down to the ground (no gap at the grass)"""
    on_road = lambda q: (round(q.x, 1), round(q.y, 1), round(q.z, 1)) in road_pts
    mw = sw.matrix_world
    me = sw.data
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.01)   # (the dump's triangles share no corners: weld them, so only the outline is a boundary)
    bm.transform(mw)
    bm.edges.ensure_lookup_table()
    edges = []
    for e in bm.edges:
        if not e.is_boundary:
            continue
        a, b = e.verts[0].co.copy(), e.verts[1].co.copy()
        f = e.link_faces[0]
        inward = f.calc_center_median() - (a + b) / 2
        inward -= f.normal * inward.dot(f.normal)
        if inward.length < 1e-6 or (b - a).length < 0.05:
            continue
        edges.append((a, b, inward.normalized(), on_road(a) and on_road(b)))
    up = Vector((0, 0, 1))
    for v in bm.verts:
        v.co += up * KERB_H
    bm.transform(mw.inverted())
    bm.to_mesh(me)
    bm.free()
    out = bmesh.new()
    uvl = out.loops.layers.uv.new('UVMap')
    nk = ns = 0
    for a, b, inward, road in edges:
        along = b - a
        L = along.length
        ex = along.normalized()
        ey = inward - ex * inward.dot(ex)
        ey.normalize()
        if road:
            r = bmesh.ops.create_cube(out, size=1.0)
            bmesh.ops.scale(out, vec=(L + 0.01, 0.16, KERB_H + 0.08), verts=r['verts'])
            bmesh.ops.transform(out, matrix=Matrix((ex, ey, ex.cross(ey).normalized() if ex.cross(ey).z > 0 else -ex.cross(ey).normalized())).transposed().to_4x4(), verts=r['verts'])
            bmesh.ops.translate(out, vec=tuple((a + b) / 2 + ey * 0.08 + up * (KERB_H - (KERB_H + 0.08) / 2 + 0.006)), verts=r['verts'])
            for f in {f for v in r['verts'] for f in v.link_faces}:
                f.material_index = 0
            g = [a + up * 0.004, b + up * 0.004, b - ey * 0.3 + up * 0.004, a - ey * 0.3 + up * 0.004]
            gf = out.faces.new([out.verts.new(tuple(q)) for q in g])
            if gf.normal.z < 0:
                gf.normal_flip()
            gf.material_index = 1
            nk += 1
        else:
            q = [a + up * KERB_H, b + up * KERB_H, b - up * 0.03, a - up * 0.03]
            sf = out.faces.new([out.verts.new(tuple(x)) for x in q])
            if sf.normal.dot(-ey) < 0:
                sf.normal_flip()
            sf.material_index = 2
            ns += 1
    km = bpy.data.meshes.new('of_kerb_' + src.name)
    out.to_mesh(km)
    out.free()
    m = bpy.data.materials.get('of_kerb') or pbr('of_kerb', 'concrete_wall_003', 1.2, (0.78, 0.77, 0.75), 0.6)
    mg = bpy.data.materials.get('of_kerb_gutter') or pbr('of_kerb_gutter', 'brushed_concrete', 1.5, (0.32, 0.32, 0.33), 0.55)
    km.materials.append(m)
    km.materials.append(mg)
    km.materials.append(sw.data.materials[0])
    ob = tagged(km.name, km, None, src, col)
    mod = ob.modifiers.new('round', 'BEVEL')
    mod.width = 0.015
    mod.segments = 3
    mod.limit_method = 'ANGLE'
    print('KERB', src.name, nk, 'kerb edges', ns, 'skirt edges')
    return ob


def phase1():
    """v2's scene (--from: its remaster.blend) as it is, with three things added: the missing sidewalks (the strip the lamps stand on,
    the concrete ground at 32cb6a77 the v2 facade builder took for a wall) and every pavement in our concrete slabs, raised on a
    kerb with its gutter; the buildings rebuilt from their own structural specs (oneframe_facade.STRUCT: every facade key in the
    frame), with rooms behind their windows; a soft wash on the new facades from the street lamps near them (light-linked to the
    facades only). The road, rails, grass, trees, lamps, sky and v2's lights are not touched."""
    bpy.ops.wm.open_mainfile(filepath=opt('--from', ''), load_ui=False)
    os.makedirs(TEX, exist_ok=True)
    sc = bpy.context.scene
    if sc.world and sc.world.node_tree and 'Background' in sc.world.node_tree.nodes:   # (phase 1g: the moon over the start)
        moon_disc(sc.world.node_tree)
    base_col = bpy.data.collections['n64_base']
    col = bpy.data.collections['remaster']
    d = np.load(DUMP, allow_pickle=True)
    slab = slab_material('of_pavement_slab', 0.62, 1.35)
    road_pts = set()
    for o in base_col.objects:
        if ROLE.get(int(o['n64_tex'], 16)) == 'road':
            for v in o.data.vertices:
                q = o.matrix_world @ v.co
                road_pts.add((round(q.x, 1), round(q.y, 1), round(q.z, 1)))
    # 1. the sidewalks
    pav = []
    for ob in list(col.objects):
        if ob.type == 'MESH' and any(s_.material and s_.material.name == 'of_pavement' for s_ in ob.material_slots):
            for s_ in ob.material_slots:
                s_.material = slab
            pav.append(ob)
    from bpy_extras.object_utils import world_to_camera_view
    nm = 'n64_d9cdd6c7882e5d82_002'
    src = bpy.data.objects[nm]
    road_ob = bpy.data.objects['of_' + nm]
    side = {p.index for p in src.data.polygons if world_to_camera_view(sc, sc.camera, src.matrix_world @ p.center).x * 1920 < 1300}
    for p in src.data.polygons:   # (the road part's corners: the strip's kerb runs along them)
        if p.index not in side:
            for vi in p.vertices:
                q = src.matrix_world @ src.data.vertices[vi].co
                road_pts.add((round(q.x, 1), round(q.y, 1), round(q.z, 1)))
    bm = bmesh.new()
    bm.from_mesh(road_ob.data)
    bm.faces.ensure_lookup_table()
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index in side], context='FACES')
    bm.to_mesh(road_ob.data)
    bm.free()
    m2 = src.data.copy()
    m2.name = 'of_' + nm + '_sidewalk'
    m2.materials.clear()
    bm = bmesh.new()
    bm.from_mesh(m2)
    bm.faces.ensure_lookup_table()
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in side], context='FACES')
    bm.to_mesh(m2)
    bm.free()
    pav.append(tagged(m2.name, m2, slab, src, col))
    print('SIDEWALK lamps strip', len(side), 'faces from', nm)
    old = bpy.data.objects.get('of_n64_32cb6a77b706656f_000')
    if old:
        bpy.data.objects.remove(old)
    src = bpy.data.objects['n64_32cb6a77b706656f_000']
    pav.append(tagged('of_n64_32cb6a77b706656f_000', copy_mesh(src, 'of_n64_32cb6a77b706656f_000'), slab, src, col))
    for ob in pav:
        raised_kerb(ob, road_pts, col, bpy.data.objects[ob['replaces']])
    # 2. the buildings
    if STAGE == 'phase1b':
        return phase1b_buildings(sc, base_col, col, d)
    street = {}   # (each face toward the frame's camera, as v2 built them: this frame sees every one of them from its street)
    eye = camera()[0]
    mats_of = {}
    fac = []
    for ob in list(col.objects):
        if 'facade_kind' not in ob.keys():
            continue
        key = int(ob['n64_tex'], 16)
        if key not in F.STRUCT:
            continue
        src = bpy.data.objects[ob['replaces']]
        tex = tex_array(d, key)
        if key not in mats_of:
            mats_of[key] = F.struct_materials('%016x' % key, tex, F.STRUCT[key], pbr, ART, TEX)[:2]
        mats, kind = mats_of[key]
        bpy.data.objects.remove(ob)
        res = F.build_struct('of_' + src.name, src, key, tex, eye, mats, seed=zlib.crc32(src.name.encode()) & 0xffff, street=street.get(src.name))
        if res:
            fac.append(tagged('of_' + src.name, res[0], None, src, col, {'facade_kind': kind, 'windows': res[1]}))
    print('BUILDINGS rebuilt', len(fac), 'pieces of', len(mats_of), 'buildings')
    # 3. the wash: each street lamp near a facade lights it a little, sideways (light-linked to the facades only)
    rc = bpy.data.collections.new('of_facade_receivers')
    for o in fac:
        rc.objects.link(o)
    lamps = [o for o in bpy.data.objects if o.type == 'LIGHT' and o.name.startswith('of_lamp_flood_')]
    k = float(opt('--wash', '2.0'))
    reach = float(opt('--wash-reach', '45'))
    nl = 0
    for o in fac:
        vs = [o.matrix_world @ v.co for v in o.data.vertices]
        c = sum(vs, Vector()) / len(vs)
        for lp in lamps:
            dv = c - lp.location
            dh = Vector((dv.x, dv.y, 0)).length
            if dh > reach:
                continue
            ld = bpy.data.lights.new(f'of_facade_wash_{nl:03d}', 'SPOT')
            ld.energy = lp.data.energy * k * min(6.0, max(0.15, (dh / 15.0) ** 2))   # (however far the facade: its light there as at 15 m)
            ld.color = lp.data.color
            ld.spot_size = math.radians(80)
            ld.spot_blend = 1.0
            ld.shadow_soft_size = 0.4
            lo = bpy.data.objects.new(ld.name, ld)
            lo.location = lp.location
            lo.rotation_euler = dv.normalized().to_track_quat('-Z', 'Y').to_euler()
            lo.light_linking.receiver_collection = rc
            lo.visible_glossy = False   # (a wash: no lamp's image in the glass)
            for t in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces'):
                lo[t] = o[t]
            col.objects.link(lo)
            nl += 1
    print('WASH', nl, 'lamp washes on', len(fac), 'facade pieces')
    # (phase 1h: Cycles stops a ray after 8 transparent surfaces and returns black -- the thrusters' cone, seen through both its sides
    # and its layers, drew a solid black band at its foot; 64 lets every layer the game blends add its light)
    bpy.context.scene.cycles.transparent_max_bounces = 64
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'remaster.blend'))


# ---------------------------------------------------------------- phase 1b: every building in the stretch, from its own spec
def append_stretch(base_col, keys):
    """the stretch's building pieces v2's scene lacks (it holds the pieces within 900 ft of field 1429's camera): from the whole
    stretch's base (--stretch-base: rebuild-assets/oneframe/ingame/base.blend), each piece not already here (by its key and its
    middle), into n64_base hidden, tagged stretch_only (seen from the drive's other cameras and in the crops, not in field 1429)"""
    path = opt('--stretch-base', '')
    if not path:
        return []
    have = {}
    for o in base_col.objects:
        vs = [o.matrix_world @ v.co for v in o.data.vertices]
        if vs:
            have.setdefault(o['n64_tex'], []).append(sum(vs, Vector()) / len(vs))
    with bpy.data.libraries.load(path, link=False) as (src, dst):
        dst.objects = [n for n in src.objects if n.startswith('n64_') and int(n[4:20], 16) in keys]
    added = []
    for o in dst.objects:
        if o is None:
            continue
        vs = [o.matrix_world @ v.co for v in o.data.vertices]
        c = sum(vs, Vector()) / max(1, len(vs))
        if any((c - q).length < 1.0 for q in have.get(o['n64_tex'], [])):
            bpy.data.objects.remove(o)
            continue
        o.name = 'n64_%s_s%03d' % (o['n64_tex'], len(added))
        o['stretch_only'] = 1
        o.hide_render = True
        o.hide_viewport = True
        base_col.objects.link(o)
        added.append(o)
    print('STRETCH pieces added', len(added))
    return added


VENUE_MESH = os.path.join(HERE, '..', 'content', 'meshes', 'track4_mesh.json')
VENUE_CHEVRON_VSCALE = 2.0   # (lane 6: GL 1150 draws this board's chevrons about twice ours along it (its lit one ~130 px, ours ~70))
CHEVRON_REACH = 150.0   # m: the venue's chevron boards this close to one of the drive frames' cameras


def venue_chevrons(base_col, col):
    """(phase 1h lane 4) the chevron boards the stretch's base lacks (field 1150's right-hand sign: the board run from beside the
    camera along the shopfronts to 4171_000, which the dump of the stretch never held): every 4171 board of the venue's own mesh
    (tools/content/meshes/track4_mesh.json, the game's display lists in game feet) within CHEVRON_REACH of a drive frame's camera
    and not already in the scene, as the game's own triangles and uv (u = s/512 across its height, v = 1 - t/4096 along it, as the
    dump's 4171 pieces), built as the chevron board is (of_chevron, its light), tagged stretch_only"""
    if not os.path.exists(VENUE_MESH) or 'of_chevron' not in bpy.data.materials:
        print('VENUE_CHEVRONS none (no venue mesh or no chevron material)')
        return 0
    vm = json.load(open(VENUE_MESH))
    mi = {i for i, m in enumerate(vm['materials']) if (m['tex'] or '').lower() == '%016x' % 0x41711a7a961379d0}
    eyes = []
    for f in glob.glob(os.path.join(HERE, 'oneframe_camera_f*.json')):
        e = json.load(open(f))['eye']
        eyes.append(Vector(S.b(r2_to_game(e))))
    have = [o for o in bpy.data.objects if o.type == 'MESH' and o.get('n64_tex') == '%016x' % 0x41711a7a961379d0]
    hv, hf = [], []
    for o in have:
        b = len(hv)
        hv += [o.matrix_world @ v.co for v in o.data.vertices]
        hf += [tuple(b + i for i in p.vertices) for p in o.data.polygons]
    ht = BVHTree.FromPolygons(hv, hf) if hf else None
    tris = []
    for t in vm['triangles']:
        if t['m'] not in mi:
            continue
        P = [Vector(S.b(tuple(q))) for q in t['p']]
        c = sum(P, Vector()) / 3
        if min((c - e).length for e in eyes) > CHEVRON_REACH:
            continue
        if ht is not None and ht.find_nearest(c, 0.5)[0] is not None:
            continue
        tris.append(t)
    # (one board per run of triangles sharing corners: each its own light)
    par = list(range(len(tris)))

    def find(x):
        while par[x] != x:
            par[x] = par[par[x]]
            x = par[x]
        return x
    corner = {}
    for i, t in enumerate(tris):
        for q in t['p']:
            k = tuple(round(x) for x in q)
            if k in corner:
                par[find(i)] = find(corner[k])
            else:
                corner[k] = i
    runs = {}
    for i in range(len(tris)):
        runs.setdefault(find(i), []).append(tris[i])
    n = 0
    for run in runs.values():
        me = mesh_from('of_n64_41711a7a961379d0_v%03d' % n, [t['p'] for t in run], [t['uv'] for t in run], (512, 4096 * VENUE_CHEVRON_VSCALE))
        me.materials.append(bpy.data.materials['of_chevron'])
        ob = bpy.data.objects.new(me.name, me)
        ob['n64_tex'] = '%016x' % 0x41711a7a961379d0
        ob['n64_piece'] = me.name[3:]
        ob['n64_seg'] = 0
        ob['replaces'] = me.name[3:]
        ob['stretch_only'] = 1
        ob['venue_board'] = 1
        col.objects.link(ob)
        c = sum((ob.matrix_world @ v.co for v in me.vertices), Vector()) / len(me.vertices)
        chevron_light(ob, col, eye=min(eyes, key=lambda e: (e - c).length))
        for lo in col.objects:
            if lo.type == 'LIGHT' and lo.get('replaces') == ob['replaces']:
                lo['stretch_only'] = 1
        n += 1
    print('VENUE_CHEVRONS %d boards (%d triangles) the stretch lacked' % (n, len(tris)))
    return n


STANDIN_GREY = 0.16
# (phase 1h) the street the drive looks down at field 1600, past the stretch's base: the lit 2049 towers at its end (1699 and its
# neighbours, 430-680 m off, up to 390 m tall), game feet: x, z boxes
FAR_BOXES = [((5250.0, 5650.0), (-2000.0, -1300.0))]
FAR_KEYS = {0x1699839b604819b7}   # (only the identified 2049 tower: the box's other keys -- an olive mass over the street in the first
# render, not in the GL frame -- are not drawn)


def far_skyline(base_col, col, d):
    """(phase 1h) the far skyline as the game draws it: every triangle of the dump (work/layout.npz) in FAR_BOXES that the stretch's
    base does not hold (its key and place), as the original's own geometry and texels, unlit (the game's own look at that distance:
    its lit glazing bands are its texels), tagged stretch_only and far_skyline -- not rebuilt, not in field 1429, not a structure
    (structures.json is not renumbered)"""
    if d is None:
        return 0
    T, M, U = d['tris'], d['meta'], d['uvs']
    c = T.mean(1)
    sel = np.zeros(len(T), bool)
    for (x0, x1), (z0, z1) in FAR_BOXES:
        sel |= (c[:, 0] >= x0) & (c[:, 0] <= x1) & (c[:, 2] >= z0) & (c[:, 2] <= z1)
    sel &= (M[:, 2] == 0) & np.isin(M[:, 0], np.array(sorted(FAR_KEYS), np.uint64))
    have = {}
    for o in base_col.objects:
        mw = o.matrix_world
        for p_ in o.data.polygons:
            q = S.game(tuple(mw @ p_.center))
            have.setdefault(o['n64_tex'], set()).add((round(q[0] / 2), round(q[1] / 2), round(q[2] / 2)))
    sizes = {int(k): (int(w), int(h)) for k, w, h in zip(d['texkeys'], d['texw'], d['texh'])}
    n = 0
    for key in sorted(set(M[sel, 0].tolist())):
        kh = '%016x' % int(key)
        idx = [i for i in np.flatnonzero(sel & (M[:, 0] == key))
               if (round(c[i][0] / 2), round(c[i][1] / 2), round(c[i][2] / 2)) not in have.get(kh, set())]
        if not idx:
            continue
        w, h = sizes.get(int(key), (1, 1))
        me = mesh_from('of_far_%s' % kh, T[idx], U[idx], (w, h))
        im, _, _ = n64_image(d, int(key))
        if im is not None:
            im.pack()
            m_ = game_material('of_far_' + kh, im)
            for nd in m_.node_tree.nodes:
                if nd.type == 'TEX_IMAGE':
                    nd.extension = 'MIRROR'   # (the game's own wrap: its uv run 0..2 over a mirrored texture)
            me.materials.append(m_)
        ob = bpy.data.objects.new(me.name, me)
        ob['n64_tex'] = kh
        ob['stretch_only'] = 1
        ob['far_skyline'] = 1
        ob.hide_render = True
        col.objects.link(ob)
        n += len(idx)
    print('FAR SKYLINE triangles', n)
    return n


def standin_ground(base_col, col, keys, d=None):
    """the ground and road beyond v2's frame, for the drive's other cameras (v2's scene holds no ground past its own frame, so they
    showed sky under the buildings): every piece of the stretch's base (--stretch-base) that lies mostly flat, is not a building or
    prop key and is not already in the scene, as the original's own geometry in one neutral matte grey (of_standin_ground: a
    stand-in, labelled as such in the review, not a rebuild), tagged stretch_only (not in field 1429)"""
    path = opt('--stretch-base', '')
    if not path:
        return []
    have = {}
    for o in base_col.objects:
        vs = [o.matrix_world @ v.co for v in o.data.vertices]
        if vs:
            have.setdefault(o['n64_tex'], []).append(sum(vs, Vector()) / len(vs))
    with bpy.data.libraries.load(path, link=False) as (src, dst):
        dst.objects = [n for n in src.objects if n.startswith('n64_') and int(n[4:20], 16) not in keys and int(n[4:20], 16) != FENCE_KEY]
    m = bpy.data.materials.new('of_standin_ground')
    m.use_nodes = True
    b = m.node_tree.nodes['Principled BSDF']
    b.inputs['Base Color'].default_value = (STANDIN_GREY, STANDIN_GREY, STANDIN_GREY * 1.03, 1)
    b.inputs['Roughness'].default_value = 0.92
    n = 0
    for o in dst.objects:
        if o is None:
            continue
        me = o.data
        area = sum(p.area for p in me.polygons)
        flat = sum(p.area for p in me.polygons if abs((o.matrix_world.to_3x3() @ p.normal).normalized().z) > 0.6)
        vs = [o.matrix_world @ v.co for v in me.vertices]
        c = sum(vs, Vector()) / max(1, len(vs))
        if area < 1e-3 or flat < 0.7 * area or any((c - q).length < 1.0 for q in have.get(o['n64_tex'], [])):
            bpy.data.objects.remove(o)
            continue
        o.name = 'of_standin_%s_%03d' % (o['n64_tex'], n)
        # (phase 1h: 3 cm under v2's ground -- a stretch piece that only partly covers one of v2's (its centre elsewhere) lay in v2's
        # plane, and the two shadowed each other: the black road under the camera at field 1381. v2's surface wins where both are)
        o.matrix_world.translation.z -= 0.03
        me.materials.clear()
        # (phase 1h: the stretch's road, pavement, plaza and grass in the materials v2's frame gives them -- the road its paint over
        # wet asphalt, its cable car rails; the rest of the ground, which v2 never built, the neutral stand-in)
        key_ = int(o['n64_tex'], 16)
        role_ = ROLE.get(key_)
        mat_ = None
        if role_ == 'road' and d is not None:
            mat_ = bpy.data.materials.get('of_road_%016x' % key_)
            if mat_ is None:
                img_, _, _ = road_paint(d, key_)
                mat_ = road_material(img_, 'of_road_%016x' % key_)
            if key_ in RAILS:   # (the cable car's rails, from the piece's own uv: before they are scaled)
                try:
                    w_ = int(dict(zip((int(k) for k in d['texkeys']), d['texw'])).get(key_, 1))
                    t_ = cable_tracks(o, w_, col)
                    if t_ is not None:
                        t_['stretch_only'] = 1
                        t_.hide_render = True
                except Exception as e_:
                    print('STANDIN rails failed', o.name, e_)
            uvl_ = me.uv_layers.active
            if uvl_ is not None:   # (as v2's road: the base's uv span the mirrored paint, u 0..2 -> the paint's 0..1)
                for l_ in uvl_.data:
                    l_.uv = (l_.uv[0] * 0.5, l_.uv[1])
        elif role_ in ('pavement', 'plaza', 'grass', 'far_ground'):
            mat_ = bpy.data.materials.get({'pavement': 'of_pavement_slab', 'plaza': 'of_plaza', 'grass': 'of_grass', 'far_ground': 'of_far'}[role_]) \
                or bpy.data.materials.get('of_pavement')
        me.materials.append(mat_ or m)
        if mat_ is not None:
            o['standin'] = 0
            o['stretch_ground'] = role_
            o['stretch_only'] = 1
            o.hide_render = True
            o.hide_viewport = False
            col.objects.link(o)
            n += 1
            continue
        o['stretch_only'] = 1
        o['standin'] = 1
        o.hide_render = True
        o.hide_viewport = False
        col.objects.link(o)
        n += 1
    print('STANDIN ground pieces', n)
    return n


def outward_faces(pieces, street):
    """each building face's outside: the side the game draws it on -- its winding (phase 1e: the original's pieces are drawn back-face
    culled; 78 of the 87 built pieces' winding agrees with the street side the game's ground query finds, and of the nine that
    disagree the ones checked -- ca5a, the steel door at the back of the court between two b171 houses, seen from field 1429 -- are
    drawn toward the camera the winding gives: the street query and the old "away from the building's middle" rule had turned a
    courtyard's walls out of it). Faces with the game's course on both sides are kept flat by the builder (both_sides)."""
    out = {}
    nag = ndis = 0
    for o in pieces:
        st = street.get(o.name)
        lst = []
        for gi, g in enumerate(F.face_groups(o)):
            n = g['n'].copy()
            s_ = st[gi] if st and gi < len(st) else None
            if s_ is not None and s_[0] != s_[1]:
                if (s_[2] if s_[0] else -s_[2]).dot(n) > 0:
                    nag += 1
                else:
                    ndis += 1
            lst.append(tuple(n))
        out[o.name] = lst
    print('OUTWARD faces by their winding; the street query agrees on %d, disagrees on %d' % (nag, ndis))
    return out


def structure_roles(base_col, pieces, tri_owner, bvh):
    """phase 1e: the pieces split into buildings and each face's role (tools/rebuild/structures.py), against the game's road
    centreline (keepout_flags.py --road); OUT/structures.json"""
    import subprocess
    import structures as STR
    import oneframe_facade2 as F2
    dst = os.path.join(TEX, '_road.npy')
    py = opt('--pil-python', os.environ.get('REBUILD_PYTHON', 'python3'))
    r = subprocess.run([py, '-I', os.path.join(HERE, 'keepout_flags.py'), '--road', dst], capture_output=True, text=True)
    print(r.stdout.strip() or r.stderr[-400:])
    road = [Vector(S.b(tuple(p))) for p in np.load(dst)]
    os.remove(dst)
    road = STR.densify(road)

    key_of = {o.name: o['n64_tex'] for o in base_col.objects}

    def ray(q, dirn, dist, ob):
        o0 = q.copy()
        left = dist
        for _ in range(6):
            hit = bvh.ray_cast(o0, dirn, left)
            if hit[0] is None:
                return None
            ow = tri_owner[hit[2]]
            if ow != ob.name and key_of.get(ow) != ob['n64_tex']:   # (another piece of the same texture -- the same lot, or the
                # original's doubled copy of this one -- is no party wall)
                return (hit[0] - q).length
            left -= hit[3] + 0.01
            o0 = hit[0] + dirn * 0.01
            if left <= 0:
                return None
        return None
    # (phase 1f: every street, not only the course -- the venue's own road, pavement and plaza geometry (ROLE), the original's and
    # the stretch's stand-in pieces, its flat polygons: a face with any of it in front, nearer than any wall, faces a street)
    from mathutils.bvhtree import BVHTree
    gv, gt = [], []
    for o in list(base_col.objects) + [o for o in bpy.data.objects if o.get('standin')]:
        if ROLE_PIECE.get(o.name, ROLE.get(int(o['n64_tex'], 16))) not in ('road', 'pavement', 'plaza', 'sidewalk_road'):
            continue
        mw, m3 = o.matrix_world, o.matrix_world.to_3x3()
        b0 = len(gv)
        gv += [mw @ v.co for v in o.data.vertices]
        gt += [tuple(b0 + i for i in p.vertices) for p in o.data.polygons if abs((m3 @ p.normal).normalized().z) > 0.6]
    gbvh = BVHTree.FromPolygons(gv, gt) if gt else None
    STREET_REACH = 18.0   # m: a street face's pavement or road starts within this of it

    def wall_ray(q, dirn, dist, ob):   # (the nearest wall in front: any piece but this one, flat ground skipped -- a hill's road)
        o0, left, run = q.copy(), dist, 0.0
        for _ in range(8):
            hit = bvh.ray_cast(o0, dirn, left)
            if hit[0] is None:
                return None
            run += hit[3]
            if tri_owner[hit[2]] != ob.name and abs(hit[1].z) <= 0.6:
                return run
            left -= hit[3] + 0.01
            run += 0.01
            o0 = hit[0] + dirn * 0.01
            if left <= 0:
                return None
        return None

    def street_ahead(pts, nn, ob):
        if gbvh is None:
            return None
        nh = Vector((nn.x, nn.y, 0))
        if nh.length < 1e-6:
            return None
        nh.normalize()
        side = Vector((-nh.y, nh.x, 0))
        c = sum(pts, Vector()) / len(pts)
        zlo = min(p.z for p in pts)
        w = max(abs((p - c).dot(side)) for p in pts)
        found = []
        for s_ in (-0.6, 0.0, 0.6):
            q = c + side * (s_ * w)
            q.z = zlo + 1.5
            block = wall_ray(q + nh * 0.05, nh, STREET_REACH, ob) or STREET_REACH
            d = 0.5
            while d <= block:
                p = q + nh * d
                hit = gbvh.ray_cast(Vector((p.x, p.y, zlo + 12.0)), Vector((0, 0, -1)), 24.0)
                if hit[0] is not None:
                    found.append((s_, d))
                    break
                d += 0.5
        if len(found) >= 2 and any(s_ == 0.0 for s_, _ in found):
            return min(d for _, d in found)
        return None
    res = STR.analyse(pieces, road, F2.face_groups2, F.convex_hull, ray, street_ahead)
    if STAGE != 'build1':   # (the builder's check never rewrites the scene's structures)
        json.dump({'buildings': res['buildings']}, open(os.path.join(OUT, 'structures.json'), 'w'), indent=1)
    cnt = {}
    for b in res['buildings']:
        for f in b['faces']:
            cnt[f[3]] = cnt.get(f[3], 0) + 1
    print('STRUCTURES', len(res['buildings']), 'buildings from', len(pieces), 'pieces; faces', cnt)
    return res['roles']


FENCE_KEY = 0x88860846c4b67f2d


def chainlink_fence(src, col):
    """phase 1b's chain-link, modelled: on the original's fence (its run and its height: the piece's outline, 32 m along a slope,
    two of its texture's tiles high, the lower drawn upright and the upper mirrored, the two meeting at its rails) --
      the mesh: diamond-woven galvanised wire, each wire a zig-zag picket (its bends 2.5 cm apart across, 2.5 cm up: diamonds 5 cm
        across and 5 cm high) hooked into its neighbours' bends, 3 mm wire as round curves (Cycles draws them as true round wire,
        so the lamps and the board catch it and the trees, grass and sky show through it), each picket's bends a wire's thickness
        in and out (the weave), the mesh sagging a little and bowing out mid-bay between posts;
      round steel line posts every 2.7 m (the original's posts, 5.5 m apart, and one between each pair), thicker terminal posts at
        its two ends, the original's pair of rails at its mid height (the texture's rail rows), a top rail, a tension wire along
        the foot"""
    mw = src.matrix_world
    ul = src.data.uv_layers[0].data
    us = [dd.uv[0] for dd in ul]
    u0, u1 = min(us) + 0.005, max(us) - 0.005
    gs = F.face_groups(src)
    T = max(gs, key=lambda g: len(g['uv']))['T']
    du = 0.025 / T.length   # (2.5 cm along the run in u)
    lines = {}

    def span(u):
        """the fence's foot and top at u (the original's outline there)"""
        k = round(u, 6)
        if k not in lines:
            pts = [q for seg in iso_line(src, 0, u) for q in seg]
            lines[k] = (min(pts, key=lambda q: q.z), max(pts, key=lambda q: q.z)) if pts else None
        return lines[k]
    nrm = gs[0]['n'].copy()
    eye = camera()[0]
    c0 = sum((mw @ v.co for v in src.data.vertices), Vector()) / len(src.data.vertices)
    if nrm.dot(eye - c0) < 0:
        nrm = -nrm
    nrm.z = 0
    nrm.normalize()
    posts = [u0] + [float(k) for k in range(math.ceil(u0 + 0.2), math.floor(u1 - 0.2) + 1)] + [u1]
    sag = lambda u: min(abs(u - p) for p in posts)   # (0 at a post, ~0.5 mid-bay in u)
    curves = []
    j = 0
    u = u0
    while u + du <= u1:
        a_, b_ = span(u), span(u + du)
        if a_ and b_:
            h = min((a_[1] - a_[0]).length, (b_[1] - b_[0]).length)
            nk = int(h / 0.025)
            pts = []
            for k in range(nk + 1):
                side = (k + j) % 2
                f_, t_ = (b_ if side else a_), k / nk
                q = f_[0].lerp(f_[1], t_)
                bay = math.sin(math.pi * min(1.0, sag(u) / 0.5)) if len(posts) > 1 else 0.0
                q = q + nrm * (0.0015 * (1 if side else -1) + 0.04 * bay * math.sin(math.pi * t_)) - Vector((0, 0, 0.03 * bay * t_))
                pts.append(q)
            curves.append(pts)
        u += du
        j += 1
    cv = bpy.data.hair_curves.new('of_chainlink_' + src.name)
    cv.add_curves([len(c) for c in curves])
    cv.position_data.foreach_set('vector', [x for c in curves for q in c for x in q])
    rad = cv.attributes.get('radius') or cv.attributes.new('radius', 'FLOAT', 'POINT')
    rad.data.foreach_set('value', [0.0015] * sum(len(c) for c in curves))
    m = bpy.data.materials.new('of_chainlink_wire')
    m.use_nodes = True
    nt = m.node_tree
    bb = nt.nodes['Principled BSDF']
    # (phase 1d: galvanised wire catches the lamps' and the board's light at a low angle: a lighter zinc, metallic, rough about 0.35)
    # (phase 1e: it still read dark from the low camera at metallic 0.8 -- a thin metallic wire returns only its mirror image of the
    # dark night round it, and the lamps' and the board's light only as glints. Hot-dip galvanising is a dull, spangled zinc that
    # scatters most of the light it gets: a light zinc grey, mostly diffuse, a broad sheen; the wire's curves drawn as true round
    # tubes (scene: cycles_curves 'THICK'), so no ribbon turns its back to a lamp)
    bb.inputs['Base Color'].default_value = (0.78, 0.8, 0.82, 1)
    bb.inputs['Metallic'].default_value = 0.3
    bb.inputs['Specular IOR Level'].default_value = 0.7
    tc = nt.nodes.new('ShaderNodeTexCoord')
    nz = nt.nodes.new('ShaderNodeTexNoise'); nz.inputs['Scale'].default_value = 0.8
    nt.links.new(tc.outputs['Object'], nz.inputs['Vector'])
    rr = nt.nodes.new('ShaderNodeMapRange')
    rr.inputs['To Min'].default_value, rr.inputs['To Max'].default_value = 0.4, 0.55   # (galvanising, dulled a little in patches)
    nt.links.new(nz.outputs['Fac'], rr.inputs['Value'])
    nt.links.new(rr.outputs['Result'], bb.inputs['Roughness'])
    cv.materials.append(m)
    ob = bpy.data.objects.new(cv.name, cv)
    for t in ('n64_tex', 'n64_piece', 'n64_seg'):
        ob[t] = src[t]
    ob['replaces'] = src.name
    col.objects.link(ob)
    # posts, rails, tension wire
    steel = pbr('of_fence_steel', None, 1, (0.6, 0.62, 0.64), 0.4, 0.45)   # (galvanised posts: as the wire, a little darker)
    try:
        bpy.context.scene.cycles_curves.shape = 'THICK'
    except Exception:
        pass
    bm = bmesh.new()

    def tube(p0, p1, r, seg=16):
        dv = p1 - p0
        if dv.length < 0.02:
            return
        rr_ = bmesh.ops.create_cone(bm, cap_ends=True, segments=seg, radius1=r, radius2=r, depth=dv.length)
        q = dv.normalized().to_track_quat('Z', 'Y')
        bmesh.ops.rotate(bm, cent=(0, 0, 0), matrix=q.to_matrix(), verts=rr_['verts'])
        bmesh.ops.translate(bm, verts=rr_['verts'], vec=tuple((p0 + p1) / 2))
    for i, pu in enumerate(posts):
        sp = span(min(max(pu, u0), u1))
        if not sp:
            continue
        term = i in (0, len(posts) - 1)
        r = 0.065 if term else 0.045
        off = -nrm * (r + 0.004)   # (behind the mesh)
        tube(sp[0] + off - Vector((0, 0, 0.4)), sp[1] + off + Vector((0, 0, 0.05)), r)
        dome = sp[1] + off + Vector((0, 0, 0.05))
        tube(dome, dome + Vector((0, 0, 0.06)), r * 1.15)   # (its cap)
        if term:   # (a terminal post's brace to the next post, at mid height)
            nx = span(posts[1] if i == 0 else posts[-2])
            if nx:
                tube(sp[0].lerp(sp[1], 0.47) + off, nx[0].lerp(nx[1], 0.47) - nrm * 0.05, 0.022)
    # rails: along the run at a height share t of the fence's foot..top; the original's pair either side of its mid height,
    # the top rail, the tension wire at the foot
    for t_, r_, off_ in ((0.453, 0.024, 0.03), (0.547, 0.024, 0.03), (0.995, 0.03, 0.035), (0.01, 0.004, 0.006)):
        k = 0
        prev = None
        uu = u0
        while True:
            sp = span(min(uu, u1))
            if sp:
                q = sp[0].lerp(sp[1], t_) - nrm * off_
                if prev is not None:
                    tube(prev, q, r_, 12)
                prev = q
            if uu >= u1:
                break
            uu = min(u1, uu + 0.5)
    pm = bpy.data.meshes.new('of_fenceposts1b_' + src.name)
    bm.to_mesh(pm)
    bm.free()
    pm.shade_smooth()
    tagged(pm.name, pm, steel, src, col)
    print('FENCE 1b: %d wires (%d points), %d posts' % (len(curves), sum(len(c) for c in curves), len(posts)))


# game objects the game draws additively (light added to the frame): key -> emission strength
# (GREENFLAME is an intensity-alpha texture -- grey 17 everywhere, its flame in the alpha -- that the game colours green as it draws
# it: the light is its alpha in the flame's green)
ADDITIVE_OBJECTS = {0x0b719a62e1cd37a1: (1.6, (0.0, 1.0, 0.05))}   # the start rockets' GREENFLAME thrusters (lane 6: GL's green is (73,184,43) at 1150, saturated, its core (139,241,120); 1.6: between 1.0 (81,166,69) and 1.8 (116,193,105); AgX desaturates it, a negative tint gains nothing)
ADDITIVE_OCCLUDE = float(os.environ.get('ADDITIVE_OCCLUDE', '0.85'))   # (lane 8) how much of what is behind the flame it hides
GAME_DRAWN = {0xd096ff03d9a7be32, LAMP_SPRITE}   # (phase 1h) the start lights: venue geometry shown as the game draws it
# (lane 8: and the street lamps -- the game's lamp is its sprite, a red-and-white striped post with its amber band glowing on the
# pole; v2's steel masts and their separate amber sleeves are hidden (their lights kept: the pools on the road))


FLAG_KEY = 0x5c07b56ad05c8a36
FLAG_GL_1150 = [(316, 543, 220), (688, 828, 197), (981, 1144, 181)]   # (lane 6) GL's three flags at field 1150: x0, x1, foot y (px of 1920x1080)
UNLIT_PASS = 7       # (phase 1h lane 6) the object index of the game's fullbright objects (glare keeps them out of the bloom)
UNLIT_WHITE = 16.0   # their emission: the strength the view transform shows as the game's white
UNLIT_BLOOM = '3.0'   # the light their bloom is taken from (a halo, not the whole frame fogged)


def mesh_parts(o):
    """an object's connected parts (faces joined through shared vertex positions, as the dump's unwelded triangles join): lists of
    polygon indices"""
    me, M = o.data, o.matrix_world
    par = {}
    def root(a):
        while par.setdefault(a, a) != a:
            par[a] = par[par[a]]
            a = par[a]
        return a
    key = lambda i: tuple(round(x, 3) for x in (M @ me.vertices[i].co))
    for p in me.polygons:
        ks = [key(i) for i in p.vertices]
        for k_ in ks[1:]:
            par[root(k_)] = root(ks[0])
    parts = {}
    for p in me.polygons:
        parts.setdefault(root(key(p.vertices[0])), []).append(p.index)
    return list(parts.values())


def game_material(name, im):
    """(phase 1g) a game object as the game draws it: the texels as they are (unlit), cut out by their alpha; both sides"""
    m = bpy.data.materials.get(name)
    if m:
        return m
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    for nd in list(nt.nodes):
        if nd.type != 'OUTPUT_MATERIAL':
            nt.nodes.remove(nd)
    out = next(nd for nd in nt.nodes if nd.type == 'OUTPUT_MATERIAL')
    ti = nt.nodes.new('ShaderNodeTexImage')
    ti.image = im
    # (phase 1h lane 5: the start flags' checker is filtered as the game filters it (its material: bilerp), soft-edged checks, never
    # nearest-texel blocks)
    ti.interpolation = 'Linear' if name.endswith('5c07b56ad05c8a36') else 'Closest'
    a = np.empty(len(im.pixels), np.float32)
    im.pixels.foreach_get(a)
    al = a[3::4]
    binary = bool(((al > 0.02) & (al < 0.98)).mean() < 0.02)
    em = nt.nodes.new('ShaderNodeEmission')
    if name.endswith('5c07b56ad05c8a36'):
        # (phase 1h lane 6: the game draws the flags fullbright -- its whites near 250 at field 1150, its blacks black -- not lit
        # by the scene and not shaded by their folds: the texels as light at UNLIT_WHITE, the emission that the view transform
        # shows as the game's white (GL 1150's flag boxes: p75 244; ours at 12: 229 with the bloom held off them); kept out of the bloom (glare))
        nt.links.new(ti.outputs['Color'], em.inputs['Color'])
        em.inputs['Strength'].default_value = UNLIT_WHITE
    else:
        nt.links.new(ti.outputs['Color'], em.inputs['Color'])
    tr = nt.nodes.new('ShaderNodeBsdfTransparent')
    mix = nt.nodes.new('ShaderNodeMixShader')
    if binary:
        gt = nt.nodes.new('ShaderNodeMath')
        gt.operation = 'GREATER_THAN'
        gt.inputs[1].default_value = 0.5
        nt.links.new(ti.outputs['Alpha'], gt.inputs[0])
        nt.links.new(gt.outputs[0], mix.inputs[0])
    else:
        nt.links.new(ti.outputs['Alpha'], mix.inputs[0])
    nt.links.new(tr.outputs[0], mix.inputs[1])
    nt.links.new(em.outputs[0], mix.inputs[2])
    nt.links.new(mix.outputs[0], out.inputs['Surface'])
    return m


def additive_material(name, im, spec):
    """an additive game object: its texels' alpha in its colour as light over a fully transparent surface, both sides"""
    strength, tint = spec
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    for nd in list(nt.nodes):
        if nd.type != 'OUTPUT_MATERIAL':
            nt.nodes.remove(nd)
    out = next(nd for nd in nt.nodes if nd.type == 'OUTPUT_MATERIAL')
    ti = nt.nodes.new('ShaderNodeTexImage')
    ti.image = im
    ti.interpolation = 'Linear'
    mul = nt.nodes.new('ShaderNodeMix'); mul.data_type = 'RGBA'; mul.blend_type = 'MULTIPLY'
    mul.inputs['Factor'].default_value = 1.0
    mul.inputs['A'].default_value = (*tint, 1.0)
    nt.links.new(ti.outputs['Alpha'], mul.inputs['B'])
    em = nt.nodes.new('ShaderNodeEmission')
    em.inputs['Strength'].default_value = strength
    nt.links.new(mul.outputs['Result'], em.inputs['Color'])
    tr = nt.nodes.new('ShaderNodeBsdfTransparent')
    # (phase 1h lane 8: the flame dims what is behind it by its alpha x ADDITIVE_OCCLUDE -- added onto the lit windows behind the
    # thrusters at 1150 the beam showed rows of white panes where GL's beam reads clean saturated green)
    occ = nt.nodes.new('ShaderNodeMath'); occ.operation = 'MULTIPLY_ADD'
    nt.links.new(ti.outputs['Alpha'], occ.inputs[0])
    occ.inputs[1].default_value = -ADDITIVE_OCCLUDE
    occ.inputs[2].default_value = 1.0
    nt.links.new(occ.outputs[0], tr.inputs['Color'])
    add = nt.nodes.new('ShaderNodeAddShader')
    nt.links.new(tr.outputs[0], add.inputs[0])
    nt.links.new(em.outputs[0], add.inputs[1])
    nt.links.new(add.outputs[0], out.inputs['Surface'])
    return m


def phase1b_buildings(sc, base_col, col, d):
    """phase 1b's buildings: every facade key of the stretch from its own spec (oneframe_facade2: oneframe_specs.STRUCT), the pieces
    that are not buildings as what they are (PROPS); each face built to its building's outside, its rooms inside it; the lamps'
    lights; the wash (as phase 1) on the buildings"""
    from mathutils.bvhtree import BVHTree
    import oneframe_facade2 as F2
    F2.SIGN_DIR = ART
    F2.TEX_DIR = TEX
    F2.PACK_DIR = PACK_TEX
    keys = set(F2.STRUCT) | set(F2.PROPS)
    # the chain-link fence, modelled (v2's perforated panel and its posts replaced)
    for ob in list(col.objects):
        if ob.get('n64_tex') == '%016x' % FENCE_KEY:
            bpy.data.objects.remove(ob)
    for src in [o for o in base_col.objects if o['n64_tex'] == '%016x' % FENCE_KEY]:
        chainlink_fence(src, col)
    added = append_stretch(base_col, keys)
    standin_ground(base_col, col, keys, d)
    far_skyline(base_col, col, d)
    chevron_retexture()
    venue_chevrons(base_col, col)
    F2.STREET_EYES[:] = [Vector(S.b(r2_to_game(json.load(open(f_))['eye']))) for f_ in sorted(glob.glob(os.path.join(HERE, 'oneframe_camera_f*.json')))]
    # (v2's facades and the props it built as facades: replaced)
    for ob in list(col.objects):
        if 'facade_kind' in ob.keys() and int(ob['n64_tex'], 16) in keys:
            bpy.data.objects.remove(ob)
    pieces = [o for o in base_col.objects if int(o['n64_tex'], 16) in F2.STRUCT]
    street = street_sides(base_col)
    outward = outward_faces(pieces, street)
    tris = []
    vlist = []
    tri_owner = []
    for o in base_col.objects:
        mw = o.matrix_world
        b = len(vlist)
        vlist += [mw @ v.co for v in o.data.vertices]
        tris += [tuple(b + vi for vi in p.vertices) for p in o.data.polygons]
        tri_owner += [o.name] * len(o.data.polygons)
    bvh = BVHTree.FromPolygons(vlist, tris)

    def room_ray(pts, dirn, maxd):
        best = maxd
        for q in pts:
            hit = bvh.ray_cast(q, dirn, maxd)
            if hit[0] is not None:
                best = min(best, hit[3])
        return best
    eye = camera()[0]
    mats_of = {}
    fac, props, lamps_ = [], [], []
    # (phase 1d: the original's doubled pieces -- a second copy of a piece in the same place, the same size (the game draws some
    # twice, some once per frame of a turn): one is built; and the cable car the "kiosk" keys make together, built as one object)
    seen, dup = {}, set()
    for src in sorted(base_col.objects, key=lambda o: (bool(o.get('stretch_only')), o.name)):
        key = int(src['n64_tex'], 16)
        if key not in keys or key in F2.CABLECAR:
            continue
        vs = [src.matrix_world @ v.co for v in src.data.vertices]
        c = sum(vs, Vector()) / len(vs)
        ext = max((v - c).length for v in vs)
        nn_ = sum(((src.matrix_world.to_3x3() @ p_.normal) * p_.area for p_ in src.data.polygons), Vector())
        nn_ = nn_.normalized() if nn_.length > 1e-6 else Vector((0, 0, 1))
        for c2, e2, n2 in seen.get(key, []):
            # (the same piece twice: the same place, size and facing -- a copy facing the other way is the piece's other side, kept)
            if (c - c2).length < 0.8 and abs(ext - e2) < 0.25 * max(ext, 1.0) and (nn_.dot(n2) > 0.9 or F2.PROPS.get(key) != 'banner'):
                dup.add(src.name)
                break
        else:
            seen.setdefault(key, []).append((c, ext, nn_))
    print('DUPLICATES skipped', len(dup), sorted(dup)[:40])
    # (phase 1d: the game objects -- common.is_game_object: pieces the venue's display lists do not draw (the cable car, the gondolas,
    # the start flags and their gantry heads, the coins, the countdown numeral, effects) -- are not rebuilt; the original's piece
    # stands, as the game draws it, in the drive's context frames (--stretch), and is left out of field 1429)
    gobj, gimg = set(), {}
    for src in base_col.objects:
        mw_ = src.matrix_world
        cs_ = []
        for p_ in src.data.polygons:
            vv = [S.game(tuple(mw_ @ src.data.vertices[i].co)) for i in p_.vertices]
            cs_.append([sum(v[k_] for v in vv) / len(vv) for k_ in range(3)])
        if cs_ and C.is_game_object(src['n64_tex'], cs_):
            gobj.add(src.name)
            src['game_object'] = 1
            src['stretch_only'] = 1
            # (as the original draws it: its own unlit material, the texels and their alpha cut, the image packed into the scene --
            # an image made in memory and not packed is lost when the scene is saved, and the piece rendered black)
            if src['n64_tex'] not in gimg:
                gimg[src['n64_tex']] = n64_image(d, int(src['n64_tex'], 16))[0]
                if gimg[src['n64_tex']] is not None:
                    gimg[src['n64_tex']].pack()
            im_ = gimg[src['n64_tex']]
            one_copy(src)
            if im_ is not None and int(src['n64_tex'], 16) not in ADDITIVE_OBJECTS:
                # (phase 1g: as the game blends it -- its texels unlit, their alpha cut out (an alpha of only 0 and 1: tested) or
                # blended, never an opaque card, never its alpha read as black)
                src.data.materials.clear()
                src.data.materials.append(game_material('of_go_' + src['n64_tex'], im_))
            if im_ is not None and int(src['n64_tex'], 16) in ADDITIVE_OBJECTS:
                # (phase 1e: the start rockets' thrusters, GREENFLAME -- the game draws them additively, light added to what is
                # behind: an emission of the texels' green over a fully transparent surface, never a dark shape)
                src.data.materials.clear()
                src.data.materials.append(additive_material('of_go_' + src['n64_tex'], im_, ADDITIVE_OBJECTS[int(src['n64_tex'], 16)]))
                for vis in ('visible_diffuse', 'visible_glossy', 'visible_transmission', 'visible_shadow', 'visible_volume_scatter'):
                    setattr(src, vis, False)   # (a sprite the game adds to the frame: seen, lighting nothing, casting nothing)
            src.hide_render = True
    # (phase 1h: a game object drawn twice -- the stretch's copy of a piece the frame already holds, in the same place at the same
    # size -- is drawn once: the doubled thrusters, coins and flags of the drive frames were both copies shown together)
    seen_go = {}
    for src in sorted([o for o in base_col.objects if o.name in gobj], key=lambda o: (o.name[21:22] == 's', o.name)):
        vs = [src.matrix_world @ v.co for v in src.data.vertices]
        if not vs:
            continue
        c = sum(vs, Vector()) / len(vs)
        ext = max((v - c).length for v in vs)
        if any((c - c2).length < max(0.3, 0.25 * ext) and abs(ext - e2) < 0.25 * max(ext, 0.5) for c2, e2 in seen_go.get(src['n64_tex'], [])):
            src['game_copy'] = 1
            continue
        seen_go.setdefault(src['n64_tex'], []).append((c, ext))
    # (phase 1h lane 5: the start flags (5c07) are the game's cloth animation: at each of the three flags the dump holds eight frames
    # of the hanging cloth (6 to 216 vertices, 0.6 to 5.5 m long), and the game draws one of them a field. Drawn together they read
    # as stiff stacked boards; each flag is drawn once, as its fully hung frame (the most triangles: the cloth's wave), the rest
    # copies)
    flag_at = {}
    for src in [o for o in base_col.objects if o.name in gobj and int(o['n64_tex'], 16) == FLAG_KEY]:
        vs = [src.matrix_world @ v.co for v in src.data.vertices]
        if not vs:
            continue
        c = sum(vs, Vector()) / len(vs)
        key_ = next((k_ for k_ in flag_at if (Vector((k_[0], k_[1])) - c.xy).length < 2.0), (c.x, c.y))
        flag_at.setdefault(key_, []).append(src)
    # (phase 1h lane 6: a dumped frame can itself hold several cloth frames merged -- s107 holds 3 copies of the 18-triangle cloth,
    # s114 4, s115 2 -- which drew as a doubled strip and a box with side faces. Every frame is a whole flag (2 to 18 triangles: the
    # same cloth, coarser or finer, in another swing). Each flag is now ONE cloth surface: of its single cloths (at most 18 faces;
    # s119's 36-face part is two layers joined at an edge), the fully hung one -- the longest -- its coincident faces once (the
    # flags' screen boxes against GL at field 1150, FLAG_GL_1150, only tell which flag a cloth belongs to)
    cam50 = json.load(open(os.path.join(HERE, 'oneframe_camera_f1150.json')))
    e50 = Vector(S.b(r2_to_game(cam50['eye'])))
    f50 = Vector((cam50['forward'][0], -cam50['forward'][2], cam50['forward'][1])).normalized()
    u50 = Vector((cam50['up'][0], -cam50['up'][2], cam50['up'][1])).normalized()
    r50 = f50.cross(u50).normalized(); u50 = r50.cross(f50).normalized()
    t50 = math.tan(cam50['fovY'] / 2)

    def px50(p):
        d = p - e50
        z = d.dot(f50)
        return (0.5 + d.dot(r50) / (z * t50 * 16 / 9) / 2) * 1920, (0.5 - d.dot(u50) / (z * t50) / 2) * 1080
    drawn = []
    for grp in flag_at.values():
        cands = []
        for o in grp:
            for cp in mesh_parts(o):
                if len(cp) < 2:
                    continue
                q = [px50(o.matrix_world @ o.data.vertices[i].co) for pi in cp for i in o.data.polygons[pi].vertices]
                bx = (min(x for x, _ in q), max(x for x, _ in q), max(y for _, y in q))
                g = min(FLAG_GL_1150, key=lambda gb: abs((bx[0] + bx[1]) / 2 - (gb[0] + gb[1]) / 2))
                cands.append((sum((u - v) ** 2 for u, v in zip(bx, g)) ** 0.5, o, cp))
        best = None
        if cands:
            nf = lambda c: len(set(tuple(sorted(tuple(round(x, 3) for x in (c[1].matrix_world @ c[1].data.vertices[i].co)) for i in c[1].data.polygons[pi].vertices)) for pi in c[2]))
            one = [c for c in cands if nf(c) <= 18] or cands   # (one cloth: s119's 36-triangle part is two layers joined at an edge)
            def drop(c):   # (how far the cloth hangs: its length in 3D)
                vs = [c[1].matrix_world @ c[1].data.vertices[i].co for pi in c[2] for i in c[1].data.polygons[pi].vertices]
                return round((Vector([max(v[j] for v in vs) for j in range(3)]) - Vector([min(v[j] for v in vs) for j in range(3)])).length, 1)
            _, o, cp = max(one, key=lambda c: (drop(c), nf(c), -c[0]))
            best = (0, o, set(cp))
        if best is None:
            keep, part = max(grp, key=lambda o: (len(o.data.polygons), o.name)), None
        else:
            _, keep, part = best
        if part is not None:
            me = keep.data.copy()
            keep.data = me
            bm = bmesh.new(); bm.from_mesh(me); bm.faces.ensure_lookup_table()
            seen, gone = set(), []
            for f_ in bm.faces:
                sig = tuple(sorted(tuple(round(x, 3) for x in v.co) for v in f_.verts))
                if f_.index not in part or sig in seen:
                    gone.append(f_)
                else:
                    seen.add(sig)
            bmesh.ops.delete(bm, geom=gone, context='FACES')
            bm.to_mesh(me); bm.free()
            keep.pass_index = UNLIT_PASS
        for p_ in keep.data.polygons:
            p_.use_smooth = True
        for o in grp:
            if o is keep:
                o.pop('game_copy', None)
            else:
                o['game_copy'] = 1
        drawn.append('%s:%d' % (keep.name[-4:], len(keep.data.polygons)))
    print('GAME OBJECT start flags', len(flag_at), 'drawn as', sorted(drawn))
    print('GAME OBJECT copies drawn once', sum(1 for o in base_col.objects if o.get('game_copy')))
    # (phase 1h: the start lights -- venue geometry the game draws as it is, its texels in its own blend, never rebuilt: the original's
    # piece with the game's material, in every frame)
    for src in base_col.objects:
        if int(src['n64_tex'], 16) in GAME_DRAWN and src.name not in gobj:
            if src['n64_tex'] not in gimg:
                gimg[src['n64_tex']] = n64_image(d, int(src['n64_tex'], 16))[0]
                if gimg[src['n64_tex']] is not None:
                    gimg[src['n64_tex']].pack()
            one_copy(src)
            if gimg[src['n64_tex']] is not None:
                src.data.materials.clear()
                src.data.materials.append(game_material('of_go_' + src['n64_tex'], gimg[src['n64_tex']]))
            src['game_drawn'] = 1
            src.hide_render = bool(src.get('stretch_only'))
            gobj.add(src.name)
    nl_ = 0
    for o in bpy.data.objects:
        if o.type == 'MESH' and o.name.startswith('of_lamp_'):
            o.hide_render = True
            nl_ += 1
    print('GAME LAMPS sprites drawn', sum(1 for n in gobj if n[4:20] == '%016x' % LAMP_SPRITE), 'v2 lamp meshes hidden', nl_)
    print('GAME OBJECTS left to the game', len(gobj), sorted({n[4:20] for n in gobj}))
    cc_src = [o for o in base_col.objects if int(o['n64_tex'], 16) in F2.CABLECAR and o.name not in gobj]
    if cc_src:
        texs = {k: tex_array(d, k) for k in F2.CABLECAR}
        me = F2.cablecar('of_cablecar', cc_src, texs)
        ob = bpy.data.objects.new('of_cablecar', me)
        rep = max(cc_src, key=lambda o: len(o.data.vertices))
        for t in ('n64_tex', 'n64_piece', 'n64_seg'):
            ob[t] = rep[t]
        ob['replaces'] = rep.name
        ob['replaces_all'] = ','.join(o.name for o in cc_src)
        ob['facade_kind'] = 'prop_cablecar'
        if all(o.get('stretch_only') for o in cc_src):
            ob['stretch_only'] = 1
            ob.hide_render = True
        col.objects.link(ob)
        props.append(ob)
    roles = structure_roles(base_col, [(o, int(o['n64_tex'], 16)) for o in sorted(base_col.objects, key=lambda o: o.name)
                                       if int(o['n64_tex'], 16) in keys and int(o['n64_tex'], 16) not in F2.CABLECAR
                                       and o.name not in dup and (o.name not in gobj or o.get('game_drawn'))], tri_owner, bvh)
    signs_on_buildings(base_col, keys, dup, gobj)
    for src in sorted(base_col.objects, key=lambda o: o.name):
        key = int(src['n64_tex'], 16)
        if key not in keys or key in F2.CABLECAR or src.name in dup or src.name in gobj:
            continue
        tex, ltex = pack_tex(d, key) if key in F2.STRUCT else (tex_array(d, key), None)
        seed = zlib.crc32(src.name.encode()) & 0xffff
        extra = {'stretch_only': 1} if src.get('stretch_only') else {}
        if key in F2.STRUCT:
            if key not in mats_of:
                mats_of[key] = F2.struct_materials('%016x' % key, tex, F2.STRUCT[key], pbr, ART, TEX)[:2]
            mats, kind = mats_of[key]
            res = F2.build('of_' + src.name, src, key, tex, eye, mats, seed=seed, street=street.get(src.name),
                           outward=outward.get(src.name), room_ray=room_ray, roles=roles.get(src.name), lit_tex=ltex)
            if res:
                ns = [Vector(v) for v in (outward.get(src.name) or []) if v is not None]
                on = sum(ns, Vector()) if ns else Vector()
                ob = tagged('of_' + src.name, res[0], None, src, col, dict({'facade_kind': kind, 'windows': res[1], 'out_n': list(on.normalized()) if on.length > 1e-6 else []}, **extra))
                fac.append(ob)
                for lt in res[2]:
                    lamps_.append((lt, src, extra))
        else:
            kind = F2.PROPS[key]
            me, mods, k2 = F2.prop('of_' + src.name, src, key, kind, tex, pbr, ART, eye)
            ob = bpy.data.objects.new(me.name, me)
            if k2 == 'brickwall':   # (stood up off its piece: the crops frame the wall, from its face's side)
                big = max(me.polygons, key=lambda p_: p_.area)
                ob['crop_whole'] = 1
                ob['out_n'] = list(big.normal)
            for t in ('n64_tex', 'n64_piece', 'n64_seg'):
                ob[t] = src[t]
            ob['replaces'] = src.name
            ob['facade_kind'] = 'prop_' + k2
            for k_, v_ in extra.items():
                ob[k_] = v_
            col.objects.link(ob)
            for mt, kw in mods:
                m = ob.modifiers.new(mt.lower(), mt)
                for a, v in kw.items():
                    setattr(m, a, v)
            props.append(ob)
        if extra:   # (the stretch's pieces v2's scene lacks: shown only with --stretch)
            for o in (fac[-1:] if key in F2.STRUCT else props[-1:]):
                o.hide_render = True
    # (phase 1h) no regressions: the structures the previous phase's audit graded worse than the phase before it -- their builds
    # from that phase's scene, as they were, then fixed forward here with everything else (clip, leftovers, road)
    fac, props = restore_builds(fac, props, col)
    # (phase 1g) each building owns the space behind its own facades: what of a rebuilt structure or prop passes behind another
    # building's original face is cut away there (tools/rebuild/clip_lots.py)
    import clip_lots
    clip_lots.clip(fac + props, lot_owners(base_col), mains=main_faces(), structs={o.name for o in fac})
    clip_lots.clear_road(fac + props, [o for o in base_col.objects if ROLE_PIECE.get(o.name, ROLE.get(int(o['n64_tex'], 16))) == 'road'])
    # (phase 1h) a structure's wall below the street round it (the original's buried face corners) cut off
    clip_lots.trim_buried(fac, os.path.join(OUT, 'structures.json'))
    # (phase 1h) what the clip left of a structure that nothing holds up -- a cut-off bay, frame or panel -- is removed
    clip_lots.prune_floating(fac + props, os.path.join(OUT, 'structures.json'))
    # (phase 1h lane 4) what still floats whole: its own walls carried down to the surface under it (no plinths), or a mounted
    # piece seated on the structure beside it
    clip_lots.carry_down(fac + props, os.path.join(OUT, 'structures.json'))
    # (phase 1h lane 4) what still passes through a neighbour: the lesser side cut where it crosses, its loose end pruned
    clip_lots.resolve_overlaps(fac + props, os.path.join(OUT, 'structures.json'))
    for lt, src, extra in lamps_:
        ld = bpy.data.lights.new('of_fac1b_lamp_%s' % src.name, 'SPOT' if lt['down'] else 'POINT')
        ld.energy = lt['power']
        ld.color = (1.0, 0.78, 0.5)
        ld.shadow_soft_size = 0.08
        if lt['down']:
            ld.spot_size = math.radians(110)
            ld.spot_blend = 0.6
        lo = bpy.data.objects.new(ld.name, ld)
        lo.location = Vector(lt['at'])
        if lt['down']:
            nn = Vector(lt['n'])
            lo.rotation_euler = (Vector((0, 0, -1)) * 0.85 - nn * 0.5).normalized().to_track_quat('-Z', 'Y').to_euler()
        for t in ('n64_tex', 'n64_piece', 'n64_seg'):
            lo[t] = src[t]
        lo['replaces'] = src.name
        for k_, v_ in extra.items():
            lo[k_] = v_
        lo.hide_render = bool(extra)
        col.objects.link(lo)
    print('BUILDINGS 1b:', len(fac), 'building pieces of', len(mats_of), 'buildings;', len(props), 'props;', len(lamps_), 'lamps')
    # the wash (as phase 1): each street lamp within reach of a building piece lights it a little, sideways
    rc = bpy.data.collections.new('of_facade_receivers_1b')
    for o in fac:
        rc.objects.link(o)
    lamps = [o for o in bpy.data.objects if o.type == 'LIGHT' and o.name.startswith('of_lamp_flood_')]
    k = float(opt('--wash', '2.0'))
    reach = float(opt('--wash-reach', '45'))
    nl = nskip = 0
    for o in fac:
        vs = [o.matrix_world @ v.co for v in o.data.vertices]
        c = sum(vs, Vector()) / len(vs)
        on = Vector(o['out_n']) if o.get('out_n') else None
        for lp in lamps:
            dv = c - lp.location
            dh = Vector((dv.x, dv.y, 0)).length
            if dh > reach:
                continue
            # (a wash from the street side only, and as strong as the face's nearest part allows: a lamp close by one end of a
            # face, or behind it, would put a hot spot on it -- phase 1's spot on the side faces)
            if on is not None and (lp.location - c).dot(on) < 1.0:
                nskip += 1
                continue
            dmin = min(Vector(((v - lp.location).x, (v - lp.location).y, 0)).length for v in vs[::7])
            ld = bpy.data.lights.new(f'of_facade_wash_{nl:03d}', 'SPOT')
            ld.energy = lp.data.energy * k * min(6.0, max(0.05, (max(dmin, 1.0) / 15.0) ** 2)) * min(1.0, (dmin / max(dh, 1e-3)) ** 0.5 * 1.5)
            ld.color = lp.data.color
            ld.spot_size = math.radians(80)
            ld.spot_blend = 1.0
            ld.shadow_soft_size = 1.5
            lo = bpy.data.objects.new(ld.name, ld)
            lo.location = lp.location
            lo.rotation_euler = dv.normalized().to_track_quat('-Z', 'Y').to_euler()
            lo.light_linking.receiver_collection = rc
            lo.visible_glossy = False
            for t in ('n64_tex', 'n64_piece', 'n64_seg', 'replaces'):
                lo[t] = o[t]
            col.objects.link(lo)
            nl += 1
    print('WASH', nl, 'lamp washes on', len(fac), 'building pieces (%d skipped: the lamp behind the face or at its edge)' % nskip)
    bpy.context.scene.cycles.transparent_max_bounces = 64   # (phase 1h: as phase1's save; the thrusters' black band)
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, 'remaster.blend'))


RESTORE_FROM = opt('--restore-from', '')   # (phase 1h) the earlier phase's remaster.blend
RESTORE_LIST = opt('--restore-list', '')   # its structure ids, one per line (# comments)


def restore_builds(fac, props, col):
    """(phase 1h) each structure on --restore-list: its built objects replaced by the same structure's objects from --restore-from
    (the phase whose build its audit graded better), tagged restored_from; banners and game objects are never restored (they are
    rebuilt on their hosts / left to the game). Returns (fac, props)."""
    if not RESTORE_FROM or not RESTORE_LIST:
        return fac, props
    ids = {ln.split('#')[0].strip() for ln in open(RESTORE_LIST) if ln.split('#')[0].strip()}
    sj = json.load(open(os.path.join(OUT, 'structures.json')))['buildings']
    pieces = {p: s['id'] for s in sj if s['id'] in ids for p in s['pieces']}

    def owned(o):
        names = [n for n in (o.get('replaces_all') or o.get('replaces') or '').split(',') if n]
        return any(n in pieces for n in names)
    with bpy.data.libraries.load(RESTORE_FROM, link=False) as (src, dst):
        dst.objects = [n for n in src.objects if n.startswith('of_n64_')]
    old = {}
    for o in dst.objects:
        if o is None:
            continue
        fk = str(o.get('facade_kind', ''))
        if o.type == 'MESH' and fk and not fk.startswith('prop_banner') and not o.get('game_object') and owned(o):
            old[o.get('replaces')] = o
        else:
            bpy.data.objects.remove(o)
    n = 0
    out = []
    for lst in (fac, props):
        keep = []
        for o in lst:
            r = o.get('replaces')
            if r in old and owned(o):
                no = old.pop(r)
                nm = o.name
                hide = o.hide_render
                for k_ in ('stretch_only',):
                    if o.get(k_):
                        no[k_] = o[k_]
                bpy.data.objects.remove(o)
                no.name = nm
                no.hide_render = hide
                no['restored_from'] = os.path.basename(os.path.dirname(RESTORE_FROM))
                col.objects.link(no)
                keep.append(no)
                n += 1
            else:
                keep.append(o)
        out.append(keep)
    for o in old.values():   # (built in the earlier phase, not now: its build restored too)
        if o.get('replaces') in bpy.data.objects:
            o['restored_from'] = os.path.basename(os.path.dirname(RESTORE_FROM))
            col.objects.link(o)
            (out[0] if not str(o.get('facade_kind')).startswith('prop_') else out[1]).append(o)
            n += 1
        else:
            bpy.data.objects.remove(o)
    # (phase 1h: a restored build takes this build's materials of the same name -- its geometry is the earlier phase's, its colours
    # are this phase's (7e86 drawn in GL's teal, 8b83 at its texels' navy), not the earlier phase's copies, imported as NAME.001)
    nm_ = 0
    for lst in out:
        for o in lst:
            if not o.get('restored_from') or o.type != 'MESH':
                continue
            for sl in o.material_slots:
                m_ = sl.material
                if m_ is None:
                    continue
                base, _, suf = m_.name.rpartition('.')
                if base and suf.isdigit() and base in bpy.data.materials:
                    sl.material = bpy.data.materials[base]
                    nm_ += 1
    print('RESTORED', n, 'objects of', len(ids), 'structures from', RESTORE_FROM, '; material slots on this build\'s materials:', nm_)
    return out[0], out[1]


def main_faces():
    """(phase 1g) each piece's main-facade faces' outward normals (OUT/structures.json)"""
    sj = json.load(open(os.path.join(OUT, 'structures.json')))['buildings']
    out = {}
    for s in sj:
        for f in s['faces']:
            if f[3] == 'main facade':
                out.setdefault(f[0], []).append(f[5])
    return out


def one_copy(src):
    """(phase 1g) a game object once: the capture holds a moving or spinning object in several states at once (the cable car's
    boards three times, the coins' discs crossed, the pods' skirts stacked, the gondola's panels doubled) -- the game draws one.
    The piece's loose parts that are copies of one another (the same triangles, the same uv, the same shape: a part moved or turned)
    are kept once, the first. Prints what it dropped."""
    me = src.data
    bm = bmesh.new()
    bm.from_mesh(me)
    uvl = bm.loops.layers.uv.active
    seen_f = set()
    parts = []
    for f in bm.faces:
        if f.index in seen_f:
            continue
        stack, comp = [f], []
        seen_f.add(f.index)
        while stack:
            g = stack.pop()
            comp.append(g)
            for e in g.edges:
                for h in e.link_faces:
                    if h.index not in seen_f:
                        seen_f.add(h.index)
                        stack.append(h)
        parts.append(comp)
    sig_of = {}
    dead = []
    for comp in parts:
        uvs = sorted((round(l[uvl].uv[0], 3), round(l[uvl].uv[1], 3)) for g in comp for l in g.loops) if uvl else []
        el = sorted(round(e.calc_length(), 2) for e in {e for g in comp for e in g.edges})
        sig = (len(comp), tuple(uvs), tuple(el))
        vs_ = [v.co for g in comp for v in g.verts]
        c_ = sum(vs_, Vector()) / len(vs_)
        ext_ = max((v - c_).length for v in vs_)
        # (a copy within its own size of the kept one: another state of it; identical parts elsewhere -- a row of flags -- stay)
        if any((c_ - c2).length < max(0.5, 1.6 * ext_) for c2 in sig_of.get(sig, [])):
            dead += comp
        else:
            sig_of.setdefault(sig, []).append(c_)
    if dead:
        bmesh.ops.delete(bm, geom=dead, context='FACES')
        bm.to_mesh(me)
        me.update()
        print('ONE COPY', src.name, 'dropped', len(dead), 'of', len(me.polygons) + len(dead), 'faces')
    bm.free()


def lot_owners(base_col):
    """(phase 1g) each built object's source pieces and their structure (OUT/structures.json, structures.py): {built name: [(piece,
    structure id)]}; a piece no structure holds is its own"""
    sj = json.load(open(os.path.join(OUT, 'structures.json')))['buildings']
    sid_of = {p: s['id'] for s in sj for p in s['pieces']}
    out = {}
    for ob in bpy.data.objects:
        if not ob.get('facade_kind') or ob.get('game_object'):
            continue
        names = [n for n in (ob.get('replaces_all') or ob.get('replaces') or '').split(',') if n]
        srcs = [(base_col.objects[n], sid_of.get(n, 'P:' + n)) for n in names if n in base_col.objects]
        if srcs:
            out[ob.name] = srcs
    return out


def signs_on_buildings(base_col, keys, dup, gobj):
    """(phase 1g) each banner, sign or mural piece standing on a building's street storey: parallel to one of the building's faces
    (within 32 degrees), within 1.6 m of its plane, over its width, its foot within 3 m of the face's foot -> F2.SIGN_BANDS, F2.BANNER_FLUSH
    (oneframe_facade2.build keeps that storey for the sign; the banner is laid on the face)"""
    import oneframe_facade2 as F2
    F2.SIGN_BANDS.clear()
    F2.BANNER_FLUSH.clear()
    blds, faces = [], {}
    for o in base_col.objects:
        k = int(o['n64_tex'], 16)
        if k in keys and k in F2.STRUCT and k not in F2.CABLECAR and o.name not in dup and o.name not in gobj:
            blds.append(o)
    for o in base_col.objects:
        k = int(o['n64_tex'], 16)
        if k not in keys or F2.PROPS.get(k) != 'banner' or k in (0x5c07b56ad05c8a36, 0x75be46f09e35ba2e) or o.name in dup or o.name in gobj:
            continue
        mw = o.matrix_world
        vs = [mw @ v.co for v in o.data.vertices]
        if not o.data.polygons or all(abs(p.normal.z) > 0.7 for p in o.data.polygons):
            continue
        big = max(o.data.polygons, key=lambda p: p.area)
        nb = (mw.to_3x3() @ big.normal).normalized()
        c = sum(vs, Vector()) / len(vs)
        zb = min(v.z for v in vs)
        best, hits = None, []
        for b in blds:
            if b.name not in faces:
                faces[b.name] = F2.face_groups2(b)
            bm = b.matrix_world
            for g in faces[b.name]:
                n = (bm.to_3x3() @ g['n']).normalized()
                if abs(n.z) > 0.7 or abs(n.dot(nb)) < 0.95:
                    continue
                O = bm @ g['O']
                dist = abs((c - O).dot(n))
                if dist > 1.6:
                    continue
                pts = [bm @ (g['O'] + g['T'] * u + g['B'] * v) for u, v in g['uv']]
                zf = min(p_.z for p_ in pts)
                if zb > zf + 3.0:
                    continue
                ax = Vector((-n.y, n.x, 0)).normalized()
                pu = [p_.dot(ax) for p_ in pts]
                bu = [v.dot(ax) for v in vs]
                ov = min(max(pu), max(bu)) - max(min(pu), min(bu))
                if ov < min(1.0, 0.5 * (max(pu) - min(pu))):
                    continue
                hits.append((b, min(pu), max(pu)))
                if best is None or dist < best[0]:
                    best = (dist, b, O, n, ax)
        if best is None:
            continue
        _, b, O, n, ax = best
        # (a banner across several houses' street storeys: each of them keeps that storey; the banner stays over their faces only)
        pu0 = min(h[1] for h in hits)
        pu1 = max(h[2] for h in hits)
        n_out = n if (c - O).dot(n) > 0.005 else -n if (c - O).dot(n) < -0.005 else n
        for h in hits:
            F2.SIGN_BANDS.setdefault(h[0].name, []).append(vs)
        F2.BANNER_FLUSH[o.name] = (O, n_out, ax, pu0, pu1)
    # (phase 1g) a banner on no building's face: on its barrier or wall -- the nearest surface of the venue's own pieces behind or in
    # front of it (within 1.2 m, facing it: a barrier, a retaining wall, the untextured side of a building), laid flush on it; on
    # none, its frame's posts stand down to the ground under it (never a board hanging in the air)
    from mathutils.bvhtree import BVHTree
    F2.BANNER_GROUND.clear()
    hv, hf = [], []
    # (the venue's own pieces, and v2's road, pavement, kerbs and stand-in ground that replace the original's in the scene)
    for o in [o_ for o_ in bpy.data.objects if o_.type == 'MESH' and o_.data and (o_.name in base_col.objects or (
            o_.name.startswith(('of_n64_', 'of_kerb_', 'of_standin_', 'of_tracks_')) and not o_.get('facade_kind')))]:
        k = int(o['n64_tex'], 16) if o.get('n64_tex') else -1
        if F2.PROPS.get(k) == 'banner' or o.name in gobj or o.name in dup:
            continue
        mw = o.matrix_world
        b0 = len(hv)
        hv += [mw @ v.co for v in o.data.vertices]
        hf += [tuple(b0 + i for i in p.vertices) for p in o.data.polygons]
    host = BVHTree.FromPolygons(hv, hf) if hf else None
    nflush = nground = npanel = nblade = 0
    F2.BANNER_PANEL.clear()
    F2.BANNER_BLADE.clear()
    HOST_REACH = 2.0   # m (phase 1h: was 1.25 -- the banners on the b380 / 8966 pylon stand 1.6 m off its piece)
    for o in base_col.objects:
        k = int(o['n64_tex'], 16)
        if (k not in keys or F2.PROPS.get(k) != 'banner' or k in (0x5c07b56ad05c8a36, 0x75be46f09e35ba2e) or o.name in dup
                or o.name in gobj or o.name in F2.BANNER_FLUSH or host is None or not o.data.polygons):
            continue
        if all(abs(p.normal.z) > 0.7 for p in o.data.polygons):
            continue
        mw = o.matrix_world
        vs = [mw @ v.co for v in o.data.vertices]
        zs = [v.z for v in vs]
        c = sum(vs, Vector()) / len(vs)
        # (phase 1h: each of the banner's planes on its own host -- a banner the original wraps round a corner (3827, d73e, 8363 on
        # the 1c99 / 8966 pylon) is two panels at a right angle, each flush on its own face; a host up to HOST_REACH away, parallel)
        groups = []
        for p_ in o.data.polygons:
            if p_.area < 1e-4 or abs(p_.normal.z) > 0.7:
                continue
            nw = (mw.to_3x3() @ p_.normal).normalized()
            nw = Vector((nw.x, nw.y, 0)).normalized()
            for g_ in groups:
                if abs(g_[0].dot(nw)) > 0.95:
                    g_[1].extend(mw @ o.data.vertices[i].co for i in p_.vertices)
                    break
            else:
                groups.append([nw, [mw @ o.data.vertices[i].co for i in p_.vertices]])
        entries = []
        for nb, gv in groups:
            ax = Vector((-nb.y, nb.x, 0)).normalized()
            gc = sum(gv, Vector()) / len(gv)
            bu = [v.dot(ax) for v in gv]
            gz = [v.z for v in gv]
            best = None
            for sgn in (1, -1):
                d_ = nb * sgn
                ds = []
                for fu in (0.15, 0.5, 0.85):
                    for fz in (0.25, 0.75):
                        q = gc + ax * ((min(bu) + (max(bu) - min(bu)) * fu) - gc.dot(ax)) + Vector((0, 0, (min(gz) + (max(gz) - min(gz)) * fz) - gc.z))
                        h = host.ray_cast(q - d_ * 0.05, d_, HOST_REACH)
                        if h[0] is not None and abs(h[1].dot(nb)) > 0.9:
                            ds.append((h[3], h[0], h[1]))
                if len(ds) >= 4:
                    dm = sorted(ds)[len(ds) // 2]
                    if best is None or dm[0] < best[0]:
                        best = (dm[0], dm[1], dm[2], sgn)
            if best is not None:
                _, hp, hn, sgn = best
                entries.append((hp, -nb * sgn, ax, min(bu) - 0.01, max(bu) + 0.01))
        if entries and len(entries) == len(groups):
            F2.BANNER_FLUSH[o.name] = entries[0] if len(entries) == 1 else entries
            nflush += 1
            continue
        if entries:
            print('BANNER partly hosted (%d of %d planes):' % (len(entries), len(groups)), o.name)
        # (phase 1h: a banner the original draws as a panel of its host's wall -- in the plane of a host piece it meets along an edge:
        # the print row under the chevron boards, the panels between the pylon's faces -- is that wall's panel: solid, standing on
        # the ground under it, its print on its face, no pipe frame)
        # (phase 1h: a blade sign -- its edge on a wall square to it (the 3827 / d73e / 8363 boards standing out from the 8966
        # tower's face, one over another): mounted on that wall by its edge, brackets into the wall, no posts)
        blade = []
        for v in vs:
            hn = host.find_nearest(v, 0.06)
            if hn[0] is not None and abs(hn[1].z) < 0.3 and all(abs(hn[1].dot(g_[0])) < 0.25 for g_ in groups):
                blade.append((v.copy(), Vector((hn[1].x, hn[1].y, 0)).normalized()))
        if len(blade) >= 2 and groups:
            F2.BANNER_BLADE[o.name] = {'edge': [b_[0] for b_ in blade], 'wall_n': blade[0][1]}
            nblade += 1
            continue
        touch = 0
        for v in vs:
            hn = host.find_nearest(v, 0.06)
            if hn[0] is not None and any(abs(hn[1].dot(g_[0])) > 0.95 for g_ in groups):
                touch += 1
        if touch >= 2 and groups:
            nb0 = groups[0][0]
            twin = any(o2 is not o and o2.name not in dup and int(o2['n64_tex'], 16) in keys and F2.PROPS.get(int(o2['n64_tex'], 16)) == 'banner'
                       and (sum((o2.matrix_world @ v2.co for v2 in o2.data.vertices), Vector()) / max(1, len(o2.data.vertices)) - c).length < 0.3
                       for o2 in base_col.objects)
            hg = host.ray_cast(Vector((c.x, c.y, min(zs) - 0.02)), Vector((0, 0, -1)), 3.0)
            F2.BANNER_PANEL[o.name] = {'ground': hg[0].z if hg[0] is not None else None, 'twin': twin}
            npanel += 1
            continue
        h = host.ray_cast(Vector((c.x, c.y, min(zs) - 0.02)), Vector((0, 0, -1)), 30.0)
        if h[0] is not None:
            F2.BANNER_GROUND[o.name] = h[0].z
            nground += 1
    print('BANNERS on their barrier or wall (phase 1g):', nflush, '; panels of their host wall (phase 1h):', npanel, '; blade signs on a wall (phase 1h):', nblade, '; on posts to the ground:', nground)
    print('SIGNS on buildings (phase 1g):', len(F2.BANNER_FLUSH), sorted((k[4:20] + k[20:], ) for k in F2.BANNER_FLUSH)[:30],
          '-> buildings', sorted(F2.SIGN_BANDS))


def small_prop(o):
    """a neighbour left out of another key's 3/4 view (phase 1f): a banner, or a prop under 15 m its longest way (signs, bollards,
    grilles, barriers) -- they crowded the views of the buildings beside them"""
    fk = str(o.get('facade_kind', ''))
    if not fk.startswith('prop_'):
        return False
    if 'banner' in fk:
        return True
    bb = [o.matrix_world @ Vector(q) for q in o.bound_box]
    return max(max(q[k] for q in bb) - min(q[k] for q in bb) for k in range(3)) < 15.0


def lowcam(vs, c, nrm, along, out=3.0):
    """a low camera along the fence: 7 m back along it, `out` m out on the side nrm gives, 1.2 m over its foot there"""
    a0 = (c - along * 7.0)
    near = [v for v in vs if abs((v - a0).dot(along)) < 3.0] or vs
    return Vector((a0.x, a0.y, min(v.z for v in near) + 1.2)) + nrm * out


def crops1b():
    """phase 1b's crops: for every facade key (--keys, else all the stretch's), one of its pieces (its largest wall): the original's
    piece, its texels flat; ours square-on by night (the scene's lights and the wash, and a weak fill from the camera so the dark
    walls' form reads); ours at three quarters (40 degrees round, a little from below as from the street) with its neighbours
    within 20 m, so its depth and its corners show. OUT/crops1b/<key>_{base,night,q34}.png"""
    import oneframe_facade2 as F2
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    d = np.load(DUMP, allow_pickle=True)
    keys = [int(k, 16) for k in opt('--keys', '').split(',') if k] or sorted(set(F2.STRUCT) | set(F2.PROPS) | {FENCE_KEY})
    od = os.path.join(OUT, 'crops1b')
    os.makedirs(od, exist_ok=True)
    base_col = bpy.data.collections['n64_base']
    new = [o for o in sc.objects if o.get('replaces') and o.type in ('MESH', 'CURVES')]
    by_src = {}
    for o in new:
        for r_ in ([o['replaces']] + [x for x in str(o.get('replaces_all', '')).split(',') if x and x != o['replaces']]):
            by_src.setdefault(r_, []).append(o)
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = int(opt('--threads', '4'))
    sc.cycles.use_denoising = True
    sc.render.use_persistent_data = False
    sc.render.resolution_x = sc.render.resolution_y = int(opt('--size', '640'))
    cam = sc.camera
    cam.data.clip_start, cam.data.clip_end = 0.1, 8000
    eye = camera()[0]
    meshes = [o for o in sc.objects if o.type in ('MESH', 'CURVES', 'EMPTY')]
    fill_d = bpy.data.lights.new('of_crop_fill', 'SUN')
    fill_d.energy = float(opt('--fill', '2.5'))
    fill_d.angle = math.radians(20)
    fill_d.color = (0.75, 0.82, 1.0)
    fill = bpy.data.objects.new('of_crop_fill', fill_d)
    sc.collection.objects.link(fill)
    sky = sc.world
    flat_w = bpy.data.worlds.new('of_crop_flat')
    flat_w.color = (0.08, 0.08, 0.09)
    MAINF = {}
    sp_ = os.path.join(OUT, 'structures.json')
    if os.path.exists(sp_):
        for b in json.load(open(sp_))['buildings']:
            for f in b['faces']:
                if f[3] == 'main facade':
                    MAINF.setdefault(f[1], []).append(f)
    for key in keys:
        k = '%016x' % key
        srcs = [o for o in base_col.objects if o['n64_tex'] == k]
        if not srcs:
            print('CROP no piece', k)
            continue
        def wall_area(o):
            return sum(p.area for p in o.data.polygons if abs(p.normal.z) < 0.5) * (0.5 if o.get('stretch_only') else 1.0) + 1e-6 * sum(p.area for p in o.data.polygons)
        src = max([o for o in srcs if o.name in by_src] or srcs, key=wall_area)   # (a piece something was built for)
        # (phase 1e: framed on the key's largest main facade (structures.json), not the piece's largest wall -- a side is plain now)
        mf = [(f[4], f[0], f[5]) for f in MAINF.get(k, []) if f[0] in by_src and bpy.data.objects.get(f[0])]
        if mf:
            src = bpy.data.objects[max(mf)[1]]
        mw = src.matrix_world
        vs = [mw @ v.co for v in src.data.vertices]
        c = sum(vs, Vector()) / len(vs)
        mine = by_src.get(src.name, [])
        on = Vector(mine[0]['out_n']) if mine and mine[0].get('out_n') else None
        if mf:
            on = Vector(max(mf)[2])
        polys = sorted(src.data.polygons, key=lambda p_: -p_.area)
        flatp = abs((mw.to_3x3() @ polys[0].normal).normalized().z) > 0.7
        grp = [o for o in mine if o.get('replaces_all') or o.get('crop_whole')]
        if grp:   # (phase 1d: an object built for several pieces (the cable car) or standing other than its piece lies (the brick
            # wall stood up): framed on itself, from its own side)
            vs = [o.matrix_world @ Vector(q) for o in grp for q in o.bound_box]
            c = sum(vs, Vector()) / len(vs)
            flatp = False
            if on is None:
                bb = [o.matrix_world @ Vector(q) for o in grp for q in o.bound_box]
                dx = max(q.x for q in bb) - min(q.x for q in bb)
                dy = max(q.y for q in bb) - min(q.y for q in bb)
                on = Vector((0, 1, 0)) if dx > dy else Vector((1, 0, 0))
                if on.dot(eye - c) < 0:
                    on = -on
        if on is None or on.length < 0.5:
            n0 = (mw.to_3x3() @ polys[0].normal).normalized()
            on = sum(((mw.to_3x3() @ p_.normal).normalized() * p_.area for p_ in polys if (mw.to_3x3() @ p_.normal).normalized().dot(n0) > 0.9), Vector())
            on = on.normalized() if on.length > 1e-6 else Vector((1, 0, 0))
            if on.dot(eye - c) < 0:
                on = -on
        if flatp:   # (ground: from above, at a slant)
            nrm = Vector((on.x, on.y, 0)).normalized() if Vector((on.x, on.y, 0)).length > 1e-3 else Vector((1, 0, 0))
            nrm = (nrm + Vector((0, 0, 1.6))).normalized()
        else:
            nrm = Vector((on.x, on.y, 0)).normalized()
        right = Vector((0, 0, 1)).cross(nrm).normalized() if abs(nrm.z) < 0.99 else Vector((1, 0, 0))
        upv = nrm.cross(right)
        ext = max(max(abs((v - c).dot(right)) for v in vs), max(abs((v - c).dot(upv)) for v in vs), 0.6)
        fov_ = math.radians(40)
        dist = ext / math.tan(fov_ / 2) * 1.15 + 1.5
        cam.data.sensor_fit = 'VERTICAL'
        cam.data.angle_y = fov_

        def shoot(tag, show, pos, look, samples, flat=False):
            for o in meshes:
                o.hide_render = o.name not in show
            z = (pos - look).normalized()
            x = Vector((0, 0, 1)).cross(z).normalized() if abs(z.z) < 0.99 else Vector((1, 0, 0))
            y = z.cross(x)
            cam.matrix_world = Matrix.Translation(pos) @ Matrix((x, y, z)).transposed().to_4x4()
            # (phase 1g: the chain link's wires are thinner than a pixel from most of these cameras -- the denoiser smeared them into
            # a milky sheet; the fence's shots are rendered at more samples, undenoised, as field 1429 reads it: see-through wire)
            sc.cycles.use_denoising = key != FENCE_KEY
            sc.cycles.samples = samples if key != FENCE_KEY else max(samples, 256)
            sc.render.filepath = os.path.join(od, f'{k}_{tag}.png')
            if flat:
                sc.world = flat_w
                sc.view_settings.view_transform = 'Standard'
                sc.view_settings.look = 'None'
                sc.view_settings.exposure = 0
                sc.cycles.max_bounces = 0
                fill.hide_render = True
                lights_on = [o for o in sc.objects if o.type == 'LIGHT' and not o.hide_render]
                for o in lights_on:
                    o.hide_render = True
            else:
                sc.world = sky
                sc.view_settings.view_transform = 'AgX'
                try:
                    sc.view_settings.look = 'AgX - Punchy'
                except TypeError:
                    pass
                sc.view_settings.exposure = 0.3
                sc.cycles.max_bounces = 6
                fill.hide_render = False
                fill.matrix_world = Matrix.Translation(pos) @ ((look - pos).normalized() - Vector((0, 0, 0.3))).normalized().to_track_quat('-Z', 'Y').to_matrix().to_4x4()
                lights_on = []
            bpy.ops.render.render(write_still=True)
            for o in lights_on:
                o.hide_render = False
        # the original's piece, its texels flat
        im, _, _ = n64_image(d, key)
        for m in src.data.materials:
            if m and m.node_tree:
                for nd in m.node_tree.nodes:
                    if nd.type == 'TEX_IMAGE' and im:
                        nd.image = im
        src.hide_render = False
        shoot('base', {src.name}, c + nrm * dist, c, 4, flat=True)
        src.hide_render = True
        show = {o.name for o in mine}
        if not mine and (src.get('game_object') or src.get('game_drawn')):   # (phase 1d: a game object -- left to the game: its own piece, as it draws it)
            show = {o.name for o in srcs if (o.get('game_object') or o.get('game_drawn')) and not o.get('game_copy')} if len(srcs) < 40 else {src.name}
            for o in srcs:
                o.hide_render = o.name not in show
        shoot('night', show, c + nrm * dist, c, int(opt('--samples', '48')))
        near = {o.name for o in new if o.get('facade_kind') and o.type == 'MESH' and (Vector(o.bound_box[0]).lerp(Vector(o.bound_box[6]), 0.5) - c).length < 20
                and not small_prop(o)}
        a = math.radians(40)
        hz = Vector((nrm.x, nrm.y, 0)).normalized() if not flatp else nrm
        rot = Matrix.Rotation(a, 3, 'Z')
        p34 = c + (rot @ hz) * dist * 0.95 - Vector((0, 0, ext * 0.25 if not flatp else 0))
        # (phase 1d: the 3/4 camera clear of its neighbours -- a neighbour whose box holds the camera or crosses its line of sight to
        # the piece is left out of that view, so the view is never from inside another piece)
        def blocks(o):
            if o.name in show:
                return False
            bb = [o.matrix_world @ Vector(q) for q in o.bound_box]
            lo_ = Vector((min(q.x for q in bb), min(q.y for q in bb), min(q.z for q in bb))) - Vector((0.3, 0.3, 0.3))
            hi_ = Vector((max(q.x for q in bb), max(q.y for q in bb), max(q.z for q in bb))) + Vector((0.3, 0.3, 0.3))
            for i_ in range(0, 19):
                q = p34.lerp(c, i_ / 20)
                if all(lo_[k_] <= q[k_] <= hi_[k_] for k_ in range(3)):
                    return True
            return False
        near = {nm for nm in near if not blocks(bpy.data.objects[nm])}
        shoot('q34', show | near, p34, c, int(opt('--samples', '48')))
        if key == FENCE_KEY:   # the chain-link close: square-on 4 m off at mid height, and low along it from the grass; in the whole
            # scene (the trees, the grass and the sky through the mesh), and the original's piece from the same cameras
            allv = {o.name for o in meshes if not o.get('stretch_only') and o.get('n64_tex') != k} | show
            along = Vector((-nrm.y, nrm.x, 0)).normalized()
            foot = min(vs, key=lambda v: (v - c).dot(along) ** 2 + v.z * 0.0)
            zc = c.z
            # (phase 1f: the low camera on the fence's lit side -- the side the drive passes it on, toward field 1429's camera, where
            # the lamp and the board light it -- 6 m out, low, looking along it as the drive sees it; phase 1e's looked at the side no
            # lamp lights)
            # (the drive's own line to it: on the way from the fence's middle to field 1429's eye, 14 m out, at the eye's height --
            # low, below the fence's top, the lamp and the board on this side)
            eye_ = camera()[0]
            to = eye_ - c
            lowpos = c + to.normalized() * min(14.0, to.length)
            lowpos.z = min(eye_.z, c.z)
            print('FENCE low camera on the lit side (toward field 1429\'s eye)', 'square-on side' if to.dot(nrm) >= 0 else 'opposite the square-on side')
            for tag, pos, look in (('close', c + nrm * 4.0, c),
                                   ('low', lowpos, c + Vector((0, 0, (c.z - min(v.z for v in vs)) * 0.2)))):
                sc.render.resolution_x, sc.render.resolution_y = 1280, 960
                cam.data.angle_y = math.radians(40)
                shoot(tag, allv | {o.name for o in mine}, pos, look, int(opt('--samples', '48')) * 2)
                src.hide_render = False
                shoot(tag + '_base', {src.name}, pos, look, 4, flat=True)
                src.hide_render = True
                sc.render.resolution_x = sc.render.resolution_y = int(opt('--size', '640'))
        print('CROP', k, src.name, 'size %.1f m' % (2 * ext), 'pieces', len(mine), 'near', len(near))


def structviews():
    """phase 1e: one 3/4 view per building (OUT/structures.json, tools/rebuild/structures.py): ours by night (the scene's lights and
    a weak fill from the camera, as the crops), 40 degrees round from its main facade and a little from below, its neighbours within
    25 m that do not stand between. OUT/structviews/<id>.png (the review puts each beside the original GL frame)"""
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    js = json.load(open(os.path.join(OUT, 'structures.json')))['buildings']
    only = opt('--only', '')
    if only:   # (a subset: --only B024,B026)
        js = [s for s in js if s['id'] in only.split(',')]
    od = os.path.join(OUT, 'structviews')
    os.makedirs(od, exist_ok=True)
    new = [o for o in sc.objects if o.get('replaces') and o.type in ('MESH', 'CURVES')]
    by_src = {}
    for o in new:
        for r_ in ([o['replaces']] + [x for x in str(o.get('replaces_all', '')).split(',') if x and x != o['replaces']]):
            by_src.setdefault(r_, []).append(o)
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = int(opt('--threads', '4'))
    sc.cycles.use_denoising = True
    sc.render.resolution_x = sc.render.resolution_y = int(opt('--size', '640'))
    sc.cycles.samples = int(opt('--samples', '32'))
    sc.view_settings.view_transform = 'AgX'
    try:
        sc.view_settings.look = 'AgX - Punchy'
    except TypeError:
        pass
    sc.view_settings.exposure = 0.3
    cam = sc.camera
    cam.data.clip_start, cam.data.clip_end = 0.1, 8000
    cam.data.sensor_fit = 'VERTICAL'
    cam.data.angle_y = math.radians(40)
    meshes = [o for o in sc.objects if o.type in ('MESH', 'CURVES', 'EMPTY')]
    fill_d = bpy.data.lights.new('of_sv_fill', 'SUN')
    fill_d.energy = float(opt('--fill', '2.5'))
    fill_d.angle = math.radians(20)
    fill_d.color = (0.75, 0.82, 1.0)
    fill = bpy.data.objects.new('of_sv_fill', fill_d)
    sc.collection.objects.link(fill)
    only = set(x for x in opt('--ids', '').split(',') if x)
    for b in js:
        if only and b['id'] not in only:
            continue
        mine = [o for pn in b['pieces'] for o in by_src.get(pn, [])]
        mine_built = bool(mine)
        shown_src = []
        if not mine:
            # (phase 1g: a structure with nothing of its own built -- a game object the game draws, the original's bay prisms the
            # house's front carries, a doubled copy built once elsewhere: its sheet shows its place as the scene has it, the game
            # object as the game draws it)
            mine = [bpy.data.objects[pn] for pn in b['pieces'] if pn in bpy.data.objects]
            shown_src = [o for o in mine if o.get('game_object')]
            for o in shown_src:
                o.hide_render = False
            print('SV', b['id'], 'nothing built: its place', [o.name for o in mine])
            if not mine:
                continue
        bb = [o.matrix_world @ Vector(q) for o in mine for q in o.bound_box]
        lo = Vector((min(q.x for q in bb), min(q.y for q in bb), min(q.z for q in bb)))
        hi = Vector((max(q.x for q in bb), max(q.y for q in bb), max(q.z for q in bb)))
        c = (lo + hi) / 2
        mf = [f for f in b['faces'] if f[3] == 'main facade'] or sorted(b['faces'], key=lambda f: -f[4])[:1]
        nrm = Vector(mf[0][5]) if mf else Vector((1, 0, 0))
        nrm = Vector((nrm.x, nrm.y, 0)).normalized() if Vector((nrm.x, nrm.y, 0)).length > 1e-3 else Vector((1, 0, 0))
        ext = max((hi - lo).length / 2, 1.0)
        dist = ext / math.tan(math.radians(20)) * 1.05 + 1.0
        p34 = c + (Matrix.Rotation(math.radians(40), 3, 'Z') @ nrm) * dist - Vector((0, 0, ext * 0.2))
        # (phase 1h: a structure with nothing of its own built is framed on its original pieces but shows only the game's own (game
        # objects, the start lights): the original's untextured pieces drawn in its place were the pure-black prisms and slabs of
        # B064-B066, B099, B105 and B106 -- in the scene they are hidden, their house's front carries them)
        show = {o.name for o in mine} if mine_built else {o.name for o in mine if (o.get('game_object') or o.get('game_drawn')) and not o.get('game_copy')}
        for o in mine:
            if not mine_built and o.name in show:
                o.hide_render = False

        def blocks(o):
            bb_ = [o.matrix_world @ Vector(q) for q in o.bound_box]
            lo_ = Vector((min(q.x for q in bb_), min(q.y for q in bb_), min(q.z for q in bb_))) - Vector((0.3, 0.3, 0.3))
            hi_ = Vector((max(q.x for q in bb_), max(q.y for q in bb_), max(q.z for q in bb_))) + Vector((0.3, 0.3, 0.3))
            # (phase 1f: the lines to the building's middle and to points round it, 70% of the way to its box's corners -- a neighbour
            # beside the line to the middle still filled half the view, B005)
            tg = [c] + [c.lerp(Vector((x_, y_, z_)), 0.7) for x_ in (lo.x, hi.x) for y_ in (lo.y, hi.y) for z_ in (lo.z, hi.z)]
            return any(all(lo_[k_] <= p34.lerp(t_, i_ / 20)[k_] <= hi_[k_] for k_ in range(3)) for t_ in tg for i_ in range(17))
        near = {o.name for o in new if o.get('facade_kind') and o.type == 'MESH' and o.name not in show and not small_prop(o)
                and (Vector(o.bound_box[0]).lerp(Vector(o.bound_box[6]), 0.5) - c).length < 25 + ext and not blocks(o)}
        for o in meshes:
            o.hide_render = o.name not in (show | near)
        z = (p34 - c).normalized()
        x = Vector((0, 0, 1)).cross(z).normalized() if abs(z.z) < 0.99 else Vector((1, 0, 0))
        y = z.cross(x)
        cam.matrix_world = Matrix.Translation(p34) @ Matrix((x, y, z)).transposed().to_4x4()
        fill.matrix_world = Matrix.Translation(p34) @ ((c - p34).normalized() - Vector((0, 0, 0.3))).normalized().to_track_quat('-Z', 'Y').to_matrix().to_4x4()
        sc.render.filepath = os.path.join(od, b['id'] + '.png')
        for o in mine:
            if shown_src is not None and not mine_built and not o.get("game_object"):
                o.hide_render = True
        bpy.ops.render.render(write_still=True)
        for o in shown_src:
            o.hide_render = True
        print('SV', b['id'], len(mine), 'objects', len(near), 'neighbours', 'size %.1f m' % (2 * ext))


def gate1b():
    """phase 1b's layout gate, its renders: for every building key, its largest wall face square-on through an orthographic camera
    fitted to the face (its outward side, z up), the original's piece (its texels flat, as the game lays them) and ours (its own
    materials under an even white sky, no lamps: its albedo with the shading its depth gives it, as the original's painted
    shadows; lit windows lit), both on a transparent ground: OUT/gate/<key>_{orig,ours}.png and <key>.json (the face's texel
    size). tools/rebuild/phase1b_gate.py scores them."""
    import oneframe_facade2 as F2
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    d = np.load(DUMP, allow_pickle=True)
    od = os.path.join(OUT, 'gate')
    os.makedirs(od, exist_ok=True)
    keys = [int(k, 16) for k in opt('--keys', '').split(',') if k] or sorted(F2.STRUCT)
    base_col = bpy.data.collections['n64_base']
    new = [o for o in sc.objects if o.get('replaces') and o.type in ('MESH', 'CURVES')]
    by_src = {}
    for o in new:
        for r_ in ([o['replaces']] + [x for x in str(o.get('replaces_all', '')).split(',') if x and x != o['replaces']]):
            by_src.setdefault(r_, []).append(o)
    meshes = [o for o in sc.objects if o.type in ('MESH', 'CURVES', 'EMPTY')]
    for o in sc.objects:
        if o.type == 'LIGHT':
            o.hide_render = True
    sky = bpy.data.worlds.new('of_gate_sky')
    sky.use_nodes = True
    sky.node_tree.nodes['Background'].inputs['Color'].default_value = (1, 1, 1, 1)
    sky.node_tree.nodes['Background'].inputs['Strength'].default_value = 0.35
    sc.world = sky
    # (and a sun from above the street, in front and a little to the left: the light the original's painter shaded by -- the
    # undersides of bays, cornices and corbels black, the canted sides and the recesses dark)
    sun_d = bpy.data.lights.new('of_gate_sun', 'SUN')
    sun_d.energy = 3.0
    sun_d.angle = math.radians(8)
    sun = bpy.data.objects.new('of_gate_sun', sun_d)
    sc.collection.objects.link(sun)
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = int(opt('--threads', '4'))
    sc.cycles.use_denoising = True
    sc.render.film_transparent = True
    sc.view_settings.view_transform = 'Standard'
    sc.view_settings.look = 'None'
    sc.view_settings.exposure = 0
    sc.render.use_compositing = False
    cam = sc.camera
    cam.data.type = 'ORTHO'
    cam.data.clip_start, cam.data.clip_end = 0.05, 500
    eye = camera()[0]
    for key in keys:
        k = '%016x' % key
        srcs = [o for o in base_col.objects if o['n64_tex'] == k]
        if not srcs:
            continue
        def wall_area(o):
            return sum(p.area for p in o.data.polygons if abs(p.normal.z) < 0.5) * (0.5 if o.get('stretch_only') else 1.0)
        src = max([o for o in srcs if o.name in by_src] or srcs, key=wall_area)   # (a piece something was built for)
        gs = [g for g in F2.face_groups2(src) if abs(g['n'].z) < 0.5]
        if not gs:
            continue
        def g_area(g):
            h = convex_hull_uv(g['uv'])
            return poly_area(h) * g['T'].cross(g['B']).length
        g = max(gs, key=g_area)
        hull = convex_hull_uv(g['uv'])
        pts = [g['O'] + g['T'] * u + g['B'] * v for u, v in hull]
        c = sum(pts, Vector()) / len(pts)
        mine = by_src.get(src.name, [])
        on = Vector(mine[0]['out_n']) if mine and mine[0].get('out_n') else None
        nrm = g['n'].copy()
        if on is not None and on.length > 0.5:
            if nrm.dot(on) < 0:
                nrm = -nrm
        elif nrm.dot(eye - c) < 0:
            nrm = -nrm
        nrm.z = 0
        nrm.normalize()
        right = Vector((0, 0, 1)).cross(nrm).normalized()
        xs = [(p_ - c).dot(right) for p_ in pts]
        zs = [p_.z for p_ in pts]
        wd, ht = max(xs) - min(xs), max(zs) - min(zs)
        cc = c + right * ((max(xs) + min(xs)) / 2) + Vector((0, 0, (max(zs) + min(zs)) / 2 - c.z))
        H, W = tex_array(d, key).shape[:2]
        us, vs_ = [p_[0] for p_ in hull], [p_[1] for p_ in hull]
        tw, th = max(4, int(round((max(us) - min(us)) * W))), max(4, int(round((max(vs_) - min(vs_)) * H)))
        sc.render.resolution_x = int(min(1600, max(64, 8 * tw)))
        sc.render.resolution_y = max(64, int(sc.render.resolution_x * ht / max(wd, 1e-3)))
        cam.data.ortho_scale = max(wd, ht * sc.render.resolution_x / sc.render.resolution_y)
        cam.data.sensor_fit = 'HORIZONTAL'
        cam.data.ortho_scale = wd
        pos = cc + nrm * 60.0
        z = nrm
        x = Vector((0, 0, 1)).cross(z).normalized()
        y = z.cross(x)
        cam.matrix_world = Matrix.Translation(pos) @ Matrix((x, y, z)).transposed().to_4x4()
        sun.rotation_euler = (-(nrm * 0.75 + Vector((0, 0, 1.0)) - x * 0.25)).normalized().to_track_quat('-Z', 'Y').to_euler()
        # the original
        im, _, _ = n64_image(d, key)
        for m in src.data.materials:
            if m and m.node_tree:
                for nd in m.node_tree.nodes:
                    if nd.type == 'TEX_IMAGE' and im:
                        nd.image = im
        for o in meshes:
            o.hide_render = o.name != src.name
        src.hide_render = False
        sc.cycles.samples, sc.cycles.max_bounces = 4, 0
        sc.render.filepath = os.path.join(od, f'{k}_orig.png')
        bpy.ops.render.render(write_still=True)
        src.hide_render = True
        show = {o.name for o in mine}
        for o in meshes:
            o.hide_render = o.name not in show
        sc.cycles.samples, sc.cycles.max_bounces = int(opt('--samples', '24')), 3
        sc.render.filepath = os.path.join(od, f'{k}_ours.png')
        bpy.ops.render.render(write_still=True)
        json.dump({'key': k, 'piece': src.name, 'texels': [tw, th], 'metres': [wd, ht]}, open(os.path.join(od, k + '.json'), 'w'))
        print('GATE', k, src.name, tw, th)


def origviews():
    """the original's pieces of a group of keys (--keys) as the game lays them, with the untextured pieces among them, flat (their
    texels, no light), from six cameras round the group (orthographic, fitted): to read what a group of pieces makes together.
    OUT/origviews/<--name>_<view>.png"""
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    d = np.load(DUMP, allow_pickle=True)
    keys = [int(k, 16) for k in opt('--keys', '').split(',') if k]
    name = opt('--name', 'group')
    od = os.path.join(OUT, 'origviews')
    os.makedirs(od, exist_ok=True)
    base_col = bpy.data.collections['n64_base']
    srcs = [o for o in base_col.objects if int(o['n64_tex'], 16) in keys]
    pts = [o.matrix_world @ v.co for o in srcs for v in o.data.vertices]
    lo = Vector((min(p.x for p in pts), min(p.y for p in pts), min(p.z for p in pts)))
    hi = Vector((max(p.x for p in pts), max(p.y for p in pts), max(p.z for p in pts)))
    pad = float(opt('--pad', '1.0'))
    extra = []
    for o in base_col.objects:   # (the untextured pieces and any other piece within the group's box)
        if o in srcs:
            continue
        vs = [o.matrix_world @ v.co for v in o.data.vertices]
        c = sum(vs, Vector()) / len(vs)
        if all(lo[i] - pad <= c[i] <= hi[i] + pad for i in range(3)) and max((v - c).length for v in vs) < 25:
            extra.append(o)
    for o in srcs + extra:
        im, _, _ = n64_image(d, int(o['n64_tex'], 16))
        for m in o.data.materials:
            if m and m.node_tree:
                for nd in m.node_tree.nodes:
                    if nd.type == 'TEX_IMAGE' and im:
                        nd.image = im
    show = {o.name for o in srcs + extra}
    print('ORIGVIEWS', name, len(srcs), 'pieces', len(extra), 'others:', sorted({o['n64_tex'] for o in extra}))
    for o in sc.objects:
        o.hide_render = o.name not in show
    w = bpy.data.worlds.new('of_flat_ov')
    w.color = (0.25, 0.25, 0.27)
    sc.world = w
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.cycles.samples = 4
    sc.cycles.max_bounces = 0
    sc.view_settings.view_transform = 'Standard'
    sc.view_settings.look = 'None'
    sc.view_settings.exposure = 0
    sc.render.resolution_x, sc.render.resolution_y = 900, 700
    cam = sc.camera
    cam.data.type = 'ORTHO'
    c = (lo + hi) / 2
    R = (hi - lo).length * 0.6 + 1
    cam.data.ortho_scale = R * 2
    cam.data.clip_start, cam.data.clip_end = 0.1, 1000
    views = {'q1': (1, 1, 0.6), 'q2': (-1, 1, 0.6), 'q3': (-1, -1, 0.6), 'q4': (1, -1, 0.6), 'top': (0.01, 0.0, 1), 'low': (1, 0.3, -0.3)}
    for tag, dv in views.items():
        z = Vector(dv).normalized()
        x = Vector((0, 0, 1)).cross(z).normalized() if abs(z.z) < 0.99 else Vector((1, 0, 0))
        y = z.cross(x)
        cam.matrix_world = Matrix.Translation(c + z * R * 3) @ Matrix((x, y, z)).transposed().to_4x4()
        sc.render.filepath = os.path.join(od, f'{name}_{tag}.png')
        bpy.ops.render.render(write_still=True)


def probe():
    """what the frame's camera sees at screen points (--at "x,y;x,y", 0..1 from the top left): the object each ray hits first,
    hidden-for-render objects skipped (--stretch: the stretch's pieces count)"""
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    for o in sc.objects:
        if o.get('stretch_only'):
            o.hide_render = '--stretch' not in argv or original_replaced(o)
        if o.type == 'MESH':
            o.hide_viewport = o.hide_render
    eye, fwd, up, fov = camera()
    right = fwd.cross(up).normalized()
    up2 = right.cross(fwd).normalized()
    asp = 16 / 9
    dg = bpy.context.evaluated_depsgraph_get()
    for pt in opt('--at', '0.5,0.8').split(';'):
        x, y = map(float, pt.split(','))
        t = math.tan(fov / 2)
        d = (fwd + right * ((x - 0.5) * 2 * t * asp) + up2 * ((0.5 - y) * 2 * t)).normalized()
        hit, loc, nrm, idx, ob, mx = sc.ray_cast(dg, eye, d)
        mats = [m.name for m in ob.data.materials][:3] if hit and ob.type == 'MESH' else None
        print('PROBE', pt, ob.name if hit else 'none', ob.get('n64_tex') if hit else '', tuple(round(c, 1) for c in loc) if hit else '', mats)


def convex_hull_uv(pts):
    return F.convex_hull(pts)


def poly_area(h):
    return abs(sum(h[i][0] * h[(i + 1) % len(h)][1] - h[(i + 1) % len(h)][0] * h[i][1] for i in range(len(h)))) / 2


def build1():
    """(phase 1h, a builder's check) rebuild only the named pieces (--pieces) in OUT's scene, as phase1b_buildings builds them (their
    roles, street sides, outward faces and room rays from the scene's originals); the new objects replace the scene's for those pieces
    and the scene is saved to --save (default OUT/build1.blend; never over remaster.blend). RB_DEBUG=<of_ names> prints the builder's
    face and tile numbers"""
    from mathutils.bvhtree import BVHTree
    import oneframe_facade2 as F2
    F2.SIGN_DIR, F2.TEX_DIR, F2.PACK_DIR = ART, TEX, PACK_TEX
    bpy.ops.wm.open_mainfile(filepath=os.path.join(OUT, 'remaster.blend'), load_ui=False)
    sc = bpy.context.scene
    d = np.load(DUMP, allow_pickle=True)
    base_col = bpy.data.collections['n64_base']
    names = [n for n in opt('--pieces', '').split(',') if n]
    pieces = [o for o in base_col.objects if int(o['n64_tex'], 16) in F2.STRUCT]
    street = street_sides(base_col)
    outward = outward_faces(pieces, street)
    vlist, tris, tri_owner = [], [], []
    for o in base_col.objects:
        mw = o.matrix_world
        b = len(vlist)
        vlist += [mw @ v.co for v in o.data.vertices]
        tris += [tuple(b + vi for vi in p.vertices) for p in o.data.polygons]
        tri_owner += [o.name] * len(o.data.polygons)
    bvh = BVHTree.FromPolygons(vlist, tris)

    def room_ray(pts, dirn, maxd):
        best = maxd
        for q in pts:
            hit = bvh.ray_cast(q, dirn, maxd)
            if hit[0] is not None:
                best = min(best, hit[3])
        return best
    keys = set(F2.STRUCT) | set(F2.PROPS)
    srcs = [base_col.objects[n] for n in names]
    roles = structure_roles(base_col, [(o, int(o['n64_tex'], 16)) for o in sorted(base_col.objects, key=lambda o: o.name)
                                       if int(o['n64_tex'], 16) in keys and not o.get('game_object')], tri_owner, bvh)
    eye = camera()[0]
    for src in srcs:
        key = int(src['n64_tex'], 16)
        tex, ltex = pack_tex(d, key)
        mats, kind = F2.struct_materials('%016x' % key, tex, F2.STRUCT[key], pbr, ART, TEX)[:2]
        seed = zlib.crc32(src.name.encode()) & 0xffff
        res = F2.build('of_' + src.name, src, key, tex, eye, mats, seed=seed, street=street.get(src.name),
                       outward=outward.get(src.name), room_ray=room_ray, roles=roles.get(src.name), lit_tex=ltex)
        print('BUILD1', src.name, 'roles', roles.get(src.name), 'result', None if not res else (len(res[0].polygons), res[1], len(res[2])))
        cols_ = []
        for old in [o for o in sc.objects if o.get('replaces') == src.name and o.get('facade_kind') and not o.get('banner')]:
            cols_ += [c for c in old.users_collection if c not in cols_]
            bpy.data.objects.remove(old)
        if res:
            ob = bpy.data.objects.new('of_' + src.name, res[0])
            for k in ('n64_tex', 'n64_piece', 'n64_seg'):
                ob[k] = src[k]
            ob['replaces'] = src.name
            ob['facade_kind'] = kind
            if src.get('stretch_only'):
                ob['stretch_only'] = 1
            for c_ in (cols_ or [bpy.data.collections['of_facade_receivers_1b']]):   # (the old object's collections: it renders as it did)
                c_.objects.link(ob)
    bpy.ops.wm.save_as_mainfile(filepath=opt('--save', os.path.join(OUT, 'build1.blend')))

if STAGE == 'remaster':
    remaster()
elif STAGE == 'render':
    render_stage()
elif STAGE in ('phase1', 'phase1b'):
    phase1()
elif STAGE == 'clay':
    render_stage(clay=True)
elif STAGE == 'closeups':
    closeups()
elif STAGE == 'crops1b':
    crops1b()
elif STAGE == 'gate1b':
    gate1b()
elif STAGE == 'structviews':
    structviews()
elif STAGE == 'origviews':
    origviews()
elif STAGE == 'probe':
    probe()
elif STAGE == 'build1':
    build1()
