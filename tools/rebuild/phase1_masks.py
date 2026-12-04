"""tools/rebuild/phase1_masks.py -- phase 1's building mask: the frame from the scene's own camera (Workbench, flat, no anti-aliasing),
each building (facade texture key) its own flat colour, everything else black; and the key -> colour table beside it (.tsv).

  Blender --background --disable-autoexec REMASTER.blend --python tools/rebuild/phase1_masks.py -- OUT.png [WxH]
"""
import colorsys
import sys

import bpy

argv = sys.argv[sys.argv.index('--') + 1:]
out = argv[0]
w, h = (int(x) for x in (argv[1] if len(argv) > 1 else '1920x1080').split('x'))
sc = bpy.context.scene
keys = sorted({o['n64_tex'] for o in sc.objects if o.type == 'MESH' and not o.hide_render and 'facade_kind' in o.keys()})
col = {}
for i, k in enumerate(keys):
    r, g, b = colorsys.hsv_to_rgb((i * 0.618) % 1.0, 1.0, 1.0)
    col[k] = (round(r * 255), round(g * 255), round(b * 255))
black = bpy.data.materials.new('mask_black')
black.diffuse_color = (0, 0, 0, 1)
mats = {}
for o in sc.objects:
    if o.type not in ('MESH', 'CURVES') or o.hide_render:
        continue
    k = o.get('n64_tex') if 'facade_kind' in o.keys() else None
    if k is None:
        m = black
    else:
        if k not in mats:
            mats[k] = bpy.data.materials.new('mask_' + k)
            mats[k].diffuse_color = (*[c / 255.0 for c in col[k]], 1)
        m = mats[k]
    if o.type == 'MESH':
        for mod in list(o.modifiers):
            if mod.type == 'NODES':   # (the grass blades: their own materials; black below)
                pass
        for s in o.material_slots:
            s.link = 'OBJECT'
            s.material = m
for m in bpy.data.materials:   # (materials set by Geometry Nodes, not in a slot)
    if not m.name.startswith('mask_'):
        m.diffuse_color = (0, 0, 0, 1)
sc.render.engine = 'BLENDER_WORKBENCH'
sc.display.shading.light = 'FLAT'
sc.display.shading.color_type = 'MATERIAL'
sc.display.shading.background_type = 'VIEWPORT'
sc.display.shading.background_color = (0, 0, 0)
sc.display.render_aa = 'OFF'
sc.view_settings.view_transform = 'Standard'
sc.view_settings.look = 'None'
sc.view_settings.exposure = 0
sc.render.film_transparent = False
sc.render.resolution_x, sc.render.resolution_y, sc.render.resolution_percentage = w, h, 100
sc.render.image_settings.file_format = 'PNG'
sc.render.filepath = out
bpy.ops.render.render(write_still=True)
with open(out.rsplit('.', 1)[0] + '.tsv', 'w') as f:
    for k in keys:
        f.write('%s\t%d\t%d\t%d\n' % (k, *col[k]))
print('MASKS', out, len(keys), 'buildings')
