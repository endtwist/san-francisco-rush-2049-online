"""tools/rebuild/v2b_regions.py -- the match test's regions: v2b's frame (field 1429) as a class mask, one flat colour per region, from
v2b's own camera (Workbench, no anti-aliasing), for tools/render2/match.py.

  Blender --background --disable-autoexec REMASTER.blend --python tools/rebuild/v2b_regions.py -- OUT.png [WxH]

Regions (by material, else by object): road, rails, sidewalk (pavement, kerb, plaza), grass, trees, fence, board, buildings, lamps;
nothing drawn: sky.
"""
import sys

import bpy

argv = sys.argv[sys.argv.index('--') + 1:]
out = argv[0]
w, h = (int(x) for x in (argv[1] if len(argv) > 1 else '1920x1080').split('x'))
REGIONS = [   # (name, colour 0..255, material or object name prefixes)
    ('rails', (255, 0, 0), ('of_rail_', 'of_tracks_')),
    ('road', (0, 0, 255), ('of_road', 'of_paint', 'of_sidewalk_road')),
    ('sidewalk', (255, 255, 0), ('of_pavement', 'of_kerb', 'of_plaza', 'of_sidewalk')),
    ('grass', (0, 255, 0), ('of_grass', 'of_far')),
    ('trees', (0, 128, 0), ('of_tree', 'pt', 'tree', 'Trunk', 'bark', 'leaf', 'Leaf')),
    ('fence', (255, 0, 255), ('of_chainlink', 'of_fence', 'of_steel')),
    ('board', (255, 128, 0), ('of_chevron', 'of_sign', 'of_hazard')),
    ('buildings', (0, 255, 255), ('of_fac', 'of_wall', 'of_facade')),
    ('lamps', (255, 255, 255), ('of_lamp', 'lamp_')),
]


def region(name):
    for r, c, pre in REGIONS:
        if name.startswith(pre):
            return c
    return None


sc = bpy.context.scene
for o in sc.objects:
    if o.type != 'MESH' or o.hide_render:
        continue
    oc = region(o.name)
    for s in o.material_slots:
        if s.material is None:
            continue
        c = region(s.material.name) or oc or (64, 64, 64)
        s.material.diffuse_color = (*[x / 255.0 for x in c], 1)
for m in bpy.data.materials:   # (materials set by Geometry Nodes, not in any slot: the grass blades)
    c = region(m.name)
    if c is not None and m.users:
        m.diffuse_color = (*[x / 255.0 for x in c], 1)
    elif 'blade' in m.name.lower() or 'tuft' in m.name.lower():
        m.diffuse_color = (0, 1, 0, 1)
sc.render.engine = 'BLENDER_WORKBENCH'
sc.display.shading.light = 'FLAT'
sc.display.shading.color_type = 'MATERIAL'
sc.display.shading.background_type = 'VIEWPORT'
sc.display.shading.background_color = (0, 0, 0)
sc.display.render_aa = 'OFF'
sc.view_settings.view_transform = 'Standard'
sc.view_settings.look = 'None'
sc.view_settings.exposure = 0
sc.render.film_transparent = True
sc.render.resolution_x, sc.render.resolution_y, sc.render.resolution_percentage = w, h, 100
sc.render.image_settings.file_format = 'PNG'
sc.render.filepath = out
bpy.ops.render.render(write_still=True)
print('REGIONS', out)
