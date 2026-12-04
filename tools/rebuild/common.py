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
    0xdd625388a5341cb2, 0xaa30779771c63b24,   # the 2049 coin discs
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
