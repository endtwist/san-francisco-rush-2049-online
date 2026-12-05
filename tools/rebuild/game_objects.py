"""tools/rebuild/game_objects.py -- which of the stretch's pieces are game objects, from the game's own data (not their look): a piece is
static track geometry when its triangles are TRACK4's venue display lists (tools/content/meshes/track4_mesh.json: the level's own
streams, walked by tools/content/track_mesh.py); otherwise object or effect code draws it -- a prop-catalog record
(track4_props_mesh.json: coins, cones), a path-animated object (game/objects/assets/track4_anim_paths.json: TROLLEYNT, GONDOLA2,
F1FLAG / F2FLAG, SPOTLIGHT ...), the countdown quad (game/audio/race_countdown_numbers_draw.c) or an effect. Writes the audit as JSON.

  Blender --background BASE.blend --python tools/rebuild/game_objects.py -- OUT.json
"""
import json
import math
import os
import sys

import bpy

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import common as C  # noqa: E402

out = sys.argv[sys.argv.index('--') + 1]
S = C.Space(C.load_layout())
ROOT = C.ROOT
M = os.path.join(ROOT, 'tools', 'content', 'meshes')
props = json.load(open(os.path.join(M, 'track4_props_mesh.json')))
paths = json.load(open(os.path.join(ROOT, 'game', 'objects', 'assets', 'track4_anim_paths.json')))['paths']
P = [(r['name'], k['pos']) for r in paths for k in (r.get('keys') or [])]
I = [(i['name'], i['position']) for i in props['instances']]
res = {}
for o in bpy.data.collections['n64_base'].objects:
    key = o['n64_tex']
    mw = o.matrix_world
    cs = []
    for p in o.data.polygons:
        vs = [S.game(tuple(mw @ o.data.vertices[i].co)) for i in p.vertices]
        cs.append([sum(v[k] for v in vs) / len(vs) for k in range(3)])
    cen = [sum(c[k] for c in cs) / len(cs) for k in range(3)]
    near_path = min(((math.dist(cen, q), n) for n, q in P), default=(1e9, ''))
    near_inst = min(((math.dist(cen, q), n) for n, q in I), default=(1e9, ''))
    res[o.name] = {'key': key.lower(), 'tris': len(cs), 'game_object': C.is_game_object(key, cs),
                   'key_in_venue': C.venue_static()[1].get(key.upper(), key.upper()) in C.venue_static()[0],
                   'nearest_path_object': [near_path[1], round(near_path[0], 1)],
                   'nearest_prop_record': [near_inst[1], round(near_inst[0], 1)], 'centre_ft': [round(x, 1) for x in cen]}
json.dump(res, open(out, 'w'), indent=1, sort_keys=True)
byk = {}
for n, r in res.items():
    byk.setdefault(r['key'], []).append(r)
for k, rs in sorted(byk.items()):
    ng = sum(1 for r in rs if r['game_object'])
    if ng:
        print('GAME OBJECT', k, '%d of %d pieces not the venue\'s geometry;' % (ng, len(rs)), 'key in venue:', rs[0]['key_in_venue'],
              'nearest path object', min((r['nearest_path_object'] for r in rs), key=lambda x: x[1]),
              'nearest prop', min((r['nearest_prop_record'] for r in rs), key=lambda x: x[1]))
