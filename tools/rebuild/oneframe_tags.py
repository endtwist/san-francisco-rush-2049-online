"""the re-slice proof for tools/rebuild/oneframe.py: every object of the remaster collection and the original piece it replaces
(n64_tex: the original's texture key, n64_piece: its piece, n64_seg: the collision segment nearest to it), written as a table

  Blender --background --disable-autoexec REMASTER.blend --python tools/rebuild/oneframe_tags.py -- OUT.tsv
"""
import sys
from collections import Counter

import bpy

out = sys.argv[sys.argv.index('--') + 1]
col = bpy.data.collections['remaster']
base = {o.name for o in bpy.data.collections['n64_base'].objects}
rows, missing, unknown = [], [], []
for ob in sorted(col.objects, key=lambda o: o.name):
    if 'replaces' not in ob:
        missing.append(ob.name)
        continue
    if ob['replaces'] not in base:
        unknown.append(ob.name)
    rows.append((ob.name, ob.type, ob['replaces'], ob['n64_tex'], ob['n64_piece'], ob['n64_seg'], ob.get('replaces_all', '')))
covered = {r[2] for r in rows} | {n for r in rows for n in r[6].split(',') if n}
dropped = sorted(base - covered)
with open(out, 'w') as f:
    f.write('object\ttype\treplaces\tn64_tex\tn64_piece\tn64_seg\treplaces_all\n')
    for r in rows:
        f.write('\t'.join(str(x) for x in r) + '\n')
print('TAGS objects', len(rows), 'untagged', len(missing), 'unknown source', len(unknown))
print('TAGS base pieces', len(base), 'replaced', len(base & covered), 'not replaced', len(dropped))
print('TAGS segments', len({r[5] for r in rows}), Counter(r[5] for r in rows).most_common(5))
for n in dropped:
    print('NOT_REPLACED', n)
