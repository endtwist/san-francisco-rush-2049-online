"""tools/rebuild/structures.py -- the stretch's structures, not its textures: the original's pieces of the facade and prop keys (the
game objects left out: common.is_game_object) split into individual buildings, and each face's role in its building.

Buildings (phase 1e). Pieces join one building only when they are the same lot: the same texture (a texture change is a lot
change), touching (a shared or touching corner, within 0.6 m), no roofline step between them (their tops within 1.5 m, unless one
stands on the other inside its outline: a stacked storey), and no wall-plane break (two touching pieces facing the same way whose
walls stand more than 0.5 m apart are two fronts). Pairs identified by hand (HAND: d086 the podium of the 33e8 civic block) join
across their textures.

Face roles (phase 1f: every street, not only the course). A face is a street face when the venue's own road, pavement or plaza
geometry (the original's flat polygons of those textures, the stretch's too) lies in front of it within 18 m, nearer than any wall
-- at its middle and at least one of two points 0.6 of the way to its ends (street_ahead, oneframe.structure_roles): a corner
house's face on a cross street the course does not use is a street facade. A large lone face (100 m2 or more, against no other
wall) the game lays the texture's whole facade on (its full height) is a facade too. A face the same as another piece's face of
the same texture (the same plane and outline: the game draws it twice) is 'duplicate' and built once, on the first piece.
A face's outside is the side the game draws it on (its winding; the original's pieces are drawn back-face culled: 78
of the 87 built pieces' winding agrees with the street side the game's ground query finds). Against the game's road centreline,
the whole lap (keepout_flags.py --road): a face is a street face when the road near it (within 1.5 times its nearest distance,
plus 15 m) lies in front of it (within 60 degrees of its outside); a side when it lies across it; a back when it lies behind
it. The building's main facade is its largest face with the course in front, else its largest street face, else its largest face (a wall the game draws faces
someone on the course); every other face is read against that front -- facing the road too, or the
front's way, a street face; across it a side; turned from it a back. A face with another piece's wall within 1.2 m in front of it
is a party wall. Roofs face up, soffits down. The builder (oneframe_facade2.build) puts the texture's features on street faces only; side,
back and party walls are the plain wall in the wall's colour (a 2049 structure's sides keep its collars and ledges, which wrap its
corners).

  import structures; structures.analyse(...)                    (oneframe.py's phase 1b build: roles for the builder)
  Blender --background SCENE.blend --python tools/rebuild/structures.py -- OUT_DIR IDENTIFY_DIR
        (writes IDENTIFY_DIR/STRUCTURES.md from OUT_DIR/structures.json, which the build wrote)
"""
import json
import math
import os
import sys

from mathutils import Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

# pieces identified by hand as one building across their textures
HAND = [({0xd086f93477b1c34c, 0x33e8f37f8cd3c0bd}, 'S-d086: the civic block, d086 its cast-concrete podium, 33e8 its dressed-stone upper part')]
LONE_FACADE_M2 = 100.0   # m2: a face this large with the texture's full facade on it, against no other wall, is a facade
ROLE_ORDER = ['main facade', 'street', 'side', 'back', 'party']


def _area(pts, nn):
    if len(pts) < 3:
        return 0.0
    s = Vector()
    for i in range(len(pts)):
        s += pts[i].cross(pts[(i + 1) % len(pts)])
    return abs(s.dot(nn)) / 2


def analyse(pieces, road, face_groups2, convex_hull, ray=None, street_ahead=None):
    """pieces: [(object, key int)]; road: [Vector] the road centreline in Blender metres (densified); ray(origin, dir, dist, ob) ->
    distance or None against every piece but ob; street_ahead(pts, n, ob) -> the distance to the venue's road or pavement in front
    of the face (any street, not only the course), or None. Returns {'buildings': [...], 'roles': {piece name: [role per
    face_groups2 face]}}"""
    info = []
    for o, k in pieces:
        mw = o.matrix_world
        vs = [mw @ v.co for v in o.data.vertices]
        if not vs:
            continue
        faces = []
        for g in face_groups2(o):
            h = convex_hull(g['uv'])
            faces.append((g, [g['O'] + g['T'] * u + g['B'] * v for u, v in h]))
        walls = [(g, p) for g, p in faces if abs(g['n'].z) <= 0.7 and len(p) >= 3]
        dom = max(walls, key=lambda gp: _area(gp[1], gp[0]['n']))[0]['n'] if walls else None
        info.append({'o': o, 'k': k, 'vs': vs, 'faces': faces, 'dom': dom,
                     'lo': Vector([min(v[i] for v in vs) for i in range(3)]), 'hi': Vector([max(v[i] for v in vs) for i in range(3)])})
    n = len(info)
    par = list(range(n))

    def find(i):
        while par[i] != i:
            par[i] = par[par[i]]
            i = par[i]
        return i

    def touch(a, b):
        la, ha, lb, hb = a['lo'], a['hi'], b['lo'], b['hi']
        if any(la[i] > hb[i] + 0.6 or lb[i] > ha[i] + 0.6 for i in range(3)):
            return False
        return any((p - q).length < 0.6 for p in a['vs'][::max(1, len(a['vs']) // 60)] for q in b['vs'])

    def stacked(a, b):   # (one's foot on the other's top, inside its outline)
        for x, y in ((a, b), (b, a)):
            if abs(x['lo'].z - y['hi'].z) < 0.6 and all(y['lo'][i] - 0.6 <= (x['lo'][i] + x['hi'][i]) / 2 <= y['hi'][i] + 0.6 for i in (0, 1)):
                return True
        return False

    def plane_break(a, b):
        if a['dom'] is None or b['dom'] is None or a['dom'].dot(b['dom']) < 0.95:
            return False
        ca = sum(a['vs'], Vector()) / len(a['vs'])
        cb = sum(b['vs'], Vector()) / len(b['vs'])
        return abs((cb - ca).dot(a['dom'])) > 0.5

    hand_of = {}
    for i, a in enumerate(info):
        for j in range(i + 1, n):
            b = info[j]
            hand = next((h for h in HAND if a['k'] in h[0] and b['k'] in h[0] and a['k'] != b['k']), None)
            if a['k'] != b['k'] and hand is None:
                continue
            if not touch(a, b):
                continue
            if hand is None:
                if abs(a['hi'].z - b['hi'].z) > 1.5 and not stacked(a, b):
                    continue
                if plane_break(a, b):
                    continue
            par[find(i)] = find(j)
            if hand:
                hand_of[i] = hand_of[j] = hand[1]
    groups = {}
    for i in range(n):
        groups.setdefault(find(i), []).append(i)

    rxy = [(p.x, p.y) for p in road]

    def role_of(c, nn):
        nh = Vector((nn.x, nn.y, 0))
        if nh.length < 1e-6:
            return 'side', 0.0, 0.0
        nh.normalize()
        ds = [(math.hypot(x - c.x, y - c.y), x, y) for x, y in rxy]
        dmin = min(ds)[0] if ds else 1e9
        best = -2.0
        for d, x, y in ds:
            if 1e-3 < d <= dmin * 1.5 + 15.0:
                best = max(best, ((x - c.x) * nh.x + (y - c.y) * nh.y) / d)
        return ('street' if best > 0.5 else ('side' if best > -0.3 else 'back')), best, dmin

    # (the original's doubled faces: a face of one piece the same as a face of another piece of the same texture -- the same plane,
    # the same outline: the game draws it twice, once per piece. It is built once, on the first piece; on the others it is
    # 'duplicate', not built -- two facades built in each other shade and hide each other's walls: 7e86 B003, 8b83 B000 / B005)
    # (phase 1h: of a doubled face the one built is the whole one -- the original draws some faces once whole and once as one of its
    # triangles (8b83 B098: the 8b83_000 piece is the lower right triangle of the front that its stretch copy _s062 draws whole); the
    # outline's bounding box is the same, so the larger face is kept and the triangle is the duplicate, whichever piece comes first)
    dupf = set()
    firsts = []
    for i, a in enumerate(info):
        for fi, (g, pts) in enumerate(a['faces']):
            if len(pts) < 3 or abs(g['n'].z) > 0.7:
                continue
            lo = Vector([min(p[k] for p in pts) for k in range(3)])
            hi = Vector([max(p[k] for p in pts) for k in range(3)])
            ar = _area(pts, g['n'])
            hit = next((j for j, (k2, i2, n2, lo2, hi2, ar2, fi2) in enumerate(firsts) if k2 == a['k'] and i2 != i and n2.dot(g['n']) > 0.995
                        and (lo - lo2).length < 0.3 and (hi - hi2).length < 0.3), None)
            if hit is None:
                firsts.append((a['k'], i, g['n'], lo, hi, ar, fi))
            elif ar > firsts[hit][5] * 1.2:
                dupf.add((firsts[hit][1], firsts[hit][6]))
                firsts[hit] = (a['k'], i, g['n'], lo, hi, ar, fi)
            else:
                dupf.add((i, fi))

    roles = {}
    blds = []
    for bi, (r, idx) in enumerate(sorted(groups.items(), key=lambda kv: (-len(kv[1]), min(info[i]['o'].name for i in kv[1])))):
        fl = []
        walls = []
        for i in idx:
            a = info[i]
            rl = []
            for fi, (g, pts) in enumerate(a['faces']):
                nn = g['n']
                if len(pts) < 3:
                    rl.append('none')
                elif (i, fi) in dupf:
                    rl.append('duplicate')
                elif nn.z > 0.7:
                    rl.append('roof')
                elif nn.z < -0.7:
                    rl.append('soffit')
                else:
                    c = sum(pts, Vector()) / len(pts)
                    rr, cs, dmin = role_of(c, nn)
                    party = False
                    if ray is not None:
                        zlo, zhi = min(p.z for p in pts), max(p.z for p in pts)
                        hits = 0
                        for s_ in (0.3, 0.5, 0.7):
                            q = c.copy()
                            q.z = zlo + (zhi - zlo) * s_
                            hits += ray(q + nn * 0.05, nn, 1.2, a['o']) is not None
                        party = hits >= 2
                    sa = street_ahead(pts, nn, a['o']) if street_ahead is not None else None
                    if sa is not None:
                        rr = 'street'
                    rl.append(rr)
                    # (the whole facade on it: the texture's full height laid up the face -- its vertical uv axis spans 0.9 of a tile)
                    ax = [x for u_, v_ in g['uv'] for x in ((v_,) if abs(g['B'].z) >= abs(g['T'].z) else (u_,))]
                    full = bool(ax) and max(ax) - min(ax) >= 0.9
                    f = [a['o'].name, '%016x' % a['k'], fi, rr, round(_area(pts, nn), 1), [round(x, 2) for x in nn], round(cs, 2), round(dmin, 1),
                         None if sa is None else round(sa, 1), full]
                    fl.append(f)
                    walls.append((f, nn, party))
            roles[a['o'].name] = rl
        # (the building's front: its largest face with the road in front of it, else its largest face -- a
        # wall the game draws faces someone on the course; then each other face by the way it stands to that front: facing the road
        # too, or the front's way, a street face; across it a side; turned from it a back; a wall against another piece a party wall)
        if walls:
            # (the front: the largest face looking at the course, else the largest looking at any street, else the largest)
            course = [w for w in walls if w[0][6] > 0.5 and not w[2]]
            anyst = [w for w in walls if w[0][8] is not None and not w[2]]
            main = max(course or anyst or [w for w in walls if not w[2]] or walls, key=lambda w: w[0][4])
            nm = Vector((main[1].x, main[1].y, 0)).normalized() if Vector((main[1].x, main[1].y, 0)).length > 1e-6 else Vector((1, 0, 0))
            for f, nn, party in walls:
                nh = Vector((nn.x, nn.y, 0))
                rel = nh.normalized().dot(nm) if nh.length > 1e-6 else 0.0
                if f is main[0]:
                    rr = 'main facade'
                elif party:
                    rr = 'party'
                elif f[6] > 0.35 or f[8] is not None or rel > 0.5:
                    rr = 'street'
                elif f[9] and f[4] >= LONE_FACADE_M2:   # (a large lone face the game lays the whole facade on is a facade)
                    rr = 'street'
                elif rel >= -0.5:
                    rr = 'side'
                else:
                    rr = 'back'
                f[3] = rr
                roles[f[0]][f[2]] = rr
        allv = [v for i in idx for v in info[i]['vs']]
        lo = Vector([min(v[i] for v in allv) for i in range(3)])
        hi = Vector([max(v[i] for v in allv) for i in range(3)])
        blds.append({'id': 'B%03d' % bi, 'keys': sorted({'%016x' % info[i]['k'] for i in idx}), 'pieces': sorted(info[i]['o'].name for i in idx),
                     'size_m': [round(x, 1) for x in (hi - lo)], 'lo': [round(x, 2) for x in lo], 'hi': [round(x, 2) for x in hi],
                     'hand': next((hand_of[i] for i in idx if i in hand_of), ''), 'faces': fl})
    return {'buildings': blds, 'roles': roles}


def densify(pts, step=3.0, gap=40.0):
    """the road's segment centres joined into a line every `step` m (consecutive centres further than `gap` apart are not joined)"""
    out = []
    for a, b in zip(pts, pts[1:]):
        d = (b - a).length
        out.append(a)
        if d < gap:
            k = int(d / step)
            out += [a.lerp(b, (j + 1) / (k + 1)) for j in range(k)]
    if pts:
        out.append(pts[-1])
    return out


def write_md(js, idd):
    CLASS = {}
    for ln in open(os.path.join(idd, 'INDEX.md')):
        if ln.startswith('| ') and len(ln.split('|')) > 6:
            c = [x.strip() for x in ln.split('|')]
            if len(c[1]) == 16:
                CLASS[c[1]] = (c[2], c[-2])
    rows = []
    for b in js['buildings']:
        ks = b['keys']
        what = ' + '.join('%s (%s)' % (CLASS.get(k, ('?', '?'))[0][:90], CLASS.get(k, ('?', '?'))[1]) for k in ks)
        cnt = {}
        for f in b['faces']:
            cnt[f[3]] = cnt.get(f[3], 0) + 1
        roles = ', '.join('%d %s' % (v, k) for k, v in sorted(cnt.items(), key=lambda kv: ROLE_ORDER.index(kv[0]) if kv[0] in ROLE_ORDER else 9))
        rows.append('| %s | %d | %s | %.0f x %.0f x %.0f m | %s%s | %s |' % (b['id'], len(b['pieces']), ', '.join(k[:4] for k in ks), *b['size_m'],
                    what, (' **' + b['hand'] + '**') if b['hand'] else '', roles))
    nb = len(js['buildings'])
    hdr = ['# Structures (phase 1f)', '',
           'The stretch\'s facade and prop pieces split into individual buildings by tools/rebuild/structures.py (game objects left out):',
           'pieces join one building only when they are one lot -- the same texture, touching (within 0.6 m), no roofline step between',
           'them (tops within 1.5 m, or one stacked on the other), no wall-plane break (fronts facing the same way more than 0.5 m apart',
           'are two buildings). d086 and 33e8 are joined by hand (the civic block: d086 its podium, 33e8 its stone upper part).', '',
           'Face roles (phase 1f): a face\'s outside is the side the game draws it on (its winding). A **street** face has the venue\'s road,',
           'pavement or plaza in front of it within 18 m, nearer than any wall (any street, not only the course), or the course\'s',
           'centreline in front (within 70 degrees), or faces the front\'s way, or is a large lone face (100 m2+) carrying the texture\'s',
           'whole facade; the **main facade** is the largest face toward the course, else the largest street face, else the largest',
           'face; a **side** stands across the front, a **back**',
           'is turned from it; a **party** wall has another piece\'s wall within 1.2 m in front. The builder puts the texture\'s features',
           'on street faces only; side, back and party walls are the plain wall in its colour (a 2049 structure\'s collars and ledges wrap',
           'onto its sides). Per-face detail (piece, face, role, area, outside normal, the road\'s direction cosine, its distance):',
           '../../phase1f/structures.json. Each building\'s 3/4 view beside the original GL frame: ../../phase1f/review/structures/<id>.png. Doubled faces (the game draws them twice) are built once.', '',
           '%d buildings from %d pieces.' % (nb, sum(len(b['pieces']) for b in js['buildings'])), '',
           '| building | pieces | keys | size | what it is (key: identification, class) | face roles |', '|---|---|---|---|---|---|']
    open(os.path.join(idd, 'STRUCTURES.md'), 'w').write('\n'.join(hdr + rows) + '\n')
    print('STRUCTURES', nb, 'buildings')


if __name__ == '__main__':
    a = sys.argv[sys.argv.index('--') + 1:]
    write_md(json.load(open(os.path.join(a[0], 'structures.json'))), a[1])
