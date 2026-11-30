#!/usr/bin/env python3
"""Paint masks for the Dreamcast car bodies: which texels of a Dreamcast body texture take the N64 paint colours.

The N64 paints a car through its palette (car_paint_palette_build): the body textures are 8-bit colour indices into a 256-colour
palette whose ramps 32..63, 64..95 and 96..127 are the primary, second and third paint colours, each from the full colour (entries
32 and 33) toward black in steps of 8/255 (rgba5551_lerp). The other entries are fixed detail (lights, glass, grilles, decals). So an
N64 paint texel is the paint colour times a shade <= 1, and the shade is the texel's step down its ramp.

The Dreamcast car (CAR<n>, n = N64 car index + 1) has the same body in higher detail and its own liveries: the default textures and
paint jobs CAR<n>PJ1..8, each replacing body textures by copies (<NAME>_<COLOUR>). A paint job of the default design changes only
the painted texels; others carry new artwork (flames, checks). This module:

  1. groups the liveries into designs (same art, other colour) and takes the largest group (`design_family`);
  2. fits each texel of that group as  texel = a * paint_colour(livery) + fixed  (`fit_paint`): `a` is the painted weight times the
     shade, `fixed` the detail under it, so antialiased edges and shading stay as the Dreamcast drew them;
  3. lays the N64 body onto the Dreamcast body (`N64Body`, `project`): each Dreamcast texel's point on the car surface takes the
     palette index of the nearest N64 texel, i.e. whether the N64 paints it primary, second, third or fixed, its shade, and its colour;
  4. splits the Dreamcast texture into regions (connected texels of one colour) and lets each vote with the N64 labels under it
     (`label_regions`): a region the N64 paints in its second or third colour (stripes the Dreamcast drew white) takes that slot
     with the Dreamcast shading; a fixed region whose colour is far from the N64's (a blue windshield where the N64's is dark)
     takes the N64 colour, again with the Dreamcast shading;
  5. scales each slot's shade so its median equals the N64's median shade over the same surface (`calibrate`), so a recoloured
     body is as bright as the N64 body in the same light.

Output per Dreamcast body texture (`CarPaint.maps`): fixed RGBA (detail, alpha) and weights RGB (primary, second, third). The
renderer composes  colour = fixed + w1 * C1 + w2 * C2 + w3 * C3  with the call's three paint colours C (RHLEModels.swift), so every
paint triple shows without a file per paint.
"""
import glob, json, os, struct, sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'census'))
import objs as n64objs

N64_RES = os.path.join(ROOT, 'Rush2049-Mac', 'Resources')
N64_MESHES = os.path.join(ROOT, 'tools', 'content', 'meshes')

SLOT_FIXED, SLOT_PRIMARY, SLOT_SECOND, SLOT_THIRD = 0, 1, 2, 3
SLOT_NAMES = ('fixed', 'primary', 'second', 'third')
RAMP_BASE = {SLOT_PRIMARY: 32, SLOT_SECOND: 64, SLOT_THIRD: 96}


def palette_slot(index):
    """The paint slot of an N64 car palette index (car_paint_palette_build): 32..63 primary, 64..95 second, 96..126 third."""
    if 32 <= index < 64:
        return SLOT_PRIMARY
    if 64 <= index < 96:
        return SLOT_SECOND
    if 96 <= index < 127:
        return SLOT_THIRD
    return SLOT_FIXED


def palette_shade(index):
    """The brightness of a paint palette entry relative to its paint colour: the base and the first ramp entry are the colour,
    entry base + 1 + j is rgba5551_lerp(8 j, colour, black) = colour * (255 - 8 j) / 256."""
    slot = palette_slot(index)
    if slot == SLOT_FIXED:
        return 1.0
    step = index - RAMP_BASE[slot]
    return 1.0 if step <= 1 else (255.0 - 8.0 * (step - 1)) / 256.0


def rgba5551_rgb(v):
    return np.array([((v >> 11) & 31) * 255 // 31, ((v >> 6) & 31) * 255 // 31, ((v >> 1) & 31) * 255 // 31], np.float64)


# ------------------------------------------------------------------ the N64 body

class N64Body:
    """The N64 race body of car `index` (0..12): its triangles (tools/content/meshes/car_NN_mesh.json, car-local 1/16 ft) with the
    palette index map of each texture (the OBJS resource's own 8-bit texels, matched to the mesh's texture keys) and the car palette."""

    def __init__(self, index):
        path = glob.glob(os.path.join(N64_RES, 'data', 'res', '%03d_car%02d_*.bin' % (88 + index, index)))[0]
        data = open(path, 'rb').read()
        textures, palettes = n64objs.textures(data)
        pal = palettes[0]
        self.palette = np.array([rgba5551_rgb(struct.unpack_from('>H', data, pal['off'] + 2 * i)[0]) for i in range(pal['n'])])
        table = json.load(open(os.path.join(N64_MESHES, 'car_%02d_textures.json' % index)))
        mesh = json.load(open(os.path.join(N64_MESHES, 'car_%02d_mesh.json' % index)))
        self.index_maps = {}
        for key in {t['tex'] for t in mesh['triangles']}:
            if key in table:
                m = self._index_map(data, textures, os.path.join(N64_RES, table[key]['png']))
                if m is not None:
                    self.index_maps[key] = m
        self.triangles = [t for t in mesh['triangles'] if t['tex'] in self.index_maps]

    @staticmethod
    def _index_map(data, textures, png):
        """The OBJS texture whose 8-bit indices explain the extracted texture: every index maps to one colour in it."""
        rgba = np.asarray(Image.open(png).convert('RGBA')).astype(np.int64)
        h, w = rgba.shape[:2]
        packed = ((rgba[..., 0] << 24) | (rgba[..., 1] << 16) | (rgba[..., 2] << 8) | rgba[..., 3]).reshape(-1)
        for t in textures:
            if (t['w'], t['h']) != (w, h) or t['bits'] != 8:
                continue
            ix = np.frombuffer(data, np.uint8, w * h, t['off']).reshape(h, w)
            flat = ix.reshape(-1)
            consistent = all(len(np.unique(packed[flat == v])) == 1 for v in np.unique(flat))
            if consistent:
                return ix.copy()
        return None

    def surface_samples(self, spacing=0.75):
        """Points over the textured N64 triangles: (positions (n,3), normals (n,3), palette indices (n,), vertex-colour
        brightness (n,): the SHADE the N64 multiplies the texel by, the car material being unlit)."""
        pos, nrm, idx, shade = [], [], [], []
        for t in self.triangles:
            p = np.array(t['p'], np.float64)
            uv = np.array(t['uv'], np.float64) / 32.0          # 10.5 texel coordinates
            n = np.cross(p[1] - p[0], p[2] - p[0])
            if np.linalg.norm(n) < 1e-9:
                continue
            n /= np.linalg.norm(n)
            steps = int(max(np.linalg.norm(p[1] - p[0]), np.linalg.norm(p[2] - p[0]), np.linalg.norm(p[2] - p[1])) / spacing) + 2
            i, j = np.meshgrid(np.arange(steps + 1), np.arange(steps + 1))
            keep = (i + j) <= steps
            b1, b2 = i[keep] / steps, j[keep] / steps
            b0 = 1 - b1 - b2
            bary = np.stack([b0, b1, b2], 1)
            pts = bary @ p
            tuv = bary @ uv
            m = self.index_maps[t['tex']]
            h, w = m.shape
            x = np.clip(np.floor(tuv[:, 0]).astype(int), 0, w - 1)
            y = np.clip(np.floor(tuv[:, 1]).astype(int), 0, h - 1)
            pos.append(pts)
            nrm.append(np.repeat(n[None], len(pts), 0))
            idx.append(m[y, x])
            shade.append(bary @ luminance(np.array(t['c'], np.float64)[:, :3] / 255.0))
        return np.concatenate(pos), np.concatenate(nrm), np.concatenate(idx), np.concatenate(shade)


# ------------------------------------------------------------------ the Dreamcast liveries

def edge_map(rgb, threshold=0.08):
    """Where a texture has an edge: the brightness steps to the next texel right or down by more than `threshold` (0..1)."""
    v = rgb.astype(np.float64).max(2) / 255.0
    e = np.zeros(v.shape, bool)
    e[:, :-1] |= np.abs(v[:, 1:] - v[:, :-1]) > threshold
    e[:-1, :] |= np.abs(v[1:, :] - v[:-1, :]) > threshold
    return e


def design_family(liveries, name, same=0.6):
    """The groups of liveries that share one design of texture `name`. A recolour keeps the art's edges where they are (the paint
    changes brightness, not shape), so two liveries are of one design when their edge maps overlap by `same` (Jaccard) or more;
    every two members of a group are. `liveries` = {key: {texture: rgba}}; returns the groups (lists of keys, 'base' first when in
    one), largest first."""
    keys = list(liveries)
    edges = {k: edge_map(liveries[k][name][..., :3]) for k in keys}
    def alike(a, b):
        union = (edges[a] | edges[b]).sum()
        return union == 0 or (edges[a] & edges[b]).sum() / union >= same
    groups, left = [], list(keys)
    while left:
        group = [left.pop(0)]
        for k in list(left):
            if all(alike(k, g) for g in group):
                group.append(k)
                left.remove(k)
        groups.append(group)
    groups.sort(key=lambda g: (-len(g), 'base' not in g))
    return groups


def fit_paint(stacks):
    """Per-texel least squares over the liveries of one design:  texel_L = a * P_L + f (grey). `stacks` is (L, n, 3) in 0..1;
    P_L is livery L's paint colour (the median colour of its clearly painted texels, brightest-normalised). Returns
    (a (n,), fixed (n, 3), varying (n,) bool, P (L, 3))."""
    L, n, _ = stacks.shape
    spread = stacks.max(0) - stacks.min(0)
    varying = spread.max(1) > 0.16
    if varying.sum() < 16 or L < 2:
        return np.zeros(n), stacks[0].copy(), np.zeros(n, bool), np.zeros((L, 3))
    painted = stacks[:, varying]                         # (L, m, 3)
    lum = painted.max(2)                                 # brightness per livery
    bright = lum >= np.quantile(lum, 0.6, axis=1, keepdims=True)
    P = np.array([np.median(painted[l][bright[l]], 0) for l in range(L)])
    # design matrix per texel: 3L equations, unknowns a and a grey fixed part f (texel = a P + f (1, 1, 1)): what lies under or
    # beside the paint on a painted texel is shading, white or black; a free colour there absorbs the liveries' differences
    # (MINI XS's white roof stripes, over paint, came out green)
    A = np.zeros((3 * L, 2))
    for l in range(L):
        for c in range(3):
            A[3 * l + c, 0] = P[l, c]
            A[3 * l + c, 1] = 1.0
    pinv = np.linalg.pinv(A)                             # (2, 3L)
    rhs = stacks.transpose(1, 0, 2).reshape(n, 3 * L)    # (n, 3L)
    sol = rhs @ pinv.T                                   # (n, 2)
    a = np.clip(sol[:, 0], 0, None)
    fixed = np.repeat(np.clip(sol[:, 1:2], 0, 1), 3, 1)
    a[~varying] = 0
    fixed[~varying] = stacks[0][~varying]
    return a, fixed, varying, P


# ------------------------------------------------------------------ the N64 body laid onto the Dreamcast body

def texel_points(triangles, texture_index, w, h, flip_v=False):
    """The car-surface point and face normal of every texel of a Dreamcast texture that the body's triangles cover:
    (texel indices (n,) into the h*w image, points (n,3), normals (n,3), vertex-colour brightness (n,)). Texture coordinates wrap."""
    owner = np.full(h * w, -1, np.int64)
    pts = np.zeros((h * w, 3))
    shade = np.zeros(h * w)
    nrm = np.zeros((h * w, 3))
    for p, uv, colour, tex in triangles:
        if tex != texture_index:
            continue
        n = np.cross(p[1] - p[0], p[2] - p[0])
        if np.linalg.norm(n) < 1e-9:
            continue
        n = n / np.linalg.norm(n)
        q = uv.copy()
        if flip_v:
            q[:, 1] = 1 - q[:, 1]
        q = q * [w, h] - 0.5                     # texel centres at integer coordinates
        x0, y0 = np.floor(q.min(0)).astype(int)
        x1, y1 = np.ceil(q.max(0)).astype(int)
        if (x1 - x0 + 1) * (y1 - y0 + 1) > 4 * w * h:
            continue
        xs, ys = np.meshgrid(np.arange(x0, x1 + 1), np.arange(y0, y1 + 1))
        xs, ys = xs.ravel(), ys.ravel()
        T = np.array([[q[1, 0] - q[0, 0], q[2, 0] - q[0, 0]], [q[1, 1] - q[0, 1], q[2, 1] - q[0, 1]]])
        if abs(np.linalg.det(T)) < 1e-9:
            continue
        b12 = np.linalg.solve(T, np.stack([xs - q[0, 0], ys - q[0, 1]]))
        b0 = 1 - b12.sum(0)
        bary = np.stack([b0, b12[0], b12[1]], 1)
        inside = (bary > -0.6 / max(w, h) * 8).all(1)      # a little past the edges so seams are covered
        bary = np.clip(bary[inside], 0, None)
        bary /= bary.sum(1, keepdims=True)
        tx = np.mod(xs[inside], w) + np.mod(ys[inside], h) * w
        exact = (np.stack([b0, b12[0], b12[1]], 1)[inside] >= 0).all(1)
        # a texel inside a triangle wins over one only near its edge
        take = (owner[tx] < 0) | exact
        owner[tx[take]] = 1
        shade[tx[take]] = bary[take] @ luminance(colour[:, :3])
        pts[tx[take]] = bary[take] @ p
        nrm[tx[take]] = n
    covered = np.nonzero(owner >= 0)[0]
    return covered, pts[covered], nrm[covered], shade[covered]


class Projection:
    """Nearest N64 surface sample for Dreamcast surface points, preferring samples that face the same way."""

    def __init__(self, body):
        from scipy.spatial import cKDTree
        self.pos, self.nrm, self.idx, self.shade = body.surface_samples()
        self.tree = cKDTree(self.pos)
        self.palette = body.palette

    def query(self, points, normals, k=12):
        dist, nb = self.tree.query(points, k=k)
        facing = np.abs(np.einsum('nkc,nc->nk', self.nrm[nb], normals))
        score = dist + 6.0 * (1 - facing)
        pick = nb[np.arange(len(points)), score.argmin(1)]
        return self.idx[pick], self.shade[pick]


# ------------------------------------------------------------------ regions and their labels

def regions(rgb, edge=0.12):
    """Connected regions of one colour: texels joined where neighbours differ by less than `edge` (0..1, any channel), edge
    texels given to the nearest region. Returns labels (h, w) int, 0.. ."""
    from scipy import ndimage
    img = rgb.astype(np.float64) / 255.0
    gx = np.zeros(img.shape[:2]); gy = np.zeros(img.shape[:2])
    gx[:, :-1] = np.abs(img[:, 1:] - img[:, :-1]).max(2)
    gy[:-1, :] = np.abs(img[1:, :] - img[:-1, :]).max(2)
    grad = np.maximum(np.maximum(gx, gy), np.maximum(np.roll(gx, 1, 1), np.roll(gy, 1, 0)))
    labels, count = ndimage.label(grad < edge)
    if count == 0:
        return np.zeros(img.shape[:2], int)
    _, (iy, ix) = ndimage.distance_transform_edt(labels == 0, return_indices=True)
    return labels[iy, ix] - 1


def lab(rgb):
    """CIELAB (D65) of sRGB colours 0..255, (..., 3)."""
    c = np.asarray(rgb, np.float64) / 255.0
    c = np.where(c > 0.04045, ((c + 0.055) / 1.055) ** 2.4, c / 12.92)
    xyz = c @ np.array([[0.4124, 0.2126, 0.0193], [0.3576, 0.7152, 0.1192], [0.1805, 0.0722, 0.9505]])
    xyz = xyz / np.array([0.9505, 1.0, 1.089])
    f = np.where(xyz > 0.008856, np.cbrt(xyz), 7.787 * xyz + 16.0 / 116.0)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)


def lab_to_rgb(lab_values):
    """sRGB 0..255 of CIELAB (D65) colours, clipped to the gamut."""
    lab_values = np.asarray(lab_values, np.float64)
    fy = (lab_values[..., 0] + 16) / 116.0
    f = np.stack([fy + lab_values[..., 1] / 500.0, fy, fy - lab_values[..., 2] / 200.0], -1)
    xyz = np.where(f > 0.206893, f ** 3, (f - 16.0 / 116.0) / 7.787) * np.array([0.9505, 1.0, 1.089])
    c = xyz @ np.linalg.inv(np.array([[0.4124, 0.2126, 0.0193], [0.3576, 0.7152, 0.1192], [0.1805, 0.0722, 0.9505]]))
    c = np.clip(c, 0, 1)
    return np.where(c > 0.0031308, 1.055 * c ** (1 / 2.4) - 0.055, 12.92 * c) * 255.0


def fixed_to_n64(region_rgb, covered_rgb, n64_rgb, threshold):
    """A fixed Dreamcast region recoloured to the N64's colour for that surface, or None when the two already read alike (mean
    CIELAB distance and mean chroma difference both under `threshold`). The Dreamcast's lightness detail stays; the colour (a*, b*)
    becomes the N64's. Lightness moves to the N64's too, except over dark N64 surfaces (L* < 25: the N64's black glass, which it
    draws under the environment-map shell, SHEEN, that the Dreamcast body replaces), where the Dreamcast's reflections keep
    their brightness and lose their colour."""
    dc, n64 = lab(covered_rgb), lab(n64_rgb)
    chroma = lambda v: np.hypot(v[:, 1], v[:, 2]).mean()
    if np.linalg.norm(dc.mean(0) - n64.mean(0)) <= threshold and abs(chroma(dc) - chroma(n64)) <= threshold:
        return None
    out = lab(region_rgb)
    if n64[:, 0].mean() >= 25:
        out[:, 0] += n64[:, 0].mean() - dc[:, 0].mean()
    out[:, 1:] = n64[:, 1:].mean(0)
    return lab_to_rgb(out)


def luminance(rgb):
    return rgb @ np.array([0.299, 0.587, 0.114])


class PaintFix:
    """A reviewed correction to one texture's paint decisions (car_models.PAINT_FIXES), for art the automatic rules read wrong.

    Which texels: `rect` (x0, y0, x1, y1 in texels, end exclusive; `size` = the texture's (w, h) it was measured on, checked),
    `below` / `above` (the car-surface height y, model units), `min_chroma` / `max_chroma` / `min_lightness` / `max_lightness` /
    `hue` (degrees from, to; CIELAB of the default livery's texel), `unpainted_only` (texels the automatic rules left unpainted).
    Every given test must hold.
    What they become (one of):
      slot='primary'|'second'|'third'  painted in that slot, weighted by the Dreamcast's luminance (its shading);
      n64=True                         each texel the N64's slot under it, with the N64's unpainted texels (detail the Dreamcast
                                       draws elsewhere) filled from the nearest painted ones (fill_along='rows' / 'columns':
                                       in the same texel row / column) and soft edges between slots;
      unpainted=True                   the Dreamcast's own colours (lights, chrome);
      colour=(L, a, b) | 'n64'         the Dreamcast's detail recoloured: a*, b* become the target's and the mean lightness moves to
                                       its L (None keeps the Dreamcast's); 'n64' = the mean of the N64's unpainted texels under them.
    `why` says what it is for (car_paint.json)."""

    SOFTEN = 1.5             # Gaussian radius (texels) of the edges between the N64's slots (n64=True)

    def __init__(self, texture, why, rect=None, size=None, below=None, above=None, min_chroma=None, max_chroma=None,
                 min_lightness=None, max_lightness=None, hue=None, unpainted_only=False, slot=None, n64=False, fill_along=None, unpainted=False,
                 colour=None):
        self.texture, self.why, self.rect, self.size = texture, why, rect, size
        self.below, self.above = below, above
        self.chroma, self.lightness, self.hue = (min_chroma, max_chroma), (min_lightness, max_lightness), hue
        self.unpainted_only = unpainted_only
        self.slot = SLOT_NAMES.index(slot) if slot else None
        self.n64, self.fill_along, self.unpainted, self.colour = n64, fill_along, unpainted, colour
        assert sum([self.slot is not None, n64, unpainted, colour is not None]) == 1, 'one action per fix'
        assert rect is None or size is not None, 'a rect names the texture size it was measured on'

    def describe(self):
        action = (SLOT_NAMES[self.slot] if self.slot is not None else 'n64 labels' if self.n64 else 'unpainted' if self.unpainted
                  else 'colour %s' % (self.colour,))
        return '%s: %s' % (action, self.why)

    def select(self, rgb, height, w, h, slot):
        sel = (slot == SLOT_FIXED) if self.unpainted_only else np.ones(h * w, bool)
        if self.rect is not None:
            if tuple(self.size) != (w, h):
                raise ValueError('%s is %dx%d, the fix was measured on %dx%d' % (self.texture, w, h, *self.size))
            x0, y0, x1, y1 = self.rect
            ys, xs = np.divmod(np.arange(h * w), w)
            sel &= (xs >= x0) & (xs < x1) & (ys >= y0) & (ys < y1)
        with np.errstate(invalid='ignore'):
            if self.below is not None:
                sel &= height <= self.below
            if self.above is not None:
                sel &= height >= self.above
        if any(v is not None for v in self.chroma + self.lightness) or self.hue is not None:
            c = lab(rgb)
            chroma = np.hypot(c[:, 1], c[:, 2])
            if self.hue is not None:
                hue = np.degrees(np.arctan2(c[:, 2], c[:, 1])) % 360
                low, high = self.hue
                sel &= ((hue >= low) & (hue <= high)) if low <= high else ((hue >= low) | (hue <= high))
            for value, (low, high) in ((chroma, self.chroma), (c[:, 0], self.lightness)):
                if low is not None:
                    sel &= value >= low
                if high is not None:
                    sel &= value <= high
        return sel

    def apply(self, w, h, rgb, height, varying, slot_n64, n64_rgb, slot, source, bake, mix):
        """Change the decision arrays of one w x h texture (CarPaint) for the selected texels; returns the selection."""
        from scipy import ndimage
        sel = self.select(rgb, height, w, h, slot)
        # n64=True keeps the fit's weight where the texel was paint already (the Dreamcast's paint shading); a texel given a slot
        # takes its luminance (a fixed part the liveries barely change would otherwise stay)
        painted_source = np.where(source == 1, 1, 2)
        mix[sel] = 0
        if self.slot is not None:
            slot[sel], source[sel] = self.slot, 2
        elif self.unpainted:
            slot[sel], source[sel] = SLOT_FIXED, 0
        elif self.n64:
            labels = slot_n64.reshape(h, w)
            painted = labels > SLOT_FIXED
            if not painted.any():
                return sel
            _, (iy, ix) = ndimage.distance_transform_edt(~painted, return_indices=True)
            filled = labels[iy, ix]
            if self.fill_along in ('rows', 'columns'):
                # a band crossing the hole continues straight across it: the nearest painted texel in the same row (column)
                grid = filled if self.fill_along == 'rows' else filled.T
                own = labels if self.fill_along == 'rows' else labels.T
                for r in range(grid.shape[0]):
                    cols = np.nonzero(own[r] > SLOT_FIXED)[0]
                    if len(cols):
                        nearest = cols[np.abs(np.arange(grid.shape[1])[:, None] - cols[None]).argmin(1)]
                        grid[r] = own[r, nearest]
            share = np.stack([ndimage.gaussian_filter((filled == s).astype(np.float64), self.SOFTEN)
                              for s in (SLOT_PRIMARY, SLOT_SECOND, SLOT_THIRD)], -1).reshape(-1, 3)
            share = np.clip((share - 0.5) * 4 + 0.5, 0, 1)
            share /= np.maximum(share.sum(1, keepdims=True), 1e-6)
            mix[sel] = share[sel]
            slot[sel], source[sel] = share[sel].argmax(1) + 1, painted_source[sel]
        else:
            target = self.colour
            if isinstance(target, str):
                under = sel & (slot_n64 == SLOT_FIXED)
                if not under.any():
                    return sel
                target = lab(n64_rgb[under]).mean(0)
            out = lab(rgb[sel])
            if target[0] is not None:
                out[:, 0] += target[0] - out[:, 0].mean()
            out[:, 1:] = target[1:]
            slot[sel], source[sel], bake[sel] = SLOT_FIXED, 3, lab_to_rgb(out)
        return sel


class CarPaint:
    """The paint maps of one Dreamcast car against its N64 body (module docstring). `liveries` = {key: {texture: rgba}} with 'base';
    `triangles` = the FRAME1 triangles (car_models.object_triangles), whose texture indices index `texture_order`. `fixes` = the
    car's reviewed corrections (`PaintFix`), applied over the automatic decisions in order."""

    MISMATCH = 10.0          # CIELAB distance (fixed_to_n64) at which a fixed Dreamcast region takes the N64's colour
    MIN_VOTES = 24           # covered texels a region needs before its N64 vote counts
    SOLID_PRIMARY = 0.8      # N64 primary share over a changing region with a light fixed part for it to be painted whole
    REGION_VOTE = 0.5        # share of one paint slot under an unchanging region for the whole region to take it
    STRIPE_SOFTEN = 1.5      # Gaussian radius (Dreamcast texels) the N64 stripe labels are smoothed by
    MIN_CALIBRATION = 400    # texels a slot needs before its brightness is measured

    def __init__(self, liveries, texture_order, triangles, body, fixes=()):
        self.names = [n for n in texture_order if n in liveries['base']]
        self.family = {}                                 # texture -> the liveries whose design it uses
        proj = Projection(body)
        self.maps, self.report = {}, {}
        raw = {}                                         # name -> per-texel arrays before the brightness calibration
        for name in self.names:
            h, w = liveries['base'][name].shape[:2]
            slot_n64 = np.full(h * w, -1)
            n64_rgb = np.zeros((h * w, 3))
            cov, pts, nrm, dc_vertex = texel_points(triangles, texture_order.index(name), w, h)
            n64_bright = np.full(h * w, np.nan)          # N64 texel shade x vertex shade at the same surface point
            dc_vertex_all = np.ones(h * w)
            dc_vertex_all[cov] = dc_vertex
            if len(cov):
                idx, n64_vertex = proj.query(pts, nrm)
                n64_bright[cov] = np.array([palette_shade(i) for i in idx]) * n64_vertex
                slot_n64[cov] = [palette_slot(i) for i in idx]
                n64_rgb[cov] = body.palette[idx]
            self.family[name], a, fixed, varying = self._design(liveries, name)
            ref = liveries[self.family[name][0]][name]
            rgb = ref[..., :3].reshape(-1, 3).astype(np.float64)
            region_of = regions(ref[..., :3]).reshape(-1)
            slot = np.zeros(h * w, int)                  # the decided slot per texel
            # a region painted from its luminance: the luminance over the region's bright end (90th percentile), so a panel the
            # Dreamcast drew dark blue where the N64 paints a band takes the band's full colour, with the panel's shading
            lum = luminance(rgb) / 255.0
            lum_weight = np.zeros(h * w)
            for r in np.unique(region_of):
                m = region_of == r
                lum_weight[m] = np.clip(lum[m] / max(np.percentile(lum[m], 90), 0.05), 0, 1)
            source = np.zeros(h * w, int)                # 1 = fitted weight, 2 = luminance weight, 3 = baked N64 colour
            bake = np.zeros((h * w, 3))
            decisions = []
            # a region's texels that change across the liveries and those that do not are decided apart: a region can hold both
            # (a soft edge between paint and black joins them)
            for r in np.unique(region_of):
                for var in (True, False):
                    m = (region_of == r) & (varying == var)
                    if not m.any():
                        continue
                    votes = slot_n64[m]
                    votes = votes[votes >= 0]
                    frac = np.bincount(votes, minlength=4) / max(len(votes), 1)
                    enough = len(votes) >= self.MIN_VOTES
                    if var:
                        other = int(np.argmax(frac[2:]) + 2)
                        if enough and frac[other] >= 0.6:
                            slot[m], source[m] = other, 2
                        elif enough and frac[SLOT_PRIMARY] >= self.SOLID_PRIMARY and fixed[m].mean() > 0.3:
                            # paint over a light design (MINI XS's white roof with stripes that only some paint jobs fill)
                            # where the N64 paints the whole surface: painted from its luminance, as one colour
                            slot[m], source[m] = SLOT_PRIMARY, 2
                        else:
                            slot[m], source[m] = SLOT_PRIMARY, 1
                    elif enough and frac[1:].max() >= self.REGION_VOTE:
                        slot[m], source[m] = int(np.argmax(frac[1:]) + 1), 2
                    elif enough and frac[1:].sum() >= 0.5:
                        # the N64 paints this surface in several slots the Dreamcast drew as one region (a band and its lines on
                        # a plain panel): each texel takes the slot of the N64 texel under it, the uncovered ones the commonest
                        own = slot_n64[m].copy()
                        own[own < 0] = int(np.argmax(frac[1:]) + 1)
                        painted_here = own != SLOT_FIXED
                        idx_m = np.nonzero(m)[0]
                        slot[idx_m[painted_here]], source[idx_m[painted_here]] = own[painted_here], 2
                    elif enough:
                        covered = m & (slot_n64 == SLOT_FIXED)
                        if covered.sum() >= self.MIN_VOTES:
                            recoloured = fixed_to_n64(rgb[m], rgb[covered], n64_rgb[covered], self.MISMATCH)
                            if recoloured is not None:
                                source[m], bake[m] = 3, recoloured
                    decisions.append(dict(region=int(r), texels=int(m.sum()), varying=var, votes=[round(float(f), 2) for f in frac],
                                          slot=SLOT_NAMES[slot[m][0]], baked=bool(source[m][0] == 3)))
            height = np.full(h * w, np.nan)              # the car-surface height (y) of each covered texel
            height[cov] = pts[:, 1]
            mix = np.zeros((h * w, 3))                   # per-texel slot shares where a fix paints by the N64's labels
            ruled = np.zeros(h * w, bool)                # texels a fix decided
            for fix in fixes:
                if fix.texture == name:
                    sel = fix.apply(w, h, rgb, height, varying, slot_n64, n64_rgb, slot, source, bake, mix)
                    ruled |= sel
                    decisions.append(dict(fix=fix.describe(), texels=int(sel.sum())))
            # stripes the N64 paints in its second or third colour over what the Dreamcast drew as plain body (BRUISER's racing
            # stripes): the N64 label field is smoothed over about one N64 texel and cut at its middle with a soft edge, and the
            # primary texels under it hand that share of their paint weight to the stripe's slot (same shading as the body)
            from scipy import ndimage
            stripe_blend = np.zeros(h * w)
            stripe_slot = np.zeros(h * w, int)
            covered_map = (slot_n64 >= 0).reshape(h, w).astype(np.float64)
            for s_slot in (SLOT_SECOND, SLOT_THIRD):
                field = ndimage.gaussian_filter((slot_n64 == s_slot).reshape(h, w).astype(np.float64), self.STRIPE_SOFTEN)
                norm = ndimage.gaussian_filter(covered_map, self.STRIPE_SOFTEN)
                share = np.clip((field / np.maximum(norm, 1e-6) - 0.5) * 4 + 0.5, 0, 1).reshape(-1)
                take = (share > stripe_blend) & (slot == SLOT_PRIMARY) & (source == 1) & (slot_n64 >= 0) & ~ruled
                stripe_blend[take], stripe_slot[take] = share[take], s_slot
            raw[name] = dict(h=h, w=w, rgb=rgb, alpha=ref[..., 3].reshape(-1), a=a, fixed=fixed * 255.0,
                             slot=slot, source=source, bake=bake, slot_n64=slot_n64, n64_bright=n64_bright, dc_vertex=dc_vertex_all,
                             lum_weight=lum_weight, stripe_blend=stripe_blend, stripe_slot=stripe_slot, mix=mix)
            self.report[name] = decisions
        self.raw = raw                                   # per-texture working arrays (review tools)
        # brightness: over the surface both paint in a slot, the median of (weight x Dreamcast vertex shade) is made the median of
        # (N64 ramp shade x N64 vertex shade), so the recoloured body is as bright as the N64 body under the same (unlit) shading
        self.scale, self.calibration = {}, {}
        for s in (SLOT_PRIMARY, SLOT_SECOND, SLOT_THIRD):
            for src in (1, 2):
                dc, n64 = [], []
                for t in raw.values():
                    m = (t['slot'] == s) & (t['source'] == src) & (t['slot_n64'] == s)
                    weight = self._weight(t, src)
                    m &= weight > 0.15                    # dark detail inside a region does not set its brightness
                    dc.append(weight[m] * t['dc_vertex'][m])
                    n64.append(t['n64_bright'][m])
                dc, n64 = np.concatenate(dc), np.concatenate(n64)
                scale = float(np.median(n64) / max(np.median(dc), 1e-6)) if len(dc) >= self.MIN_CALIBRATION else None
                self.scale[s, src] = None if scale is None else float(np.clip(scale, 0.25, 2.0))
                self.calibration['%s/%s' % (SLOT_NAMES[s], ('fit', 'luminance')[src - 1])] = dict(
                    texels=len(dc), n64_median=round(float(np.median(n64)), 3) if len(dc) else None,
                    dc_median=round(float(np.median(dc)), 3) if len(dc) else None)
            # both weight sources put the region's full paint at 1, so where the fit was measured it sets the slot's scale (the
            # luminance-painted regions of a slot are few and often where the N64 shades its paint dark)
            if self.scale[s, 1] is not None:
                self.scale[s, 2] = self.scale[s, 1]
            # too little surface to measure: the slot's other weight source, else the primary fit, else unscaled
            for src in (1, 2):
                if self.scale[s, src] is None:
                    self.scale[s, src] = self.scale[s, 3 - src] or self.scale.get((SLOT_PRIMARY, 1)) or 1.0
        for s in (SLOT_PRIMARY, SLOT_SECOND, SLOT_THIRD):
            for src in (1, 2):
                if self.scale[s, src] is None:
                    self.scale[s, src] = self.scale[s, 3 - src] or 1.0
                self.calibration['%s/%s' % (SLOT_NAMES[s], ('fit', 'luminance')[src - 1])]['scale'] = round(self.scale[s, src], 3)
        for name, t in raw.items():
            weights = np.zeros((t['h'] * t['w'], 3))
            fixed_rgb = t['rgb'].copy()
            for s in (SLOT_PRIMARY, SLOT_SECOND, SLOT_THIRD):
                for src in (1, 2):
                    m = (t['slot'] == s) & (t['source'] == src)
                    weights[m, s - 1] = np.clip(self._weight(t, src)[m] * self.scale[s, src], 0, 1)
                    fixed_rgb[m] = t['fixed'][m] if src == 1 else 0
            mixed = t['mix'].any(1)                      # painted by the N64's labels: each slot its share of the weight
            for src in (1, 2):
                m = mixed & (t['source'] == src)
                for s in (SLOT_PRIMARY, SLOT_SECOND, SLOT_THIRD):
                    weights[m, s - 1] = np.clip(self._weight(t, src)[m] * self.scale[s, src] * t['mix'][m, s - 1], 0, 1)
            for s_slot in (SLOT_SECOND, SLOT_THIRD):
                m = t['stripe_slot'] == s_slot
                weights[m, s_slot - 1] = weights[m, 0] * t['stripe_blend'][m]
                weights[m, 0] *= 1 - t['stripe_blend'][m]
            baked = t['source'] == 3
            fixed_rgb[baked] = t['bake'][baked]
            self.maps[name] = (np.dstack([np.clip(fixed_rgb, 0, 255).reshape(t['h'], t['w'], 3),
                                          t['alpha'].reshape(t['h'], t['w'])]).astype(np.uint8),
                               (weights.reshape(t['h'], t['w'], 3) * 255 + 0.5).astype(np.uint8))

    @staticmethod
    def _design(liveries, name):
        """The design a texture is recoloured from: the default livery and the paint jobs that share its art (design_family).
        The N64's art follows the default livery (MAGNUM's rear panel with red fins is in its default livery only; its paint jobs
        have a light bar there). When no paint job shares it, nothing changes across the group and the paint comes from the N64
        labels alone."""
        group = next(g for g in design_family(liveries, name) if 'base' in g)
        stacks = np.stack([liveries[k][name][..., :3].reshape(-1, 3) for k in group]).astype(np.float64) / 255.0
        a, fixed, varying, _ = fit_paint(stacks)
        return group, a, fixed, varying

    @staticmethod
    def _weight(t, source):
        return t['a'] if source == 1 else t['lum_weight']


def compose(fixed_rgba, weights, colours):
    """The texture the renderer draws for paint colours (3, rgb 0..255): fixed + sum of weight * colour (RHLEModels.swift)."""
    out = fixed_rgba[..., :3].astype(np.float64) + np.tensordot(weights.astype(np.float64) / 255.0, np.asarray(colours, np.float64), 1)
    return np.dstack([np.clip(out, 0, 255), fixed_rgba[..., 3]]).astype(np.uint8)
