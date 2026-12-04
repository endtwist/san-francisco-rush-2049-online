"""tools/rebuild/shop_interiors.py -- the shops' interiors (the atlas the storefronts show through their glass), rendered in Cycles from
Poly Haven's CC0 props (tools/rebuild/manifest.json: shelves, food, bottles, crates, plants) in a small shop room.

  Blender --background --disable-autoexec --python-exit-code 1 --python tools/rebuild/shop_interiors.py -- ART_DIR [--samples N]
          [--threads N] [--downloads DIR]

Writes ART_DIR/shops.png (4 x 4 cells of 512 px, RGBA, alpha 255) and shops.jpg: the column is the kind of shop (0 grocery, 1 bottles
and bar, 2 cafe and greengrocer, 3 hardware and cleaning), the row its light (0 warm amber, 1 cool fluorescent, 2 magenta / violet,
3 red-orange: gen_art.py SHOP_ROW). Each cell is the back of a shop 3.2 m wide and 2.4 m high seen from its window 2.4 m away: the back
wall and what stands in front of it (the storefront's own geometry has the floor, the side walls and the ceiling).
"""
import glob
import math
import os
import random
import sys

import bpy
import numpy as np
from mathutils import Vector

argv = sys.argv[sys.argv.index('--') + 1:]
ART = argv[0]


def opt(name, default):
    return argv[argv.index(name) + 1] if name in argv else default


DL = opt('--downloads', os.path.join(C.LANE, 'assets', 'download'))
CELL = 512
LIGHTS = [(1.0, 0.62, 0.3), (0.72, 0.92, 1.0), (0.95, 0.4, 1.0), (1.0, 0.38, 0.2)]
R = random.Random(77)
TPL = {}


def template(name, height=None):
    """a prop imported once (glTF), joined, its origin at its bottom centre, scaled to `height` (metres) if given; hidden"""
    if name in TPL:
        return TPL[name]
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=glob.glob(os.path.join(DL, name, '*.gltf'))[0])
    obs = [o for o in bpy.data.objects if o not in before and o.type == 'MESH']
    bpy.ops.object.select_all(action='DESELECT')
    for o in obs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = obs[0]
    if len(obs) > 1:
        bpy.ops.object.join()
    ob = bpy.context.view_layer.objects.active
    for o in [o for o in bpy.data.objects if o not in before and o != ob]:
        bpy.data.objects.remove(o)
    ob.parent = None
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    vs = np.array([v.co[:] for v in ob.data.vertices])
    mn, mx = vs.min(0), vs.max(0)
    c = Vector(((mn[0] + mx[0]) / 2, (mn[1] + mx[1]) / 2, mn[2]))
    for v in ob.data.vertices:
        v.co -= c
    if height:
        s = height / (mx[2] - mn[2])
        for v in ob.data.vertices:
            v.co *= s
    ob.data.update()
    ob.name = 'tpl_' + name
    ob.hide_render = True
    ob['size'] = list((mx - mn) * (s if height else 1.0))
    TPL[name] = ob
    return ob


def put(name, loc, rot=0.0, scale=1.0):
    t = template(name)
    o = t.copy()
    o.data = t.data
    o.hide_render = False
    o.location = loc
    o.rotation_euler = (0, 0, rot)
    o.scale = (scale,) * 3
    bpy.context.scene.collection.objects.link(o)
    o['prop'] = 1
    return o


def plain(name, colour, rough=0.6, img=None, tile=1.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes['Principled BSDF']
    b.inputs['Roughness'].default_value = rough
    if img and os.path.exists(img):
        t = m.node_tree.nodes.new('ShaderNodeTexImage')
        t.image = bpy.data.images.load(img, check_existing=True)
        mp = m.node_tree.nodes.new('ShaderNodeMapping')
        mp.inputs['Scale'].default_value = (tile, tile, tile)
        tc = m.node_tree.nodes.new('ShaderNodeTexCoord')
        m.node_tree.links.new(tc.outputs['Object'], mp.inputs['Vector'])
        m.node_tree.links.new(mp.outputs['Vector'], t.inputs['Vector'])
        mix = m.node_tree.nodes.new('ShaderNodeMix')
        mix.data_type, mix.blend_type = 'RGBA', 'MULTIPLY'
        mix.inputs['Factor'].default_value = 1.0
        mix.inputs['B'].default_value = (*colour, 1)
        m.node_tree.links.new(t.outputs['Color'], mix.inputs['A'])
        m.node_tree.links.new(mix.outputs['Result'], b.inputs['Base Color'])
    else:
        b.inputs['Base Color'].default_value = (*colour, 1)
    return m


def box(name, c, size, m):
    bpy.ops.mesh.primitive_cube_add(location=c)
    o = bpy.context.active_object
    o.name = name
    o.scale = (size[0] / 2, size[1] / 2, size[2] / 2)
    o.data.materials.append(m)
    o['prop'] = 1
    return o


def surfaces(x0, x1, y, ztop, zbot=0.0):
    """the horizontal surfaces (shelves, counters) under x0..x1 at depth y, top down: [(z, clearance above)]"""
    sc = bpy.context.scene
    dg = bpy.context.evaluated_depsgraph_get()
    zs = []
    for x in np.linspace(x0, x1, 5):
        z = ztop
        prev = ztop + 0.6
        while z > zbot:
            hit, p, n, *_ = sc.ray_cast(dg, Vector((x, y, z)), Vector((0, 0, -1)))
            if not hit:
                break
            if n.z > 0.7:
                zs.append((round(p.z, 2), prev - p.z))
            prev = p.z
            z = p.z - 0.02
    best = {}
    for z, cl in zs:
        best[z] = max(best.get(z, 0), cl)
    return sorted(best.items(), reverse=True)


def stock(x0, x1, y, ztop, kinds, depth=0.3):
    """fill every shelf surface between x0..x1 (front edge at y) with rows of products, packed, facing the window"""
    for z, clear in surfaces(x0, x1, y + depth / 2, ztop):
        x = x0 + 0.03
        while x < x1 - 0.05:
            k = R.choice(kinds)
            sz = template(k)['size']
            if sz[2] > clear - 0.03:
                k = min(kinds, key=lambda n: template(n)['size'][2])
                sz = template(k)['size']
                if sz[2] > clear - 0.03:
                    break
            if x + sz[0] > x1:
                break
            for row in range(max(1, int(depth / max(sz[1], 0.05)))):
                put(k, (x + sz[0] / 2, y + 0.03 + row * sz[1] * 1.05, z), rot=R.uniform(-0.06, 0.06))
            x += sz[0] + R.uniform(0.005, 0.03)


def clear_props():
    for o in list(bpy.data.objects):
        if o.get('prop') or o.type == 'LIGHT':
            bpy.data.objects.remove(o)


def room(kind, light):
    """one shop: x across (-1.6..1.6), y into the shop (the back wall at y = 2.4), z up from the floor"""
    clear_props()
    tex = lambda n: os.path.join(ART, n + '_albedo.png')
    wall = plain('wall', R.choice([(0.85, 0.85, 0.82), (0.6, 0.65, 0.7), (0.75, 0.7, 0.62)]), 0.8, tex('beige_wall_001'), 1.2)
    floor = plain('floor', (0.7, 0.7, 0.72), 0.35, tex('rectangular_facade_tiles'), 1.0)
    wood = plain('wood', (0.55, 0.45, 0.4), 0.5, tex('distressed_painted_planks'), 1.5)
    box('back', (0, 2.45, 1.5), (4.0, 0.1, 3.2), wall)
    box('floor', (0, 1.2, -0.05), (4.0, 2.6, 0.1), floor)
    box('ceil', (0, 1.2, 2.95), (4.0, 2.6, 0.1), wall)
    for sx in (-1, 1):
        box('side', (sx * 1.65, 1.2, 1.5), (0.1, 2.6, 3.2), wall)
    if kind == 0:   # grocery: two runs of steel shelving on the back wall, stocked; a shelf unit on the left
        template('steel_frame_shelves_01', 2.0)
        for x in (-0.75, 0.55):
            put('steel_frame_shelves_01', (x, 2.15, 0))
        stock(-1.55, 1.55, 1.95, 2.2, ['russian_food_cans_01', 'long_life_food', 'long_life_food', 'cardboard_box_01'], 0.4)
        put('plastic_crate_01', (1.1, 1.1, 0), 0.3)
        stock(0.9, 1.3, 0.95, 0.4, ['food_apple_01', 'food_lime_01'], 0.3)
    elif kind == 1:   # bottles and a bar: wooden shelving of bottles behind a counter
        template('steel_frame_shelves_03')
        put('steel_frame_shelves_03', (0, 2.1, 0), scale=0.95)
        stock(-1.2, 1.2, 1.85, 2.3, ['wine_bottles_01', 'wine_bottles_01', 'russian_food_cans_01'], 0.3)
        box('counter', (0.3, 1.05, 0.5), (2.2, 0.6, 1.0), wood)
        box('top', (0.3, 1.05, 1.02), (2.3, 0.7, 0.04), plain('stone', (0.08, 0.08, 0.09), 0.25))
        stock(-0.6, 1.2, 0.8, 1.3, ['wine_bottles_01'], 0.2)
    elif kind == 2:   # cafe / greengrocer: a counter with fruit crates, plants, a shelf of jars and cans
        template('painted_wooden_shelves')
        for x in (-1.2, -0.6):
            put('painted_wooden_shelves', (x, 2.2, 0.9), scale=1.0)
        box('ledge', (-0.9, 2.2, 0.85), (1.4, 0.4, 0.05), wood)
        stock(-1.45, -0.35, 2.0, 2.2, ['russian_food_cans_01', 'multi_cleaner_bottle'], 0.25)
        box('counter', (0.7, 1.3, 0.45), (1.6, 0.7, 0.9), wood)
        for x in (0.2, 0.55, 0.9, 1.25):
            put('plastic_crate_01', (x, 1.3, 0.9), rot=math.pi / 2, scale=0.8)
        stock(0.05, 1.45, 1.05, 1.3, ['food_apple_01', 'food_lime_01', 'food_avocado_01'], 0.25)
        put('potted_plant_02', (-1.3, 1.0, 0), R.uniform(0, 6))
        put('potted_plant_02', (1.45, 2.1, 0), R.uniform(0, 6), 1.2)
        template('steel_frame_shelves_01', 2.0)
        put('steel_frame_shelves_01', (0.55, 2.2, 0.9), scale=0.75)
        stock(0.05, 1.05, 2.0, 2.5, ['wine_bottles_01', 'russian_food_cans_01', 'long_life_food'], 0.3)
    else:   # hardware / cleaning supplies
        template('steel_frame_shelves_01', 2.0)
        for x in (-1.0, 0.1, 1.15):
            put('steel_frame_shelves_01', (x, 2.15, 0))
        stock(-1.55, 1.6, 1.95, 2.2, ['multi_cleaner_bottle', 'bleach_bottle', 'spray_paint_bottles', 'cardboard_box_01'], 0.4)
        put('cardboard_box_01', (-0.6, 0.9, 0), 0.4)
        put('cardboard_box_01', (-0.55, 0.95, 0.34), 1.1, 0.8)
    for x in (-0.9, 0.9):   # the shop's ceiling light (the storefront's own geometry has the ceiling and its lamp)
        ld = bpy.data.lights.new('l', 'AREA')
        ld.shape, ld.size, ld.size_y = 'RECTANGLE', 1.2, 0.6
        ld.energy = 170
        ld.color = light
        lo = bpy.data.objects.new('l', ld)
        lo.location = (x, 1.4, 2.85)
        bpy.context.scene.collection.objects.link(lo)
    fl = bpy.data.lights.new('fill', 'POINT')   # the street's light coming in through the glass
    fl.energy, fl.color = 40, (0.5, 0.55, 1.0)
    fo = bpy.data.objects.new('fill', fl)
    fo.location = (0, -0.5, 1.2)
    bpy.context.scene.collection.objects.link(fo)


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    sc.render.engine = 'CYCLES'
    sc.cycles.device = 'CPU'
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = int(opt('--threads', '4'))
    sc.cycles.samples = int(opt('--samples', '48'))
    sc.cycles.use_denoising = True
    sc.view_settings.view_transform = 'Standard'
    sc.render.resolution_x, sc.render.resolution_y = 640, 540   # 3.2 x 2.7 m of the back of the shop, squeezed into a cell
    sc.world = bpy.data.worlds.new('dark')
    sc.world.color = (0, 0, 0)
    cd = bpy.data.cameras.new('cam')
    cd.sensor_fit = 'HORIZONTAL'
    cam = bpy.data.objects.new('cam', cd)
    sc.collection.objects.link(cam)
    sc.camera = cam
    cam.location = (0, -0.1, 1.45)
    cam.rotation_euler = (math.radians(90), 0, 0)
    cd.angle_x = 2 * math.atan(1.6 / 2.5)
    atlas = np.zeros((CELL * 4, CELL * 4, 4), np.float32)
    tmp = os.path.join(ART, '_shop_cell.png')
    for row, light in enumerate(LIGHTS):
        for kind in range(4):
            room(kind, light)
            sc.render.filepath = tmp
            bpy.ops.render.render(write_still=True)
            im = bpy.data.images.load(tmp)
            im.scale(CELL, CELL)
            px = np.array(im.pixels[:], np.float32).reshape(CELL, CELL, 4)[::-1]
            bpy.data.images.remove(im)
            atlas[row * CELL:(row + 1) * CELL, kind * CELL:(kind + 1) * CELL, :3] = px[..., :3]
            atlas[row * CELL:(row + 1) * CELL, kind * CELL:(kind + 1) * CELL, 3] = 1.0
            print('shop cell', row, kind)
    os.remove(tmp)
    out = bpy.data.images.new('shops', CELL * 4, CELL * 4, alpha=True)
    out.pixels.foreach_set(atlas[::-1].ravel())
    out.filepath_raw = os.path.join(ART, 'shops.png')
    out.file_format = 'PNG'
    out.save()
    out.filepath_raw = os.path.join(ART, 'shops.jpg')
    out.file_format = 'JPEG'
    out.save()
    print('SHOPS_DONE', out.filepath_raw)


main()
