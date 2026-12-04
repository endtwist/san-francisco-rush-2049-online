"""tools/rebuild/tree_assets.py -- the owner's tree packs as Blender objects, for oneframe.py.

The packs (~/Downloads/trees) are unzipped, data files only, each into its own new folder $REBUILD_ROOT/trees_src/<pack>/ (the
forest pack's meshes come in a .rar inside its zip: unpacked the same way into trees_src/low-poly-forest-tree-pack/rar/). .blend
files (loose, in a zip or in the .rar) are never opened or unpacked, nothing in a pack is run, and only obj and fbx are read, with
Blender's own importers. Not in git: the packs. In git: this loader. Sources and licences: tools/rebuild/manifest.json ("tree_packs").

  load(names) -> {name: template object} in the current file: one mesh per tree, its foot at the origin, z up, metres as the pack
                 has them; obj['height'], obj['kind'] ('conifer', 'far', 'street')
  sheet:  Blender --background --disable-autoexec --python tools/rebuild/tree_assets.py -- sheet OUT.png   (daylight contact sheet)

The trees chosen are those tools/remaster/tree_models.py maps to this track's tree art (the forest pack's conifers on the forest
walls, its ready-made far trees on the walls' back rows, the mmc broadleaves for track 4's street trees), less those whose source is
a .blend.
"""
import os
import sys

import bpy
from mathutils import Vector

LANE = os.environ.get('REBUILD_ROOT') or os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'rebuild-assets')
SRC = os.path.join(LANE, 'trees_src')
FOREST = ('low-poly-forest-tree-pack', 'rar/FOREST_TREE_PACK/SOURCE/Tree_Pack.fbx')
MMC = ('low-poly-trees-flowers-and-grass1', 'source/mmc-trees-flowers-grass.fbx')
# name: (pack, file, objects joined into the tree, kind)
MODELS = {
    'forest_tall': FOREST + (['Tree_Trunk_01.001', 'Tree_Branches_01'], 'conifer'),
    'forest_mid': FOREST + (['Tree_Trunk_01.002', 'Tree_Branches_01.002'], 'conifer'),
    'forest_small': FOREST + (['Tree_Trunk_01', 'Tree_Branches_01.001'], 'conifer'),
    'fir_cards': ('4m7qrzwizbnk-fir', 'fir.obj', None, 'conifer'),
    'broad_green04': MMC + (['tree-stylized-04-green'], 'street'),
    'broad_stylized01': MMC + (['tree-stylized-01'], 'street'),
}
for k in range(8):
    MODELS[f'forest_far_{k + 1}'] = FOREST + (['Background_Tree_Atlas' + ('' if k == 0 else f'.{k:03d}')], 'far')
# the foliage's colour toward a Bay Area conifer's dark green (the forest pack's needles read frosty blue-grey by day)
TINT = {'low-poly-forest-tree-pack': (0.55, 0.72, 0.45)}
# materials whose image has a cut-out but which are bark (tools/remaster/tree_models.py BARK_MATERIALS)
BARK = {'tree-04', 'tree-wood', 'tree-bark-02', 'tree-bark-03', 'Trunk_bark', 'Tree_Trunk_01', 'Tree_Trunk_02'}
# the obj without its mtl: its two materials by name
FIR_MATS = {'New_Material_4__simple_quad_': 'branch.png', 'Trunk_bark': 'bark.jpg'}


def pack_files(pack):
    out = {}
    for root, _, files in os.walk(os.path.join(SRC, pack)):
        for f in files:
            out.setdefault(f.lower(), os.path.join(root, f))
    return out


def image(path, colour=True):
    im = bpy.data.images.load(path, check_existing=True)
    if not colour:
        im.colorspace_settings.name = 'Non-Color'
    return im


def find_maps(mat, files):
    """the slot's diffuse, opacity and normal files in its pack (the importer's links first, then by the material's name)"""
    names = []
    if mat and mat.node_tree:
        names = [os.path.basename(n.image.filepath) for n in mat.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image]
    mname = mat.name.split('.')[0] if mat else ''
    if mname in FIR_MATS:
        names = [FIR_MATS[mname]]
    diff = next((n for n in names if not any(t in n.lower() for t in ('normal', 'rough', 'opacity', '_ao'))), None)
    if diff is None:   # (the forest pack's trunks link only their normal and roughness: the diffuse beside them)
        stem = next((n for n in names if 'normal' in n.lower()), '')
        stem = stem[:stem.lower().find('_normal')] if '_normal' in stem.lower() else mname
        diff = next((files[f] and os.path.basename(files[f]) for f in files if f.startswith(stem.lower()) and 'diffuse' in f), None)
    if diff is None:
        return None, None, None
    d = diff.lower()
    base = d.replace('_diffuse', '').replace('-diffuse', '').rsplit('.', 1)[0]
    opa = files.get(base + '_opacity.png')
    if opa is None and base.startswith('tree_branches_'):
        opa = files.get(base + '_opacity.png')
    nrm = next((files[f] for f in files if f.startswith(base) and 'normal' in f), None)
    if nrm is None and base.startswith('tree_branches'):
        nrm = files.get('tree_branches_normal.png')
    return files.get(d), opa, nrm


def material(name, diff, opa, nrm, bark, tint=None):
    m = bpy.data.materials.get(name)
    if m:
        return m
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    b = nt.nodes['Principled BSDF']
    t = nt.nodes.new('ShaderNodeTexImage')
    t.image = image(diff)
    if tint:
        mx = nt.nodes.new('ShaderNodeMix')
        mx.data_type = 'RGBA'
        mx.blend_type = 'MULTIPLY'
        mx.inputs['Factor'].default_value = 1.0
        nt.links.new(t.outputs['Color'], next(x for x in mx.inputs if x.name == 'A' and x.type == 'RGBA'))
        next(x for x in mx.inputs if x.name == 'B' and x.type == 'RGBA').default_value = (*tint, 1)
        nt.links.new(next(x for x in mx.outputs if x.name == 'Result' and x.type == 'RGBA'), b.inputs['Base Color'])
    else:
        nt.links.new(t.outputs['Color'], b.inputs['Base Color'])
    if not bark:
        if opa:
            o = nt.nodes.new('ShaderNodeTexImage')
            o.image = image(opa, False)
            nt.links.new(o.outputs['Color'], b.inputs['Alpha'])
        else:
            nt.links.new(t.outputs['Alpha'], b.inputs['Alpha'])
        b.inputs['Roughness'].default_value = 0.6
        # leaves: some light through them (sheen of a thin leaf), not a waxy plastic
        b.inputs['Specular IOR Level'].default_value = 0.35
    else:
        b.inputs['Roughness'].default_value = 0.85
    if nrm:
        n = nt.nodes.new('ShaderNodeTexImage')
        n.image = image(nrm, False)
        nm = nt.nodes.new('ShaderNodeNormalMap')
        nm.inputs['Strength'].default_value = 0.8
        nt.links.new(n.outputs['Color'], nm.inputs['Color'])
        nt.links.new(nm.outputs['Normal'], b.inputs['Normal'])
    return m


_IMPORTED = {}


def import_file(pack, rel):
    """every mesh object of one pack file (imported once per Blender file), by name"""
    key = (pack, rel)
    if key not in _IMPORTED:
        before = set(bpy.data.objects)
        path = os.path.join(SRC, pack, rel)
        if rel.lower().endswith('.obj'):
            bpy.ops.wm.obj_import(filepath=path)
        else:
            bpy.ops.import_scene.fbx(filepath=path)
        new = [o for o in bpy.data.objects if o not in before]
        for o in new:
            if o.type != 'MESH':
                bpy.data.objects.remove(o, do_unlink=True)
        _IMPORTED[key] = {o.name: o for o in new if o.name in bpy.data.objects and o.type == 'MESH'}
    return _IMPORTED[key]


def build_model(name):
    pack, rel, keep, kind = MODELS[name]
    obs = import_file(pack, rel)
    files = pack_files(pack)
    parts = [obs[k] for k in (keep or list(obs))]
    copies = []
    for o in parts:   # (a copy: a pack object can serve two models)
        c = o.copy()
        c.data = o.data.copy()
        bpy.context.scene.collection.objects.link(c)
        c.matrix_world = o.matrix_world.copy()
        for s in c.material_slots:
            diff, opa, nrm = find_maps(s.material, files)
            if diff:
                mn = s.material.name.split('.')[0] if s.material else 'm'
                bark = mn in BARK or 'trunk' in mn.lower() or 'bark' in mn.lower()
                s.material = material(f'tree_{pack[:12]}_{mn}', diff, opa, nrm, bark, None if bark else TINT.get(pack))
        copies.append(c)
    bpy.ops.object.select_all(action='DESELECT')
    for c in copies:
        c.select_set(True)
    bpy.context.view_layer.objects.active = copies[0]
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    if len(copies) > 1:
        bpy.ops.object.join()
    ob = bpy.context.view_layer.objects.active
    vs = [v.co for v in ob.data.vertices]
    # the foot: the trunk's centre at the lowest point
    zmin = min(v.z for v in vs)
    low = [v for v in vs if v.z < zmin + 0.4] or vs
    foot = Vector((sum(v.x for v in low) / len(low), sum(v.y for v in low) / len(low), zmin))
    for v in ob.data.vertices:
        v.co -= foot
    ob.data.update()
    ob.name = 'tpl_' + name
    ob['kind'] = kind
    ob['height'] = ob.dimensions.z
    return ob


def load(names):
    out = {n: build_model(n) for n in names}
    for objs in _IMPORTED.values():   # the imported originals are not needed once copied
        for o in objs.values():
            if o.name in bpy.data.objects:
                bpy.data.objects.remove(o, do_unlink=True)
    return out


if __name__ == '__main__' and 'sheet' in sys.argv:
    out = sys.argv[-1]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    names = sys.argv[sys.argv.index('--names') + 1].split(',') if '--names' in sys.argv else list(MODELS)
    obs = load(names)
    x = 0.0
    for n, ob in obs.items():
        s = 10.0 / max(ob.dimensions.z, 1e-3)
        ob.scale = (s, s, s)
        ob.location = (x, 0, 0)
        print('MODEL', n, ob['kind'], 'h', round(ob['height'], 2), 'tris', sum(len(p.vertices) - 2 for p in ob.data.polygons))
        x += 8.0
    bpy.ops.mesh.primitive_plane_add(size=400, location=(x / 2, 0, 0))
    cam = bpy.data.objects.new('cam', bpy.data.cameras.new('cam'))
    sc.collection.objects.link(cam)
    cam.data.type = 'ORTHO'
    cam.data.ortho_scale = x + 2
    cam.location = (x / 2 - 4.0, -60, 5.5)
    cam.rotation_euler = (1.5708, 0, 0)
    sc.camera = cam
    sun = bpy.data.objects.new('sun', bpy.data.lights.new('sun', 'SUN'))
    sun.data.energy = 4
    sun.rotation_euler = (0.8, 0.2, 0.6)
    sc.collection.objects.link(sun)
    w = bpy.data.worlds.new('w')
    sc.world = w
    w.use_nodes = True
    w.node_tree.nodes['Background'].inputs['Color'].default_value = (0.45, 0.6, 0.85, 1)
    sc.render.engine = 'CYCLES'
    sc.cycles.samples = 24
    sc.render.threads_mode = 'FIXED'
    sc.render.threads = 4
    sc.render.resolution_x, sc.render.resolution_y = 160 * len(obs), 240
    sc.render.filepath = out
    bpy.ops.render.render(write_still=True)
