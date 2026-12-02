/* Rush2049-Win/src/hle_sky.c — the round sky for the GL / WebGL 2 renderer (high quality, view only; port of
 * Rush2049-Mac/Sources/RenderHLE/RHLESkyDome.swift, whose header explains it).
 *
 * The sky (SKYSKY) is a low-poly surface of revolution: flat panels whose picture bends at every corner. With high quality
 * each sky triangle is cut along lines of constant angle about the sky's axis every HLE_SKY_SLICE_DEGREES, and the cut
 * points are put on the surface (radius, height, texture coordinates and colour of their edge at that angle): s runs with
 * the angle, every edge is round, the game's own vertices stay as they are. A cut point depends only on its edge's two
 * vertices (in a fixed order) and the line, so triangles sharing an edge make bit-identical points (no cracks). The axis is
 * the centre of the sky's rings, fitted from the frame's vertices at equal heights and kept in the model's space across
 * frames (HleSkyAxis). The rounded vertices are appended after the frame's; the sky draws keep their state and textures.
 *
 * Drawn between two built frames (hle.c's draw-time interpolation) the vertices shown are the frames' blend, re-transformed with
 * blended matrices that the frame's calls do not hold, and not all with the same ones (a state new in the newer frame is drawn as
 * it is). The surface is therefore built from the frame's own vertices and projection (always consistent), and every vertex it
 * makes is moved as its sources are moved: a corner by its own shift (shown minus own position), a cut point by its edge's two
 * ends' shifts at its fraction along the edge. Before this the test of the projection failed on every blended frame and those
 * frames drew the flat panels: the sky changed shape from one displayed frame to the next.
 *
 * Seams (port of RHLESkySeams.swift): a clamped panel is drawn from a padded copy of its texture, one texel wider on every
 * side, whose border and a cross-fade band of one texel on each side of the panel's edge come from the panel across that
 * edge, sampled at the same point of the sky; both panels show the same mix there, so the sky is continuous across its
 * corners. Padded textures are cached by a key of their panel's and neighbours' textures and geometry; at most one is made
 * per encode (hle_render.c), the panel drawn from its own texture until then. */
#include "hle_internal.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define HLE_SKY_SLICE_DEGREES 2
#define HLE_SKY_LINES (360 / HLE_SKY_SLICE_DEGREES)
#define HLE_SKY_PI 3.14159265358979f
static const float END_TOLERANCE = 1e-4f;      /* a crossing this close (fraction of the edge) to an end is at the end */
static const float CORNER_TOLERANCE = 2e-4f;   /* a corner this close in angle to a cutting line is on it (radians) */
static const float APEX_RADIUS = 0.1f;         /* a corner nearer the axis than this share of its triangle's farthest: a lid's centre */

/* pos, st, world, rgba: the frame's own vertex (or a point made from its vertices); shift / world_shift: how far the vertex shown is
 * from it (clip and world position; zero without draw-time interpolation) */
typedef struct { float pos[4], st[2], world[3], rgba[4], shift[4], world_shift[3]; } SkyVertex;

typedef struct {
    float axis[2];          /* x, z of the axis in the draw list's world space */
    float project[16];      /* world -> framebuffer clip, N64 row-major (row vectors) */
} SkySurface;

static float line_cos[HLE_SKY_LINES], line_sin[HLE_SKY_LINES];
static int lines_made;

static void make_lines(void)
{
    if (lines_made) return;
    for (int k = 0; k < HLE_SKY_LINES; k++) {
        double a = (double)(k * HLE_SKY_SLICE_DEGREES) * 3.14159265358979323846 / 180;
        line_cos[k] = (float)cos(a); line_sin[k] = (float)sin(a);
    }
    lines_made = 1;
}

static float wrapped(float a)
{
    float t = fmodf(a, 2 * HLE_SKY_PI);
    if (t > HLE_SKY_PI) t -= 2 * HLE_SKY_PI; else if (t <= -HLE_SKY_PI) t += 2 * HLE_SKY_PI;
    return t;
}
static float line_step(void) { return (float)HLE_SKY_SLICE_DEGREES * HLE_SKY_PI / 180; }
static float angle_of(const SkySurface *s, const SkyVertex *v) { return atan2f(v->world[2] - s->axis[1], v->world[0] - s->axis[0]); }
static float radius_of(const SkySurface *s, const SkyVertex *v) { return hypotf(v->world[0] - s->axis[0], v->world[2] - s->axis[1]); }

static void project(const float m[16], const float w[3], float out[4])
{
    for (int j = 0; j < 4; j++) out[j] = w[0] * m[j] + w[1] * m[4 + j] + w[2] * m[8 + j] + m[12 + j];
}

/* edge (a, b) in a fixed order */
static int before(const SkyVertex *a, const SkyVertex *b)
{
    if (a->world[0] != b->world[0]) return a->world[0] < b->world[0];
    if (a->world[1] != b->world[1]) return a->world[1] < b->world[1];
    return a->world[2] < b->world[2];
}

/* the fraction along edge (p, q) = (a, b) in the fixed order where cutting line k crosses it; 0 when it does not cross inside */
static int crossing_fraction(const SkySurface *s, const SkyVertex *a, const SkyVertex *b, int k,
                             const SkyVertex **p, const SkyVertex **q, float *u)
{
    *p = before(a, b) ? a : b; *q = *p == a ? b : a;
    float ap = angle_of(s, *p), span = wrapped(angle_of(s, *q) - ap);
    if (fabsf(span) <= 1e-6f) return 0;
    *u = wrapped((float)k * line_step() - ap) / span;
    return *u > END_TOLERANCE && *u < 1 - END_TOLERANCE;
}

static int crossing(const SkySurface *s, const SkyVertex *a, const SkyVertex *b, int k, SkyVertex *out)
{
    const SkyVertex *p, *q;
    float u;
    if (!crossing_fraction(s, a, b, k, &p, &q, &u)) return 0;
    float rp = radius_of(s, p), r = rp + (radius_of(s, q) - rp) * u;
    for (int i = 0; i < 2; i++) out->st[i] = p->st[i] + (q->st[i] - p->st[i]) * u;
    for (int i = 0; i < 4; i++) out->rgba[i] = p->rgba[i] + (q->rgba[i] - p->rgba[i]) * u;
    for (int i = 0; i < 4; i++) out->shift[i] = p->shift[i] + (q->shift[i] - p->shift[i]) * u;
    for (int i = 0; i < 3; i++) out->world_shift[i] = p->world_shift[i] + (q->world_shift[i] - p->world_shift[i]) * u;
    out->world[0] = s->axis[0] + r * line_cos[k];
    out->world[1] = p->world[1] + (q->world[1] - p->world[1]) * u;
    out->world[2] = s->axis[1] + r * line_sin[k];
    project(s->project, out->world, out->pos);
    return 1;
}

/* the cutting lines crossing edge (a, b), in order from a; returns the count (at most max) */
static int edge_lines(const SkySurface *s, const SkyVertex *a, const SkyVertex *b, int *out, int max)
{
    float aa = angle_of(s, a), span = wrapped(angle_of(s, b) - aa);
    float lo = fminf(aa, aa + span), hi = fmaxf(aa, aa + span);
    int first = (int)floorf(lo / line_step()), last = (int)ceilf(hi / line_step()), n = 0;
    for (int k = first; k <= last && n < max; k++) {
        int line = ((k % HLE_SKY_LINES) + HLE_SKY_LINES) % HLE_SKY_LINES;
        const SkyVertex *p, *q;
        float u;
        if (crossing_fraction(s, a, b, line, &p, &q, &u)) out[n++] = line;
    }
    if (span < 0) for (int i = 0; i < n / 2; i++) { int t = out[i]; out[i] = out[n - 1 - i]; out[n - 1 - i] = t; }
    return n;
}

typedef struct { SkyVertex *v; int n, cap; } SkyList;

static int push(SkyList *l, const SkyVertex *v)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 256;
        SkyVertex *nv = realloc(l->v, sizeof *nv * (size_t)cap);
        if (!nv) return 0;
        l->v = nv; l->cap = cap;
    }
    l->v[l->n++] = *v;
    return 1;
}

typedef struct { SkyVertex v; float at[2]; } Corner;   /* at: (unwrapped angle, height) */

/* triangle t[0..2] on the surface, appended to out as triangles */
static void round_triangle(const SkySurface *s, const SkyVertex t[3], SkyList *out)
{
    float r[3], rmax = 0;
    for (int k = 0; k < 3; k++) { r[k] = radius_of(s, &t[k]); if (r[k] > rmax) rmax = r[k]; }
    int onAxis[3], apexCount = 0, apex = -1;
    for (int k = 0; k < 3; k++) { onAxis[k] = r[k] < APEX_RADIUS * rmax; if (onAxis[k]) { apexCount++; apex = k; } }
    if (!(rmax > 0) || apexCount > 1) { for (int k = 0; k < 3; k++) push(out, &t[k]); return; }
    int ref = onAxis[0] ? (onAxis[1] ? 2 : 1) : 0;
    float a0 = angle_of(s, &t[ref]), unwrapped[3], lo = 1e30f, hi = -1e30f;
    for (int k = 0; k < 3; k++) {
        if (onAxis[k]) continue;
        unwrapped[k] = a0 + wrapped(angle_of(s, &t[k]) - a0);
        lo = fminf(lo, unwrapped[k]); hi = fmaxf(hi, unwrapped[k]);
    }
    if (hi - lo >= HLE_SKY_PI / 2) { for (int k = 0; k < 3; k++) push(out, &t[k]); return; }
    int ks[HLE_SKY_LINES];
    if (apex >= 0) {   /* a lid triangle: a fan from the apex over its rim edge cut at the lines */
        const SkyVertex *r0 = &t[(apex + 1) % 3], *r1 = &t[(apex + 2) % 3];
        int n = edge_lines(s, r0, r1, ks, HLE_SKY_LINES);
        SkyVertex prev = *r0, cur;
        for (int i = 0; i <= n; i++) {
            if (i < n) { if (!crossing(s, r0, r1, ks[i], &cur)) continue; } else cur = *r1;
            push(out, &t[apex]); push(out, &prev); push(out, &cur);
            prev = cur;
        }
        return;
    }
    /* the cutting lines inside the triangle, by angle */
    float cutAngle[HLE_SKY_LINES];
    int cutLine[HLE_SKY_LINES], ncut = 0;
    for (int e = 0; e < 3; e++) {
        int n = edge_lines(s, &t[e], &t[(e + 1) % 3], ks, HLE_SKY_LINES);
        for (int i = 0; i < n; i++) {
            int seen = 0;
            for (int j = 0; j < ncut; j++) if (cutLine[j] == ks[i]) seen = 1;
            if (seen || ncut == HLE_SKY_LINES) continue;
            cutLine[ncut] = ks[i];
            cutAngle[ncut] = a0 + wrapped((float)ks[i] * line_step() - a0);
            ncut++;
        }
    }
    if (ncut == 0) { for (int k = 0; k < 3; k++) push(out, &t[k]); return; }
    for (int i = 1; i < ncut; i++)   /* insertion sort by angle */
        for (int j = i; j > 0 && cutAngle[j] < cutAngle[j - 1]; j--) {
            float ta = cutAngle[j]; cutAngle[j] = cutAngle[j - 1]; cutAngle[j - 1] = ta;
            int tl = cutLine[j]; cutLine[j] = cutLine[j - 1]; cutLine[j - 1] = tl;
        }
    /* pieces between consecutive bounds: the corners in range and the edges' crossings at the bounding lines, in order around
     * the (convex) piece, fanned from the first */
    for (int b = 0; b <= ncut; b++) {
        float blo = b == 0 ? lo : cutAngle[b - 1], bhi = b == ncut ? hi : cutAngle[b];
        int llo = b == 0 ? -1 : cutLine[b - 1], lhi = b == ncut ? -1 : cutLine[b];
        Corner c[9];
        int nc = 0;
        for (int k = 0; k < 3; k++)
            if (unwrapped[k] >= blo - CORNER_TOLERANCE && unwrapped[k] <= bhi + CORNER_TOLERANCE) {
                c[nc].v = t[k]; c[nc].at[0] = unwrapped[k]; c[nc].at[1] = t[k].world[1]; nc++;
            }
        for (int side = 0; side < 2; side++) {
            int line = side ? lhi : llo;
            if (line < 0) continue;
            for (int e = 0; e < 3 && nc < 9; e++) {
                SkyVertex v;
                if (!crossing(s, &t[e], &t[(e + 1) % 3], line, &v)) continue;
                c[nc].v = v; c[nc].at[0] = side ? bhi : blo; c[nc].at[1] = v.world[1]; nc++;
            }
        }
        if (nc < 3) continue;
        float cx = 0, cy = 0;
        for (int k = 0; k < nc; k++) { cx += c[k].at[0]; cy += c[k].at[1]; }
        cx /= (float)nc; cy /= (float)nc;
        float key[9];
        for (int k = 0; k < nc; k++) key[k] = atan2f(c[k].at[1] - cy, (c[k].at[0] - cx) * rmax);
        for (int i = 1; i < nc; i++)
            for (int j = i; j > 0 && key[j] < key[j - 1]; j--) {
                float tk = key[j]; key[j] = key[j - 1]; key[j - 1] = tk;
                Corner tc = c[j]; c[j] = c[j - 1]; c[j - 1] = tc;
            }
        for (int k = 1; k + 1 < nc; k++) { push(out, &c[0].v); push(out, &c[k].v); push(out, &c[k + 1].v); }
    }
}

/* the centre (x, z) of the circles through the points at each height that has three or more, averaged by point count;
 * 0 when no height has three points on one circle (within 0.5% of its radius) */
static int fit_axis(const float *pts, int n, float out[2])
{
    double sx = 0, sz = 0, weight = 0;
    char *used = calloc((size_t)(n ? n : 1), 1);
    double *ring = malloc(sizeof *ring * 2 * (size_t)(n ? n : 1));
    if (!used || !ring) { free(used); free(ring); return 0; }
    for (int i = 0; i < n; i++) {
        if (used[i]) continue;
        float y = roundf(pts[3 * i + 1]);
        int m = 0;
        for (int j = i; j < n; j++) {
            if (used[j] || roundf(pts[3 * j + 1]) != y) continue;
            used[j] = 1;
            double x = pts[3 * j], z = pts[3 * j + 2];
            int dup = 0;
            for (int k = 0; k < m; k++) if (hypot(ring[2 * k] - x, ring[2 * k + 1] - z) < 1) dup = 1;
            if (!dup) { ring[2 * m] = x; ring[2 * m + 1] = z; m++; }
        }
        if (m < 3) continue;
        /* least squares x^2 + z^2 = 2 cx x + 2 cz z + k: the normal equations, by Cramer's rule */
        double a[3][3] = { { 0 } }, rhs[3] = { 0 };
        for (int k = 0; k < m; k++) {
            double row[3] = { 2 * ring[2 * k], 2 * ring[2 * k + 1], 1 }, v = ring[2 * k] * ring[2 * k] + ring[2 * k + 1] * ring[2 * k + 1];
            for (int p = 0; p < 3; p++) { for (int q = 0; q < 3; q++) a[p][q] += row[p] * row[q]; rhs[p] += row[p] * v; }
        }
        double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
                   + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        if (fabs(det) <= 1e-9) continue;
        double sol[3];
        for (int c = 0; c < 3; c++) {
            double b[3][3];
            memcpy(b, a, sizeof b);
            for (int p = 0; p < 3; p++) b[p][c] = rhs[p];
            sol[c] = (b[0][0] * (b[1][1] * b[2][2] - b[1][2] * b[2][1]) - b[0][1] * (b[1][0] * b[2][2] - b[1][2] * b[2][0])
                    + b[0][2] * (b[1][0] * b[2][1] - b[1][1] * b[2][0])) / det;
        }
        double rr = sol[2] + sol[0] * sol[0] + sol[1] * sol[1];
        if (!(rr > 0)) continue;
        double rad = sqrt(rr);
        int onCircle = 1;
        for (int k = 0; k < m; k++) if (fabs(hypot(ring[2 * k] - sol[0], ring[2 * k + 1] - sol[1]) - rad) >= 0.005 * rad) onCircle = 0;
        if (!onCircle) continue;
        sx += sol[0] * m; sz += sol[1] * m; weight += m;
    }
    free(used); free(ring);
    if (weight <= 0) return 0;
    out[0] = (float)(sx / weight); out[1] = (float)(sz / weight);
    return 1;
}

/* the axis of sky call c (object entry `object`) whose visible vertex positions are pts: fitted now, else the last fit of that
 * object (kept in the model's space: world = local * R + T), else the model's origin */
static void sky_axis(HleSkyAxis *known, const HleCall *c, uint32_t object, const float *pts, int n, float out[2])
{
    const float *m = c->mv;   /* row-major: rows 0..2 the rotation, row 3 the translation */
    float det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    float centre[2];
    if (fit_axis(pts, n, centre) && fabsf(det) > 1e-12f) {
        /* local = (world - T) * R^-1 (row vectors), R^-1 by the adjugate */
        float inv[9] = {
            (m[5] * m[10] - m[6] * m[9]) / det, (m[2] * m[9] - m[1] * m[10]) / det, (m[1] * m[6] - m[2] * m[5]) / det,
            (m[6] * m[8] - m[4] * m[10]) / det, (m[0] * m[10] - m[2] * m[8]) / det, (m[2] * m[4] - m[0] * m[6]) / det,
            (m[4] * m[9] - m[5] * m[8]) / det, (m[1] * m[8] - m[0] * m[9]) / det, (m[0] * m[5] - m[1] * m[4]) / det };
        float d[3] = { centre[0] - m[12], 0, centre[1] - m[14] };
        for (int j = 0; j < 3; j++) known->centre[j] = d[0] * inv[j] + d[1] * inv[3 + j] + d[2] * inv[6 + j];
        known->object = object; known->valid = 1;
    }
    if (known->valid && known->object == object) {
        const float *l = known->centre;
        out[0] = l[0] * m[0] + l[1] * m[4] + l[2] * m[8] + m[12];
        out[1] = l[0] * m[2] + l[1] * m[6] + l[2] * m[10] + m[14];
    } else { out[0] = m[12]; out[1] = m[14]; }
}

static int is_sky_call(const HleFrame *f, int ci)
{
    int o = f->calls[ci].objectIndex;
    if (o < 0 || o >= f->nobjs) return 0;
    size_t len = strlen(f->objects[o].name);
    return len >= 6 && strcmp(f->objects[o].name + len - 6, "SKYSKY") == 0;
}

/* the frame's vertex i (own: the frame's vertices) and its shift to the one shown (shown: the vertices drawn, own or blended) */
static void read_vertex(const uint8_t *own, const uint8_t *shown, int i, SkyVertex *v)
{
    const uint8_t *p = own + (size_t)i * HLE_VERTEX_STRIDE, *q = shown + (size_t)i * HLE_VERTEX_STRIDE;
    float fl[9], sh[9];
    memcpy(fl, p, sizeof fl);
    memcpy(sh, q, sizeof sh);
    memcpy(v->pos, fl, sizeof v->pos); memcpy(v->st, fl + 4, sizeof v->st); memcpy(v->world, fl + 6, sizeof v->world);
    for (int k = 0; k < 4; k++) v->rgba[k] = p[36 + k];
    for (int k = 0; k < 4; k++) v->shift[k] = sh[k] - fl[k];
    for (int k = 0; k < 3; k++) v->world_shift[k] = sh[6 + k] - fl[6 + k];
}

static void set_triangle(HleSkyTriangle *t, const SkySurface *s, const SkyVertex c[3], int call, int texture)
{
    float r[3], rmax = 0;
    for (int k = 0; k < 3; k++) {
        memcpy(t->st[k], c[k].st, sizeof t->st[k]); memcpy(t->world[k], c[k].world, sizeof t->world[k]);
        r[k] = radius_of(s, &c[k]); if (r[k] > rmax) rmax = r[k];
    }
    t->axis[0] = s->axis[0]; t->axis[1] = s->axis[1];
    t->call = call; t->texture = texture;
    int near = 0, apex = -1;
    for (int k = 0; k < 3; k++) if (r[k] < APEX_RADIUS * rmax) { near++; apex = k; }
    t->apex = near == 1 ? apex : -1;
    int ref = t->apex == 0 ? 1 : 0;
    float a0 = angle_of(s, &c[ref]);
    for (int k = 0; k < 3; k++) t->angle[k] = k == t->apex ? 0 : a0 + wrapped(angle_of(s, &c[k]) - a0);
}

/* (lowest, highest) angle of a triangle with no corner on the axis; 0 for a lid's */
static int angle_range(const HleSkyTriangle *t, float range[2])
{
    if (t->apex >= 0) return 0;
    range[0] = fminf(t->angle[0], fminf(t->angle[1], t->angle[2]));
    range[1] = fmaxf(t->angle[0], fmaxf(t->angle[1], t->angle[2]));
    return 1;
}

#define GROW(ptr, cap, need, init) do { if ((need) > (cap)) { int nc_ = (cap) ? (cap) * 2 : (init); while (nc_ < (need)) nc_ *= 2; \
    void *np_ = realloc((ptr), sizeof *(ptr) * (size_t)nc_); if (!np_) return 0; (ptr) = np_; (cap) = nc_; } } while (0)

int hle_sky_build(HleSkyDome *dome, HleSkyAxis *known, const HleFrame *f, const uint8_t *verts)
{
    const uint8_t *own = f->verts;   /* the surface is built from these; `verts` are the ones shown */
    make_lines();
    dome->nbytes = 0; dome->nspans = 0; dome->ntris = 0; dome->npanels = 0;
    if (dome->capranges < f->ndraws) {
        int *nf = realloc(dome->spanFirst, sizeof *nf * (size_t)f->ndraws);
        if (!nf) return 0;
        dome->spanFirst = nf;
        int *nn = realloc(dome->spanCount, sizeof *nn * (size_t)f->ndraws);
        if (!nn) return 0;
        dome->spanCount = nn; dome->capranges = f->ndraws;
    }
    for (int i = 0; i < f->ndraws; i++) dome->spanCount[i] = -1;
    SkyList out = { 0 };
    int any = 0;
    for (int ci = 0; ci < f->ncalls; ci++) {
        if (!is_sky_call(f, ci)) continue;
        const HleCall *c = &f->calls[ci];
        /* world -> framebuffer clip as the interpreter projects it: the call's projection, its viewport in the framebuffer, z to (z + w) / 2 */
        float W = (float)f->fbW, H = (float)f->fbH;
        float vsx = c->vpScale[0] / 4.0f, vsy = c->vpScale[1] / 4.0f, vtx = c->vpTrans[0] / 4.0f, vty = c->vpTrans[1] / 4.0f;
        SkySurface s;
        for (int row = 0; row < 4; row++) {
            const float *p = c->proj + 4 * row;
            s.project[4 * row + 0] = p[0] * 2 * vsx / W + p[3] * (2 * vtx / W - 1);
            s.project[4 * row + 1] = p[1] * 2 * vsy / H + p[3] * (1 - 2 * vty / H);
            s.project[4 * row + 2] = 0.5f * p[2] + 0.5f * p[3];
            s.project[4 * row + 3] = p[3];
        }
        /* its draws' vertices: the projection must give the game's own positions */
        int npts = 0, ok = 1;
        for (int i = 0; i < f->ndraws; i++) {
            const HleDraw *d = &f->draws[i];
            if (d->call != ci || d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
            for (uint32_t v = d->first; v < d->first + d->n && ok; v++) {
                SkyVertex x;
                float pos[4];
                read_vertex(own, verts, (int)v, &x);
                project(s.project, x.world, pos);
                float e = 0;
                for (int k = 0; k < 4; k++) e += (pos[k] - x.pos[k]) * (pos[k] - x.pos[k]);
                if (sqrtf(e) > 1e-3f * fmaxf(1, fabsf(x.pos[3]))) ok = 0;
            }
            npts += (int)d->n;
        }
        if (!ok || npts == 0) continue;
        float *pts = malloc(sizeof *pts * 3 * (size_t)npts);
        if (!pts) continue;
        int np = 0;
        for (int i = 0; i < f->ndraws; i++) {
            const HleDraw *d = &f->draws[i];
            if (d->call != ci || d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
            for (uint32_t v = d->first; v < d->first + d->n; v++) {
                SkyVertex x;
                read_vertex(own, verts, (int)v, &x);
                memcpy(pts + 3 * np++, x.world, sizeof x.world);
            }
        }
        sky_axis(known, c, f->objects[c->objectIndex].entry, pts, np, s.axis);
        free(pts);
        for (int i = 0; i < f->ndraws; i++) {
            const HleDraw *d = &f->draws[i];
            if (d->call != ci || d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
            int texture = d->ntiles > 0 ? d->tex[0] : -1, ntri = (int)(d->n / 3);
            /* the draw's triangles grouped into panels (one angle range each; lids: one group of no panel), a panel's together */
            GROW(dome->tris, dome->captris, dome->ntris + ntri, 64);
            int placed = 0;
            char *done = calloc((size_t)ntri, 1);
            if (!done) continue;
            dome->spanFirst[i] = dome->nspans; dome->spanCount[i] = 0;
            while (placed < ntri) {
                int lead = 0;
                while (done[lead]) lead++;
                SkyVertex lc[3];
                for (int k = 0; k < 3; k++) read_vertex(own, verts, (int)d->first + 3 * lead + k, &lc[k]);
                HleSkyTriangle lt;
                set_triangle(&lt, &s, lc, ci, texture);
                float lr[2], r[2];
                int isPanel = angle_range(&lt, lr);
                int groupFirst = dome->ntris, start = out.n;
                for (int t = lead; t < ntri; t++) {
                    if (done[t]) continue;
                    SkyVertex c3[3];
                    for (int k = 0; k < 3; k++) read_vertex(own, verts, (int)d->first + 3 * t + k, &c3[k]);
                    HleSkyTriangle tt;
                    set_triangle(&tt, &s, c3, ci, texture);
                    int hasRange = angle_range(&tt, r);
                    if (t != lead && (isPanel ? !(hasRange && hypotf(r[0] - lr[0], r[1] - lr[1]) < 1e-3f) : hasRange)) continue;
                    done[t] = 1; placed++;
                    dome->tris[dome->ntris++] = tt;
                    round_triangle(&s, c3, &out);
                }
                GROW(dome->spans, dome->capspans, dome->nspans + 1, 16);
                int panel = -1;
                if (isPanel) {
                    GROW(dome->panelFirst, dome->cappanels, dome->npanels + 1, 16);
                    if (dome->cappanels > 0) {
                        int *npc = realloc(dome->panelCount, sizeof *npc * (size_t)dome->cappanels);
                        if (!npc) { free(done); return 0; }
                        dome->panelCount = npc;
                    }
                    panel = dome->npanels++;
                    dome->panelFirst[panel] = groupFirst; dome->panelCount[panel] = dome->ntris - groupFirst;
                }
                dome->spans[dome->nspans].first = start; dome->spans[dome->nspans].count = out.n - start;
                dome->spans[dome->nspans].panel = panel;
                dome->nspans++; dome->spanCount[i]++;
            }
            free(done);
            any = 1;
        }
    }
    if (any) {
        size_t need = (size_t)out.n * HLE_VERTEX_STRIDE;
        if (dome->capbytes < need) {
            uint8_t *nb = realloc(dome->bytes, need);
            if (!nb) { free(out.v); return 0; }
            dome->bytes = nb; dome->capbytes = need;
        }
        for (int i = 0; i < out.n; i++) {
            uint8_t *p = dome->bytes + (size_t)i * HLE_VERTEX_STRIDE;
            const SkyVertex *v = &out.v[i];
            float fl[9] = { v->pos[0] + v->shift[0], v->pos[1] + v->shift[1], v->pos[2] + v->shift[2], v->pos[3] + v->shift[3],
                            v->st[0], v->st[1], v->world[0] + v->world_shift[0], v->world[1] + v->world_shift[1], v->world[2] + v->world_shift[2] };
            memcpy(p, fl, sizeof fl);
            for (int k = 0; k < 4; k++) { float c = roundf(v->rgba[k]); p[36 + k] = (uint8_t)(c < 0 ? 0 : c > 255 ? 255 : c); }
        }
        dome->nbytes = need;
    }
    free(out.v);
    return any;
}

/* ---- seams (RHLESkySeams.swift) ---- */

#define SEAM_CROSSFADE 1.0f   /* half the width of the cross-fade at a panel's edge, texels */
#define SEAM_MAX_EDGES 16
#define SEAM_MAX_NEIGHBOURS 16

typedef struct { int w, h, texW, texH, modeS, modeT; unsigned char *rgba; } SkyImage;

/* bilinear sample at texture coordinates st (texel i's centre at i), with the image's address modes */
static void image_sample(const SkyImage *im, float s, float t, float out[4])
{
    float kx = (float)im->w / (float)im->texW, ky = (float)im->h / (float)im->texH;
    float x = (s + 0.5f) * kx - 0.5f, y = (t + 0.5f) * ky - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - (float)x0, fy = y - (float)y0;
    for (int c = 0; c < 4; c++) out[c] = 0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int xi = x0 + i, yj = y0 + j, n, m;
            n = im->w; m = im->modeS;
            xi = m == 2 ? (xi < 0 ? 0 : xi >= n ? n - 1 : xi) : m == 1 ? (((xi % (2 * n)) + 2 * n) % (2 * n) < n ? ((xi % (2 * n)) + 2 * n) % (2 * n) : 2 * n - 1 - ((xi % (2 * n)) + 2 * n) % (2 * n)) : ((xi % n) + n) % n;
            n = im->h; m = im->modeT;
            yj = m == 2 ? (yj < 0 ? 0 : yj >= n ? n - 1 : yj) : m == 1 ? (((yj % (2 * n)) + 2 * n) % (2 * n) < n ? ((yj % (2 * n)) + 2 * n) % (2 * n) : 2 * n - 1 - ((yj % (2 * n)) + 2 * n) % (2 * n)) : ((yj % n) + n) % n;
            float wgt = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
            const unsigned char *p = im->rgba + ((size_t)yj * (size_t)im->w + (size_t)xi) * 4;
            for (int c = 0; c < 4; c++) out[c] += wgt * (float)p[c];
        }
}

/* st of triangle t at (angle, height) (extrapolated), and whether the point is inside it (within margin); 0 when undefined */
static int tri_st(const HleSkyTriangle *t, float angle, float height, float margin, float st[2], int *inside)
{
    if (t->apex < 0) {
        float a = t->angle[0] + wrapped(angle - t->angle[0]);
        float e1x = t->angle[1] - t->angle[0], e1y = t->world[1][1] - t->world[0][1];
        float e2x = t->angle[2] - t->angle[0], e2y = t->world[2][1] - t->world[0][1];
        float qx = a - t->angle[0], qy = height - t->world[0][1];
        float det = e1x * e2y - e1y * e2x;
        if (fabsf(det) <= 1e-9f) return 0;
        float l1 = (qx * e2y - qy * e2x) / det, l2 = (e1x * qy - e1y * qx) / det, l0 = 1 - l1 - l2;
        for (int k = 0; k < 2; k++) st[k] = t->st[0][k] * l0 + t->st[1][k] * l1 + t->st[2][k] * l2;
        *inside = l0 >= -margin && l1 >= -margin && l2 >= -margin;
        return 1;
    }
    /* a lid: across its rim edge by angle, then up to the apex by height */
    int ap = t->apex, r0 = (ap + 1) % 3, r1 = (ap + 2) % 3;
    float a0 = atan2f(t->world[r0][2] - t->axis[1], t->world[r0][0] - t->axis[0]);
    float a1 = atan2f(t->world[r1][2] - t->axis[1], t->world[r1][0] - t->axis[0]);
    float span = wrapped(a1 - a0);
    if (fabsf(span) <= 1e-6f) return 0;
    float u = wrapped(angle - a0) / span;
    float rimY = t->world[r0][1] + (t->world[r1][1] - t->world[r0][1]) * u;
    if (fabsf(t->world[ap][1] - rimY) <= 1e-3f) return 0;
    float v = (height - rimY) / (t->world[ap][1] - rimY);
    for (int k = 0; k < 2; k++) {
        float rim = t->st[r0][k] + (t->st[r1][k] - t->st[r0][k]) * u;
        st[k] = rim + (t->st[ap][k] - rim) * v;
    }
    *inside = u >= -margin && u <= 1 + margin && v >= -margin && v <= 1 + margin;
    return 1;
}

typedef struct { float ax, ay, bx, by, nx, ny; } SeamEdge;   /* a panel outline edge in texture space, outward normal */

static float edge_fraction(const SeamEdge *e, float x, float y)
{
    float dx = e->bx - e->ax, dy = e->by - e->ay, l = dx * dx + dy * dy;
    float u = ((x - e->ax) * dx + (y - e->ay) * dy) / (l > 1e-12f ? l : 1e-12f);
    return u < 0 ? 0 : u > 1 ? 1 : u;
}

/* the outline of panel triangles tris[0..n) (edges not shared by two of them) in texture space */
static int panel_outline(const HleSkyTriangle *tris, int n, SeamEdge *out, int max)
{
    int count = 0;
    for (int t = 0; t < n; t++)
        for (int k = 0; k < 3; k++) {
            const float *a = tris[t].st[k], *b = tris[t].st[(k + 1) % 3], *o = tris[t].st[(k + 2) % 3];
            if (hypotf(a[0] - b[0], a[1] - b[1]) < 1e-3f) continue;
            int shared = 0;
            for (int u = 0; u < n && !shared; u++)
                for (int j = 0; j < 3 && !shared; j++) {
                    if (u == t && j == k) continue;
                    const float *c = tris[u].st[j], *d = tris[u].st[(j + 1) % 3];
                    if ((hypotf(c[0] - a[0], c[1] - a[1]) < 1e-3f && hypotf(d[0] - b[0], d[1] - b[1]) < 1e-3f) ||
                        (hypotf(c[0] - b[0], c[1] - b[1]) < 1e-3f && hypotf(d[0] - a[0], d[1] - a[1]) < 1e-3f)) shared = 1;
                }
            if (shared || count == max) continue;
            float dx = b[0] - a[0], dy = b[1] - a[1], l = hypotf(dx, dy);
            float nx = dy / l, ny = -dx / l;
            if (nx * (o[0] - a[0]) + ny * (o[1] - a[1]) > 0) { nx = -nx; ny = -ny; }
            SeamEdge e = { a[0], a[1], b[0], b[1], nx, ny };
            out[count++] = e;
        }
    return count;
}

/* the nearest outline edge to (x, y) and the signed distance to the outline (negative inside the panel's triangles) */
static int outline_nearest(const SeamEdge *edges, int ne, const HleSkyTriangle *tris, int n, float x, float y, float *dist)
{
    int best = -1;
    float bd = 0;
    for (int e = 0; e < ne; e++) {
        float u = edge_fraction(&edges[e], x, y);
        float qx = edges[e].ax + (edges[e].bx - edges[e].ax) * u, qy = edges[e].ay + (edges[e].by - edges[e].ay) * u;
        float d = hypotf(x - qx, y - qy);
        if (best < 0 || d < bd) { best = e; bd = d; }
    }
    if (best < 0) return -1;
    int inside = 0;
    for (int t = 0; t < n && !inside; t++) {
        const float (*c)[2] = tris[t].st;
        float s0 = (c[1][0] - c[0][0]) * (y - c[0][1]) - (c[1][1] - c[0][1]) * (x - c[0][0]);
        float s1 = (c[2][0] - c[1][0]) * (y - c[1][1]) - (c[2][1] - c[1][1]) * (x - c[1][0]);
        float s2 = (c[0][0] - c[2][0]) * (y - c[2][1]) - (c[0][1] - c[2][1]) * (x - c[2][0]);
        inside = (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
    }
    *dist = inside ? -bd : bd;
    return best;
}

/* a panel's texture point -> (angle, height) on the sky, through its first triangle's map (extrapolated) */
typedef struct { float p0[2], s0[2], m[4]; } PanelMap;   /* (angle, height) - p0 = m (st - s0), m row-major */

static int panel_map(const HleSkyTriangle *t, PanelMap *pm)
{
    if (t->apex >= 0) return 0;
    float P[4] = { t->angle[1] - t->angle[0], t->angle[2] - t->angle[0], t->world[1][1] - t->world[0][1], t->world[2][1] - t->world[0][1] };
    float S[4] = { t->st[1][0] - t->st[0][0], t->st[2][0] - t->st[0][0], t->st[1][1] - t->st[0][1], t->st[2][1] - t->st[0][1] };
    float dp = P[0] * P[3] - P[1] * P[2], ds = S[0] * S[3] - S[1] * S[2];
    if (fabsf(dp) <= 1e-9f || fabsf(ds) <= 1e-9f) return 0;
    float Si[4] = { S[3] / ds, -S[1] / ds, -S[2] / ds, S[0] / ds };
    pm->m[0] = P[0] * Si[0] + P[1] * Si[2]; pm->m[1] = P[0] * Si[1] + P[1] * Si[3];
    pm->m[2] = P[2] * Si[0] + P[3] * Si[2]; pm->m[3] = P[2] * Si[1] + P[3] * Si[3];
    pm->p0[0] = t->angle[0]; pm->p0[1] = t->world[0][1];
    pm->s0[0] = t->st[0][0]; pm->s0[1] = t->st[0][1];
    return 1;
}
static void panel_position(const PanelMap *pm, float s, float t, float out[2])
{
    float ds = s - pm->s0[0], dt = t - pm->s0[1];
    out[0] = pm->p0[0] + pm->m[0] * ds + pm->m[1] * dt;
    out[1] = pm->p0[1] + pm->m[2] * ds + pm->m[3] * dt;
}

typedef struct {
    int first, count;                    /* the panel's triangles in the dome */
    int neighbours[SEAM_MAX_NEIGHBOURS];   /* triangles across its edges */
    int nneighbours;
    uint64_t key;
} SeamPlan;

static int seam_plan(const HleSkyDome *dome, const HleFrame *f, int panel, SeamPlan *plan)
{
    const HleSkyTriangle *own = &dome->tris[dome->panelFirst[panel]];
    int n = dome->panelCount[panel];
    if (own->texture < 0 || own->texture >= f->ntex) return 0;
    const HleTexInfo *info = &f->tex[own->texture];
    if (info->modeS != 2 || info->modeT != 2 || info->w <= 0 || info->h <= 0) return 0;
    PanelMap pm;
    if (!panel_map(own, &pm)) return 0;
    SeamEdge edges[SEAM_MAX_EDGES];
    int ne = panel_outline(own, n, edges, SEAM_MAX_EDGES);
    plan->first = dome->panelFirst[panel]; plan->count = n; plan->nneighbours = 0;
    static const float along[3] = { 0.2f, 0.5f, 0.8f };
    for (int e = 0; e < ne; e++)
        for (int k = 0; k < 3; k++) {
            float s = edges[e].ax + (edges[e].bx - edges[e].ax) * along[k] + edges[e].nx * 0.25f;
            float t = edges[e].ay + (edges[e].by - edges[e].ay) * along[k] + edges[e].ny * 0.25f, at[2], st[2];
            panel_position(&pm, s, t, at);
            for (int j = 0; j < dome->ntris; j++) {
                int inside = 0;
                if (j >= plan->first && j < plan->first + n) continue;
                if (dome->tris[j].call != own->call || !tri_st(&dome->tris[j], at[0], at[1], 1e-4f, st, &inside) || !inside) continue;
                int seen = 0;
                for (int q = 0; q < plan->nneighbours; q++) if (plan->neighbours[q] == j) seen = 1;
                if (!seen && plan->nneighbours < SEAM_MAX_NEIGHBOURS) plan->neighbours[plan->nneighbours++] = j;
                break;
            }
        }
    if (plan->nneighbours == 0) return 0;
    /* the key: the panel's texture and geometry and its neighbours', relative to the panel's first corner */
    float a0 = atan2f(own->world[0][2] - own->axis[1], own->world[0][0] - own->axis[0]), y0 = own->world[0][1];
    uint64_t h = 0xcbf29ce484222325ull;
#define MIX(v) (h = (h ^ (uint64_t)(v)) * 0x100000001b3ull)
#define MIXQ(x, q) MIX((uint64_t)(int64_t)lroundf((x) / (q)))
    for (int i = 0; i <= n + plan->nneighbours; i++) {
        if (i == n) { MIX(0xFFFF); continue; }
        const HleSkyTriangle *t = i < n ? &own[i] : &dome->tris[plan->neighbours[i - n - 1]];
        MIX(t->texture >= 0 && t->texture < f->ntex ? f->tex[t->texture].key : 0);
        for (int k = 0; k < 3; k++) {
            float dx = t->world[k][0] - t->axis[0], dz = t->world[k][2] - t->axis[1];
            MIXQ(t->st[k][0], 1.0f / 16); MIXQ(t->st[k][1], 1.0f / 16);
            MIXQ(wrapped(atan2f(dz, dx) - a0), 1e-3f); MIXQ(t->world[k][1] - y0, 1.0f);
            MIXQ(hypotf(dx, dz) / 1000, 1e-2f);
        }
    }
#undef MIX
#undef MIXQ
    plan->key = h;
    return 1;
}

/* the padded image of a plan (malloc'd rgba, *w x *h) */
static unsigned char *seam_pad(HleTexCache *tc, const HleSkyDome *dome, const HleFrame *f, const SeamPlan *plan, int *ow, int *oh)
{
    const HleSkyTriangle *own = &dome->tris[plan->first];
    const HleTexInfo *info = &f->tex[own->texture];
    SkyImage src = { 0 };
    src.rgba = hle_tex_image(tc, own->texture, f, &src.w, &src.h);
    if (!src.rgba) return NULL;
    src.texW = info->w; src.texH = info->h; src.modeS = info->modeS; src.modeT = info->modeT;
    PanelMap pm;
    if (!panel_map(own, &pm)) { free(src.rgba); return NULL; }
    SkyImage across[SEAM_MAX_NEIGHBOURS];
    for (int q = 0; q < plan->nneighbours; q++) {
        const HleSkyTriangle *t = &dome->tris[plan->neighbours[q]];
        memset(&across[q], 0, sizeof across[q]);
        if (t->texture < 0 || t->texture >= f->ntex) continue;
        across[q].rgba = hle_tex_image(tc, t->texture, f, &across[q].w, &across[q].h);
        across[q].texW = f->tex[t->texture].w; across[q].texH = f->tex[t->texture].h;
        across[q].modeS = f->tex[t->texture].modeS; across[q].modeT = f->tex[t->texture].modeT;
    }
    SeamEdge edges[SEAM_MAX_EDGES];
    int ne = panel_outline(own, plan->count, edges, SEAM_MAX_EDGES);
    float kx = (float)src.w / (float)src.texW, ky = (float)src.h / (float)src.texH;
    int padX = (int)lroundf((float)HLE_SKY_PADDING * kx), padY = (int)lroundf((float)HLE_SKY_PADDING * ky);
    if (padX < 1) padX = 1;
    if (padY < 1) padY = 1;
    int w = src.w + 2 * padX, h = src.h + 2 * padY;
    unsigned char *out = malloc((size_t)w * (size_t)h * 4);
    if (out) {
        for (int py = 0; py < h; py++)
            for (int px = 0; px < w; px++) {
                int sx = px - padX, sy = py - padY;
                float s = ((float)sx + 0.5f) / kx - 0.5f, t = ((float)sy + 0.5f) / ky - 0.5f, colour[4], d = 0;
                if (sx >= 0 && sx < src.w && sy >= 0 && sy < src.h) {
                    const unsigned char *p = src.rgba + ((size_t)sy * (size_t)src.w + (size_t)sx) * 4;
                    for (int c = 0; c < 4; c++) colour[c] = p[c];
                } else image_sample(&src, s, t, colour);
                int e = outline_nearest(edges, ne, own, plan->count, s, t, &d);
                if (e >= 0 && d > -SEAM_CROSSFADE) {
                    float sky[2], probe[2], u = edge_fraction(&edges[e], s, t);
                    panel_position(&pm, s, t, sky);
                    panel_position(&pm, edges[e].ax + (edges[e].bx - edges[e].ax) * u + edges[e].nx * 0.25f,
                                   edges[e].ay + (edges[e].by - edges[e].ay) * u + edges[e].ny * 0.25f, probe);
                    for (int q = 0; q < plan->nneighbours; q++) {
                        float st[2], there[2];
                        int inside = 0, unused;
                        const HleSkyTriangle *nt = &dome->tris[plan->neighbours[q]];
                        if (!tri_st(nt, probe[0], probe[1], 1e-4f, st, &inside) || !inside) continue;
                        if (across[q].rgba && tri_st(nt, sky[0], sky[1], 1e-4f, there, &unused)) {
                            float other[4], r = (d + SEAM_CROSSFADE) / (2 * SEAM_CROSSFADE);
                            r = r < 0 ? 0 : r > 1 ? 1 : r;
                            image_sample(&across[q], there[0], there[1], other);
                            for (int c = 0; c < 4; c++) colour[c] = colour[c] * (1 - r) + other[c] * r;
                        }
                        break;
                    }
                }
                unsigned char *o = out + ((size_t)py * (size_t)w + (size_t)px) * 4;
                for (int c = 0; c < 4; c++) { float v = roundf(colour[c]); o[c] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v); }
            }
    }
    for (int q = 0; q < plan->nneighbours; q++) free(across[q].rgba);
    free(src.rgba);
    *ow = w; *oh = h;
    return out;
}

GLuint hle_sky_panel_texture(HleRenderer *r, const HleFrame *f, int panel, int mayMake, int *made)
{
    SeamPlan plan;
    *made = 0;
    if (!seam_plan(&r->sky, f, panel, &plan)) return 0;
    for (int k = 0; k < r->nskyPanels; k++)
        if (r->skyPanels[k].key == plan.key) { r->skyPanels[k].lastFrame = r->skyFrame; return r->skyPanels[k].tex; }
    if (!mayMake) return 0;
    int w = 0, h = 0;
    unsigned char *img = seam_pad(&r->textures, &r->sky, f, &plan, &w, &h);
    GLuint tex = 0;
    if (img) {
        HleMipChain m;
        if (hle_mip_chain(img, w, h, &m) == 0) {
            tex = gl_texture_rgba(m.w[0], m.h[0], m.data);
            for (int k = 1; tex && k < m.levels; k++)
                glTexImage2D(GL_TEXTURE_2D, k, GL_RGBA8, m.w[k], m.h[k], 0, GL_RGBA, GL_UNSIGNED_BYTE, m.data + m.offset[k]);
            if (tex) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, m.levels - 1);
            hle_mip_chain_free(&m);
        }
        free(img);
    }
    *made = 1;
    if (r->nskyPanels == r->capskyPanels) {
        int cap = r->capskyPanels ? r->capskyPanels * 2 : 32;
        HleSkyPanelTexture *n = realloc(r->skyPanels, sizeof *n * (size_t)cap);
        if (!n) { if (tex) glDeleteTextures(1, &tex); return 0; }
        r->skyPanels = n; r->capskyPanels = cap;
    }
    /* kept even when it could not be made (tex 0), so that it is not tried again */
    r->skyPanels[r->nskyPanels].key = plan.key; r->skyPanels[r->nskyPanels].tex = tex;
    r->skyPanels[r->nskyPanels].lastFrame = r->skyFrame;
    r->nskyPanels++;
    return tex;
}

void hle_sky_panels_end_frame(HleRenderer *r)
{
    r->skyFrame++;
    if (r->skyFrame % 60) return;
    int keep = 0;
    for (int k = 0; k < r->nskyPanels; k++) {
        if (r->skyFrame - r->skyPanels[k].lastFrame >= 600) { if (r->skyPanels[k].tex) glDeleteTextures(1, &r->skyPanels[k].tex); continue; }
        r->skyPanels[keep++] = r->skyPanels[k];
    }
    r->nskyPanels = keep;
}

void hle_sky_free(HleRenderer *r)
{
    HleSkyDome *dome = &r->sky;
    free(dome->bytes); free(dome->spanFirst); free(dome->spanCount); free(dome->spans); free(dome->tris);
    free(dome->panelFirst); free(dome->panelCount);
    memset(dome, 0, sizeof *dome);
    for (int k = 0; k < r->nskyPanels; k++) if (r->skyPanels[k].tex) glDeleteTextures(1, &r->skyPanels[k].tex);
    free(r->skyPanels);
    r->skyPanels = NULL; r->nskyPanels = r->capskyPanels = 0;
}
