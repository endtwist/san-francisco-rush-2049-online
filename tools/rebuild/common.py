"""tools/rebuild/common.py -- shared by the Blender scripts of the rebuilt stretch (blockout.py, build.py): the layout file, the
game <-> Blender coordinates and the review cameras.

Coordinates. The game's world is in feet, y up; the draw list shows it with x negated unless the track is mirrored (track 4 is not:
its view x is -x). The Blender scene is the view's world in metres, z up, around the layout's origin:
    blender = ((-(x - ox)), -(z - oz), (y - oy)) * FT
so what Blender's camera sees is what the game's camera sees. The exported GLB (glTF, y up) is then (-(x - ox), y - oy, z - oz) * FT,
and the runtime (Rush2049-Win/src/hle_rebuild.c) takes it back to the game's world: x = ox - X / FT, y = oy + Y / FT, z = oz + Z / FT.
"""
import json
import math
import os

FT = 0.3048
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LAYOUT = os.path.join(HERE, 'track4_layout.json')
# the frames of lane look's review shots (game fields) and the look frame of the dump nearest each (look frame ~ field - 945)
REVIEW_FRAMES = {'f1150_start_line': 204, 'f1600_straight': 655, 'f1750_wide': 805}
# the game camera's vertical field of view (degrees): the game's own projection (69.02; an earlier fit by eye against its frames was 58)
CAMERA_FOV_Y = 69.02
# the working root: the CC0 downloads, the prepared art, the tree packs, the renders ($REBUILD_ROOT; default this tree's
# rebuild-assets/, where they are committed). The local dump (work/layout.npz) is not committed: game texels.
LANE = os.environ.get('REBUILD_ROOT') or os.path.join(ROOT, 'rebuild-assets')


def load_layout(path=LAYOUT):
    return json.load(open(path))


class Space:
    def __init__(self, layout):
        self.o = layout['origin']

    def b(self, p):
        """a game position (feet) -> Blender (metres)"""
        return (-(p[0] - self.o[0]) * FT, -(p[2] - self.o[2]) * FT, (p[1] - self.o[1]) * FT)

    def game(self, q):
        return (self.o[0] - q[0] / FT, self.o[1] + q[2] / FT, self.o[2] - q[1] / FT)


def camera_at(layout, frame):
    """the dumped eye and forward at a look frame, interpolated between the dump's frames: (eye game feet, forward, view space)"""
    cams = sorted(layout['camera'], key=lambda c: c[0])
    for a, b in zip(cams, cams[1:]):
        if a[0] <= frame <= b[0]:
            t = (frame - a[0]) / max(b[0] - a[0], 1e-6)
            m = [a[k] + (b[k] - a[k]) * t for k in range(len(a))]
            return m[1:4], m[4:7]
    best = min(cams, key=lambda c: abs(c[0] - frame))
    return best[1:4], best[4:7]


def look_dir_blender(fwd):
    """a draw-list (view space) direction -> Blender"""
    return (fwd[0], -fwd[2], fwd[1])


def station_at(layout, s):
    st = layout['stations']
    for i in range(len(st) - 1):
        if st[i]['s'] <= s <= st[i + 1]['s']:
            a, b = st[i], st[i + 1]
            t = (s - a['s']) / max(b['s'] - a['s'], 1e-6)
            lerp = lambda u, v: [u[k] + (v[k] - u[k]) * t for k in range(len(u))]
            h = lerp(a['heading'], b['heading'])
            ln = math.hypot(h[0], h[1]) or 1
            h = [h[0] / ln, h[1] / ln]
            return {'centre': lerp(a['centre'], b['centre']), 'left': lerp(a['left'], b['left']), 'right': lerp(a['right'], b['right']),
                    'heading': h, 'normal': [-h[1], h[0]], 's': s}
    return dict(st[0] if s < st[0]['s'] else st[-1])


# the original's pieces the rebuild keeps as they are, drawn by the game itself (oneframe_replaced.py leaves them out of the hide
# list; oneframe_export.py drops anything built over them): its signs, banners and sponsor boards (every graphic exactly the
# original's), its logo discs, its girder frame and its hedges. The generic facade builder had made windowed walls of them.
KEEP_ORIGINAL = {
    0x558c7b82e4ff1c39,   # billboard (red, white and blue bands)
    0xdd625388a5341cb2, 0xaa30779771c63b24,   # the 2049 coin pickups' glow (COIN_GLOWG1, track4_props_mesh.json): game objects
    0x3927ac27ceccac03,   # the countdown's numeral quad (race_countdown_numbers_draw.c): a game object
    0xd3869261ad5f68ee,   # yellow banner bands
    0xd73ed64e98a1df57,   # slim jim
    0x38271ea1e50daffe,   # Dickies
    0x1da770802cfb5786,   # CHEPS
    0x3f2bed2e58469e47,   # Reeser Exhausts
    0x83630aab62d7ebab,   # Dragon
    0x869706328386eea0,   # the banner strips
    0x9247c2ce3f426c09,   # Leitch Audio
    0xb0783c9a64a0f7d2,   # the Power banners
    0xf467f76f9ef164ec,   # the shop sign
    0xeb435b555fabb81c,   # the girder frame
    0xed0b7e05a64d7220, 0xfb526b3c2ef189b1,   # hedges
    0xce0daf2ec2ad2ba1,   # the box sign (oneframe.py's sign_board drew its own design over it)
    0x12496cbe854befb4,   # the hazard band (likewise)
}


# ---- game objects (phase 1d): a piece the venue's own display lists do not draw is a game object -- a prop-catalog record (coins,
# cones), a path-animated object (game/objects/assets/track4_anim_paths.json: TROLLEYNT the cable car, GONDOLA2, F1FLAG / F2FLAG the
# start flags with their gantry heads), the countdown quad (game/audio/race_countdown_numbers_draw.c) or an effect. The rebuild never
# builds over them and the hide list never hides them: the game draws them, driven by its own logic.
_VENUE = None


def venue_static():
    """{texture key (16 hex, upper): set of triangle centroids in half-foot cells} of TRACK4's venue display lists
    (tools/content/meshes/track4_mesh.json; untextured triangles under key 0), and the animated textures' alias map"""
    global _VENUE
    if _VENUE is None:
        import json as _j
        md = os.path.join(ROOT, 'tools', 'content', 'meshes')
        st = {}
        for t in _j.load(open(os.path.join(md, 'track4_mesh.json')))['triangles']:
            k = '0' * 16 if t['tex'] == 'SHADE' else t['tex'].upper()
            st.setdefault(k, set()).add(tuple(round(sum(q[i] for q in t['p']) / 3 * 2) for i in range(3)))
        _VENUE = (st, _j.load(open(os.path.join(md, 'track4_aliases.json')))['aliases'])
    return _VENUE


def is_game_object(key_hex, centroids_ft):
    """a piece (its texture key, its triangles' centroids in game feet) is a game object when fewer than half its triangles are the
    venue's own (the same key, the same place within a foot)"""
    st, alias = venue_static()
    k = key_hex.upper()
    k = alias.get(k, k)
    cells = st.get(k, set())
    hit = sum(1 for c in centroids_ft if any((round(c[0] * 2) + a, round(c[1] * 2) + b, round(c[2] * 2) + d) in cells
                                              for a in (-1, 0, 1) for b in (-1, 0, 1) for d in (-1, 0, 1)))
    return hit < max(1, len(centroids_ft) // 2)
