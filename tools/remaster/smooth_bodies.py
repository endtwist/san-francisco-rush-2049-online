#!/usr/bin/env python3
"""Smoothing data for the N64 car bodies: per-corner normals with a crease angle, and which edges may curve.

  smooth_bodies.py [--crease 40] [--allow CAR4,CAR10,...] [--out Rush2049-Mac/Resources/models/body_smoothing.json]

The renderer rounds an N64 car body (CAR<n>FRAME1 level 0 and its environment-map shell CAR<n>SHEEN) with PN triangles
(curved point-normal triangles, Vlachos et al. 2001), tessellated on the CPU each frame from the triangles the game drew
(RHLEBodySmoothing.swift). The game's s, t, colour and fog of each triangle are interpolated linearly over its sub-triangles, so
the textures stay where the N64 puts them; only the positions move. What it needs from the whole body, which one frame does not
hold (the game culls back faces), is written here from the extracted bodies (tools/content/meshes/car_NN_mesh.json, model space,
1/16 ft):

- vertices: each distinct position with its normals, one per smoothing group. A group is the faces around the position joined
  through edges whose faces meet at less than the crease angle; its normal is their angle-weighted mean. A triangle corner takes
  the group normal nearest its face normal (the same rule in the renderer), so a sharp edge keeps two normals and stays sharp.
- curved_edges: the edges whose two ends take the same normals from the faces on both sides. Only these curve (PN control
  points from the normals); every other edge stays straight on both sides, so shared edges match and nothing cracks.
- allow: the cars drawn smoothed (object prefix CAR<n>), chosen by review; RUSH_SMOOTH_CARS overrides it in the app.

ROM: none (reads the extracted car meshes in the repository)
"""
import argparse, json, math, os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..'))
CARS = 13


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(a):
    n = math.sqrt(dot(a, a))
    return (a[0] / n, a[1] / n, a[2] / n) if n > 0 else (0.0, 0.0, 0.0)


def body_triangles(car):
    """The FRAME1 level-0 triangles of car `car` (0..12) as integer position triples, degenerate ones left out."""
    mesh = json.load(open(os.path.join(ROOT, 'tools/content/meshes/car_%02d_mesh.json' % car)))
    report = json.load(open(os.path.join(ROOT, 'assets/cars/car_%02d/report.json' % car)))
    out = []
    for t in mesh['triangles'][:report['body_tris']]:
        p = tuple(tuple(int(round(c)) for c in v) for v in t['p'])
        if len(set(p)) == 3 and dot(*(2 * [cross(sub(p[1], p[0]), sub(p[2], p[0]))])) > 0:
            out.append(p)
    return out


def corner_angle(tri, k):
    a, b, c = tri[k], tri[(k + 1) % 3], tri[(k + 2) % 3]
    u, v = unit(sub(b, a)), unit(sub(c, a))
    return math.acos(max(-1.0, min(1.0, dot(u, v))))


def pick(groups, face_normal):
    """The group (index) whose normal is nearest the face normal: the renderer's rule."""
    return max(range(len(groups)), key=lambda g: dot(groups[g], face_normal))


def smoothing(tris, crease_deg):
    cos_crease = math.cos(math.radians(crease_deg))
    normals = [unit(cross(sub(t[1], t[0]), sub(t[2], t[0]))) for t in tris]
    at = {}                                                   # position -> [(face, corner)]
    for f, t in enumerate(tris):
        for k, p in enumerate(t):
            at.setdefault(p, []).append((f, k))
    edge_faces = {}
    for f, t in enumerate(tris):
        for k in range(3):
            edge_faces.setdefault(frozenset((t[k], t[(k + 1) % 3])), []).append(f)
    group_normals = {}
    for p, corners in at.items():
        faces = [f for f, _ in corners]
        parent = {f: f for f in faces}

        def root(f):
            while parent[f] != f:
                parent[f] = parent[parent[f]]
                f = parent[f]
            return f
        for f in faces:                                       # join faces across their edges at p that are not creases
            t = tris[f]
            for q in t:
                if q == p:
                    continue
                for g in edge_faces.get(frozenset((p, q)), []):
                    if g != f and g in parent and dot(normals[f], normals[g]) >= cos_crease:
                        parent[root(f)] = root(g)
        sums = {}
        for f, k in corners:
            w = corner_angle(tris[f], k)
            s = sums.setdefault(root(f), [0.0, 0.0, 0.0])
            for i in range(3):
                s[i] += w * normals[f][i]
        group_normals[p] = [unit(tuple(s)) for s in sums.values()]
    corner_normal = {}                                        # (face, corner) -> group normal, by the renderer's rule
    for f, t in enumerate(tris):
        for k, p in enumerate(t):
            corner_normal[(f, k)] = group_normals[p][pick(group_normals[p], normals[f])]
    curved = set()
    for e, faces in edge_faces.items():
        a, b = tuple(e)
        ends = []
        for f in faces:
            t = tris[f]
            ends.append((corner_normal[(f, t.index(a))], corner_normal[(f, t.index(b))]))
        if all(x == ends[0] for x in ends):
            curved.add((a, b))
    return group_normals, curved


def car_entry(car, crease_deg):
    tris = body_triangles(car)
    groups, curved = smoothing(tris, crease_deg)
    order = sorted(groups)
    index = {p: i for i, p in enumerate(order)}
    return {'object': 'CAR%dFRAME1' % (car + 1), 'lod': 0, 'triangles': len(tris),
            'vertices': [[list(p), [[round(c, 6) for c in n] for n in groups[p]]] for p in order],
            'curved_edges': sorted(sorted((index[a], index[b])) for a, b in curved)}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--crease', type=float, default=40.0, help='crease angle in degrees: faces meeting at more stay sharp')
    ap.add_argument('--allow', default='', help='comma-separated CAR<n> prefixes drawn smoothed (review decides)')
    ap.add_argument('--out', default=os.path.join(ROOT, 'Rush2049-Mac/Resources/models/body_smoothing.json'))
    a = ap.parse_args()
    doc = {'generator': 'tools/remaster/smooth_bodies.py', 'crease_degrees': a.crease,
           'allow': [x for x in a.allow.split(',') if x],
           'bodies': [car_entry(c, a.crease) for c in range(CARS)]}
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, 'w') as f:
        json.dump(doc, f, separators=(',', ':'))
        f.write('\n')
    for b in doc['bodies']:
        sharp = sum(len(v[1]) > 1 for v in b['vertices'])
        print('%-11s %3d triangles, %3d positions (%3d with a crease), %3d curved edges'
              % (b['object'], b['triangles'], len(b['vertices']), sharp, len(b['curved_edges'])))
    print('wrote %s (crease %.0f degrees, allow %s)' % (a.out, a.crease, doc['allow'] or 'none'))


if __name__ == '__main__':
    main()
