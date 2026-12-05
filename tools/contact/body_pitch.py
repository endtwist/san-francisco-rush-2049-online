"""tools/contact/body_pitch.py -- the player's car's body as render2 drew it, field by field: its pitch and roll (degrees) and their change
from the field before, for runs side by side (a landing before and after a change).

  python3 -I tools/contact/body_pitch.py FIRST:LAST NAME=RUN_DIR [NAME=RUN_DIR ...] [--md OUT.md]

RUN_DIR: tools/contact/replay.sh r2 captured every field (r2_f<field>.json: each car's model -> world as drawn). The player's car: the car
record nearest the eye. The page draws a game frame twice, so a field can repeat the one before it.
"""
import json
import os
import sys

import numpy as np


def angles(world):
    m = np.array(world, float).reshape(4, 4)   # rows: the model's x, y, z axes and its place (column major)
    x, z = m[0, :3] / np.linalg.norm(m[0, :3]), m[2, :3] / np.linalg.norm(m[2, :3])
    return np.degrees(np.arcsin(np.clip(z[1], -1, 1))), np.degrees(np.arcsin(np.clip(x[1], -1, 1)))


def series(d, f0, f1):
    out = {}
    for f in range(f0, f1 + 1):
        p = os.path.join(d, f'r2_f{f:06d}.json')
        if not os.path.exists(p):
            continue
        j = json.load(open(p))
        eye = np.array(j['eye'])
        cars = [c for c in j['cars'] if c.get('world')]
        if not cars:
            continue
        c = min(cars, key=lambda c: np.linalg.norm(np.array(c['world'][12:15]) - eye))
        out[f] = angles(c['world'])
    return out


def main():
    a = [x for x in sys.argv[1:]]
    md = None
    if '--md' in a:
        md = a[a.index('--md') + 1]
        del a[a.index('--md'):a.index('--md') + 2]
    f0, f1 = (int(v) for v in a[0].split(':'))
    runs = [x.split('=', 1) for x in a[1:]]
    S = {n: series(d, f0, f1) for n, d in runs}
    head = '| field | ' + ' | '.join(f'{n} pitch | {n} change | {n} roll' for n, _ in runs) + ' |'
    lines = [head, '|' + '---|' * (1 + 3 * len(runs))]
    worst = {n: 0.0 for n, _ in runs}
    for f in range(f0, f1 + 1):
        cells = [str(f)]
        for n, _ in runs:
            s = S[n]
            if f not in s:
                cells += ['', '', '']
                continue
            ch = s[f][0] - s[f - 1][0] if f - 1 in s else float('nan')
            if np.isfinite(ch):
                worst[n] = max(worst[n], abs(ch))
            cells += [f'{s[f][0]:+.1f}', f'{ch:+.1f}' if np.isfinite(ch) else '', f'{s[f][1]:+.1f}']
        lines.append('| ' + ' | '.join(cells) + ' |')
    lines.append('')
    lines.append('largest pitch change from one field to the next (deg): ' + ', '.join(f'{n} {worst[n]:.1f}' for n, _ in runs))
    text = '\n'.join(lines)
    print(text)
    if md:
        open(md, 'w').write(text + '\n')


if __name__ == '__main__':
    main()
