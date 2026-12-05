"""tools/rebuild/oneframe_replaced.py -- the one-frame scene's hide list for the game (hle_rebuild.c): every triangle of every original
piece the scene replaces (base.blend's n64_base collection: all 329 pieces are replaced, oneframe_tags.py), as its texture key and
its centroid in the game's world (feet).

  Blender --background --disable-autoexec BASE.blend --python tools/rebuild/oneframe_replaced.py -- OUT.bin

OUT.bin: 'RPL1', u32 count, then per triangle u64 texture key, f32 x, y, z (little-endian). The game hides an N64 world triangle of the
same key whose centroid lies within 0.25 ft of one of these (the dump's positions are 1/16 ft: the same triangle, not a neighbour).
"""
import os
import struct
import sys

import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C  # noqa: E402

out = sys.argv[sys.argv.index('--') + 1]
S = C.Space(C.load_layout())
recs = []
kept = 0
for o in bpy.data.collections['n64_base'].objects:
    key = int(o['n64_tex'], 16)
    if key in C.KEEP_ORIGINAL:   # (the game draws these itself: common.py)
        kept += 1
        continue
    mw = o.matrix_world
    cs = []
    for p in o.data.polygons:
        vs = [S.game(tuple(mw @ o.data.vertices[i].co)) for i in p.vertices]
        cs.append([sum(v[k] for v in vs) / len(vs) for k in range(3)])
    if C.is_game_object(o['n64_tex'], cs):   # (a game object: the game draws it, never hidden -- common.is_game_object)
        kept += 1
        continue
    for c in cs:
        recs.append(struct.pack('<Qfff', key, *c))
with open(out, 'wb') as f:
    f.write(b'RPL1' + struct.pack('<I', len(recs)) + b''.join(recs))
print('REPLACED', len(recs), 'triangles of', len(bpy.data.collections['n64_base'].objects) - kept, 'pieces ->', out, '; kept as the original (KEEP_ORIGINAL and game objects):', kept)
