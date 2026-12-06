"""Shared paths and helpers for the hand-remastered objects (rebuild-assets/objects/<id>/).

World frame: the stretch scene's Blender frame (rebuild-assets/oneframe/ingame/base.blend and remaster.blend): metres, +Z up.
Nothing here imports bpy at module level, so plain Python tools can use it too."""
import json
import math
import os

WT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
OBJ_ROOT = os.path.join(WT, 'rebuild-assets', 'objects')
BASE_BLEND = os.path.join(WT, 'rebuild-assets', 'oneframe', 'ingame', 'base.blend')        # read only
SCENE_BLEND = os.path.join(WT, 'rebuild-assets', 'oneframe', 'ingame', 'remaster.blend')   # read only: the night-lit stretch
GL_DIR = os.path.join(WT, 'rebuild-assets', 'ingame', 'captures', 'gl')
PACK_TEX = os.path.join(WT, 'Rush2049-Mac', 'Resources', 'pack', 'textures')
CAM_DIR = os.path.join(WT, 'tools', 'rebuild')
VIEWER = os.path.expanduser('~/Downloads/rush-rebuild-review/viewer')
VIEWER_DATA = os.path.join(VIEWER, 'data')
OBJECTS_JSON = os.path.join(VIEWER_DATA, 'objects.json')
FIELDS = [1150, 1381, 1387, 1429, 1495, 1600]
FT = 0.3048


def obj_dir(oid):
    return os.path.join(OBJ_ROOT, oid)


def record_path(oid):
    return os.path.join(obj_dir(oid), 'record.json')


def load_record(oid):
    p = record_path(oid)
    return json.load(open(p)) if os.path.exists(p) else {'id': oid}


def save_record(oid, rec):
    os.makedirs(obj_dir(oid), exist_ok=True)
    with open(record_path(oid), 'w') as f:
        json.dump(rec, f, indent=1)


def _layout_origin():
    L = json.load(open(os.path.join(CAM_DIR, 'track4_layout.json')))
    return L['origin']


def game_to_world(p, O=None):
    """game feet (x east, y up, z south; track origin) -> scene metres"""
    O = O or _layout_origin()
    return (-(p[0] - O[0]) * FT, -(p[2] - O[2]) * FT, (p[1] - O[1]) * FT)


def camera(field):
    """(eye, x, y, z axes as tuples, fovY) for a reference field in the scene frame; z points backwards (Blender camera)"""
    C = json.load(open(os.path.join(CAM_DIR, 'oneframe_camera_f%d.json' % field)))
    O = _layout_origin()
    e = C['eye']
    eye = game_to_world((-e[0] / FT, e[1] / FT, e[2] / FT), O)   # the camera files hold r2 metres; as analyse.py does
    f, u = C['forward'], C['up']

    def nrm(v):
        n = math.sqrt(sum(c * c for c in v))
        return tuple(c / n for c in v)

    def cross(a, b):
        return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
    fwd = nrm((f[0], -f[2], f[1]))
    up = nrm((u[0], -u[2], u[1]))
    z = tuple(-c for c in fwd)
    x = nrm(cross(up, z))
    y = cross(z, x)
    return eye, x, y, z, C['fovY'], 1920, 1080      # the GL references' size (the camera files' own size is the same 16:9)


def project(field, pts):
    """scene points -> 1920x1080 pixel coordinates (None behind the camera)"""
    eye, x, y, z, fov, W, H = camera(field)
    t = math.tan(fov / 2)
    out = []
    for p in pts:
        d = [p[i] - eye[i] for i in range(3)]
        cx, cy, cz = (sum(d[i] * a[i] for i in range(3)) for a in (x, y, z))
        if cz >= -1e-3:
            out.append(None)
            continue
        out.append((W / 2 + cx / (-cz) / t * H / 2, H / 2 - cy / (-cz) / t * H / 2))
    return out


def crop_box(field, lo, hi, pad=0.08, W=1920, H=1080):
    """the pixel box of a world AABB in a field (padded, clipped); None when it is not in view"""
    pts = [(a, b, c) for a in (lo[0], hi[0]) for b in (lo[1], hi[1]) for c in (lo[2], hi[2])]
    pp = [q for q in project(field, pts) if q]
    if len(pp) < 8:
        return None
    x0, x1 = min(q[0] for q in pp), max(q[0] for q in pp)
    y0, y1 = min(q[1] for q in pp), max(q[1] for q in pp)
    if x1 < 0 or y1 < 0 or x0 > W or y0 > H:
        return None
    px, py = (x1 - x0) * pad, (y1 - y0) * pad
    return [int(max(0, x0 - px)), int(max(0, y0 - py)), int(min(W, x1 + px)), int(min(H, y1 + py))]


def objects_json():
    if os.path.exists(OBJECTS_JSON):
        try:
            return json.load(open(OBJECTS_JSON))
        except Exception:
            return None
    return None


def objects_entry(oid):
    d = objects_json()
    if not d:
        return None
    recs = d.get('objects', d.get('records', d)) if isinstance(d, dict) else d
    if isinstance(recs, dict):
        return recs.get(oid)
    for r in recs:
        if r.get('id') == oid:
            return r
    return None


def update_objects_json(oid, fields):
    """write this object's new slots into objects.json (only that record; the file is re-read just before the write)"""
    if not os.path.exists(OBJECTS_JSON):
        return False
    d = json.load(open(OBJECTS_JSON))
    recs = d.get('objects', d.get('records')) if isinstance(d, dict) else d
    hit = None
    if isinstance(recs, dict):
        hit = recs.get(oid)
    else:
        for r in recs:
            if r.get('id') == oid:
                hit = r
                break
    if hit is None:
        return False
    hit.update(fields)
    tmp = OBJECTS_JSON + '.%s.tmp' % oid
    with open(tmp, 'w') as f:
        json.dump(d, f, indent=1)
    os.replace(tmp, OBJECTS_JSON)
    return True
