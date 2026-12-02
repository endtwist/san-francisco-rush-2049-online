/* Rush2049-Win/src/hle_widescreen.c — the widescreen race layout (high quality; NOT the N64's layout). Port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEWidescreen.swift (RHLEWidescreenLayout); see there for the rules:
 *  - views = the scissors of the frame's 3D draws; the framebuffer x axis is cut at every view edge, and the extra width
 *    goes to the columns a view covers, by their size; each view is drawn centred in its widened range at the 4:3 scale;
 *  - HUD = texture / fill rectangles and the HUD's 3D icons (w < 48), grouped into elements of touching boxes, each
 *    anchored by the third of its view (or column) it sits in; a fill across the framebuffer or across a column outside
 *    the views is stretched over the same range of the target. */
#include "hle_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ICON_MAX_W 48.0f

typedef struct { float x0, y0, x1, y1; } Box;
typedef struct { float fb0, fb1, t0, t1; } Range;

static float cx_of(const Box *b) { return (b->x0 + b->x1) / 2; }
static float cy_of(const Box *b) { return (b->y0 + b->y1) / 2; }
static int touches(const Box *a, const Box *b, float gap)
{
    return a->x0 - gap <= b->x1 && b->x0 - gap <= a->x1 && a->y0 - gap <= b->y1 && b->y0 - gap <= a->y1;
}
static int contains(const Box *b, float x, float y) { return x >= b->x0 && x <= b->x1 && y >= b->y0 && y <= b->y1; }
static Box scissor_box(const HleDraw *d)
{
    Box b = { (float)d->scissor[0] / 4, (float)d->scissor[1] / 4, (float)d->scissor[2] / 4, (float)d->scissor[3] / 4 };
    return b;
}
static int same_box(const Box *a, const Box *b) { return a->x0 == b->x0 && a->x1 == b->x1 && a->y0 == b->y0 && a->y1 == b->y1; }
static int cmp_float(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

typedef struct {
    float W, tw, s;
    Range *cols; int ncols;
} Map;

static float base_x(const Map *m, float x) { return m->tw / 2 + (x - m->W / 2) * m->s; }
static float target_x(const Map *m, float x)
{
    for (int k = 0; k < m->ncols; k++) if (fabsf(m->cols[k].fb0 - x) < 0.01f) return m->cols[k].t0;
    for (int k = 0; k < m->ncols; k++) if (fabsf(m->cols[k].fb1 - x) < 0.01f) return m->cols[k].t1;
    for (int k = 0; k < m->ncols; k++) {
        const Range *c = &m->cols[k];
        if (x >= c->fb0 && x <= c->fb1) return c->t0 + (x - c->fb0) / fmaxf(c->fb1 - c->fb0, 1e-3f) * (c->t1 - c->t0);
    }
    return base_x(m, x);
}
static float centre_shift(const Map *m, const Range *c) { return (c->t0 + c->t1) / 2 - base_x(m, (c->fb0 + c->fb1) / 2); }
static float anchored_shift(const Map *m, const Range *c, const Box *b)
{
    float third = (c->fb1 - c->fb0) / 3, x = cx_of(b);
    if (x < c->fb0 + third) return c->t0 - base_x(m, c->fb0);
    if (x > c->fb1 - third) return c->t1 - base_x(m, c->fb1);
    return centre_shift(m, c);
}
static int find_root(int *parent, int a)
{
    while (parent[a] != a) { parent[a] = parent[parent[a]]; a = parent[a]; }
    return a;
}

int hle_wide_layout(HleWideLayout *L, const HleFrame *f, const uint8_t *verts, int width, int height, float squeeze)
{
    (void)height;
    L->maxViewWidening = 1;
    if (!(squeeze < 0.999f) || f->fbW <= 0 || f->fbH <= 0 || f->ndraws <= 0) return 0;
    if (L->cap < f->ndraws) {
        HleWidePlacement *np = realloc(L->p, sizeof *np * (size_t)f->ndraws);
        if (!np) return 0;
        L->p = np; L->cap = f->ndraws;
    }
    int n = f->ndraws, ok = 0;
    float W = (float)f->fbW, H = (float)f->fbH, tw = (float)width;
    Box *boxes = calloc((size_t)n, sizeof *boxes);
    unsigned char *has = calloc((size_t)n, 1), *screen = calloc((size_t)n, 1);
    Box *views = calloc((size_t)n, sizeof *views);
    Range *vt = calloc((size_t)n, sizeof *vt);
    float *cuts = calloc((size_t)n * 2 + 2, sizeof *cuts);
    Range *cols = calloc((size_t)n * 2 + 2, sizeof *cols);
    unsigned char *covered = calloc((size_t)n * 2 + 2, 1);
    int *hud = calloc((size_t)n, sizeof *hud), *parent = calloc((size_t)n, sizeof *parent);
    Box *elem = calloc((size_t)n, sizeof *elem);
    unsigned char *elemSet = calloc((size_t)n, 1);
    if (!boxes || !has || !screen || !views || !vt || !cuts || !cols || !covered || !hud || !parent || !elem || !elemSet) goto done;
    memset(L->p, 0, sizeof *L->p * (size_t)n);
    /* framebuffer boxes; screen-space draws */
    for (int i = 0; i < n; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->n == 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        Box b = { INFINITY, INFINITY, -INFINITY, -INFINITY };
        float wMin = INFINITY, wMax = -INFINITY;
        for (uint32_t v = d->first; v < d->first + d->n; v++) {
            float p[4];
            memcpy(p, verts + (size_t)v * HLE_VERTEX_STRIDE, sizeof p);
            float w = p[3];
            if (w < wMin) wMin = w;
            if (w > wMax) wMax = w;
            if (!(w > 0)) continue;
            float x = (p[0] / w + 1) * W / 2, y = (1 - p[1] / w) * H / 2;
            b.x0 = fminf(b.x0, x); b.x1 = fmaxf(b.x1, x); b.y0 = fminf(b.y0, y); b.y1 = fmaxf(b.y1, y);
        }
        if (!(b.x0 <= b.x1)) continue;
        boxes[i] = b; has[i] = 1;
        screen[i] = d->kind != 0 || (wMin > 0 && wMax < ICON_MAX_W && b.x1 - b.x0 < W / 8);
    }
    /* views: the scissors of the 3D draws */
    int nviews = 0;
    for (int i = 0; i < n; i++) {
        if (f->draws[i].kind != 0 || !has[i] || screen[i]) continue;
        Box b = scissor_box(&f->draws[i]);
        if (!(b.x1 > b.x0 && b.y1 > b.y0)) continue;
        int seen = 0;
        for (int k = 0; k < nviews; k++) if (same_box(&views[k], &b)) { seen = 1; break; }
        if (!seen) views[nviews++] = b;
    }
    if (!nviews) goto done;
    /* columns */
    int ncuts = 0;
    cuts[ncuts++] = 0; cuts[ncuts++] = W;
    for (int k = 0; k < nviews; k++) {
        cuts[ncuts++] = fmaxf(0, fminf(W, views[k].x0));
        cuts[ncuts++] = fmaxf(0, fminf(W, views[k].x1));
    }
    qsort(cuts, (size_t)ncuts, sizeof *cuts, cmp_float);
    int nu = 0;
    for (int k = 0; k < ncuts; k++) if (nu == 0 || cuts[k] != cuts[nu - 1]) cuts[nu++] = cuts[k];
    int ncols = 0;
    float coveredWidth = 0;
    for (int k = 0; k + 1 < nu; k++) {
        float a = cuts[k], b = cuts[k + 1], mid = (a + b) / 2;
        cols[ncols].fb0 = a; cols[ncols].fb1 = b;
        covered[ncols] = 0;
        for (int v = 0; v < nviews; v++) if (mid > views[v].x0 && mid < views[v].x1) { covered[ncols] = 1; break; }
        if (covered[ncols]) coveredWidth += b - a;
        ncols++;
    }
    if (!(coveredWidth > 0)) goto done;
    Map m = { W, tw, tw / W * squeeze, cols, ncols };
    float extra = tw - W * m.s, t = 0;
    for (int k = 0; k < ncols; k++) {
        float w = cols[k].fb1 - cols[k].fb0;
        cols[k].t0 = t;
        t += w * m.s + (covered[k] ? extra * w / coveredWidth : 0);
        cols[k].t1 = t;
    }
    for (int k = 0; k < nviews; k++) {
        vt[k].fb0 = views[k].x0; vt[k].fb1 = views[k].x1;
        vt[k].t0 = target_x(&m, fmaxf(0, fminf(W, views[k].x0)));
        vt[k].t1 = target_x(&m, fmaxf(0, fminf(W, views[k].x1)));
        float widen = (vt[k].t1 - vt[k].t0) / fmaxf((vt[k].fb1 - vt[k].fb0) * m.s, 1e-3f);
        if (widen > L->maxViewWidening) L->maxViewWidening = widen;
    }
    /* 3D draws: their view's centre shift and widened scissor */
    for (int i = 0; i < n; i++) {
        if (f->draws[i].kind != 0 || screen[i]) continue;
        Box sb = scissor_box(&f->draws[i]);
        for (int k = 0; k < nviews; k++) if (same_box(&views[k], &sb)) {
            L->p[i].offset = centre_shift(&m, &vt[k]) * 2 / tw;
            L->p[i].hasScissor = 1; L->p[i].sx0 = vt[k].t0; L->p[i].sx1 = vt[k].t1;
            break;
        }
    }
    /* HUD */
    int nhud = 0;
    for (int i = 0; i < n; i++) {
        if (!screen[i] || !has[i]) continue;
        const Box *b = &boxes[i];
        float bx = cx_of(b), by = cy_of(b);
        int inView = 0;
        for (int k = 0; k < nviews; k++) if (contains(&views[k], bx, by)) { inView = 1; break; }
        const Range *col = NULL;
        for (int k = 0; k < ncols; k++) if (bx >= cols[k].fb0 && bx <= cols[k].fb1) { col = &cols[k]; break; }
        int across = b->x0 <= 0.5f && b->x1 >= W - 0.5f;
        if (f->draws[i].kind == 2 && col && (across || (!inView && b->x0 <= col->fb0 + 2 && b->x1 >= col->fb1 - 2))) {
            float t0 = across ? 0 : target_x(&m, b->x0), t1 = across ? tw : target_x(&m, b->x1);
            float r = (t1 - t0) / fmaxf(b->x1 - b->x0, 1e-3f);
            L->p[i].hasScale = 1;
            L->p[i].scale = W * r / tw;
            L->p[i].offset = 2 * (t0 + (W / 2 - b->x0) * r) / tw - 1;
            continue;
        }
        hud[nhud++] = i;
    }
    /* a draw nearly as wide as the framebuffer (a full-screen overlay) is an element of its own */
#define WIDE(a) (boxes[hud[a]].x1 - boxes[hud[a]].x0 > W * 0.9f)
    for (int a = 0; a < nhud; a++) parent[a] = a;
    for (int a = 0; a < nhud; a++)
        for (int b = a + 1; b < nhud; b++)
            if (!WIDE(a) && !WIDE(b) && touches(&boxes[hud[a]], &boxes[hud[b]], 2)) {
                int ra = find_root(parent, a), rb = find_root(parent, b);
                if (ra != rb) parent[rb] = ra;
            }
    for (int a = 0; a < nhud; a++) {
        int r = find_root(parent, a);
        const Box *b = &boxes[hud[a]];
        if (!elemSet[r]) { elem[r] = *b; elemSet[r] = 1; }
        else {
            elem[r].x0 = fminf(elem[r].x0, b->x0); elem[r].y0 = fminf(elem[r].y0, b->y0);
            elem[r].x1 = fmaxf(elem[r].x1, b->x1); elem[r].y1 = fmaxf(elem[r].y1, b->y1);
        }
    }
#undef WIDE
    for (int a = 0; a < nhud; a++) {
        const Box *e = &elem[find_root(parent, a)];
        int i = hud[a];
        float ex = cx_of(e), ey = cy_of(e);
        Range c = { 0, W, 0, tw };
        int found = 0;
        for (int k = 0; k < nviews; k++) if (contains(&views[k], ex, ey)) { c = vt[k]; found = 1; break; }
        if (!found) for (int k = 0; k < ncols; k++) if (ex >= cols[k].fb0 && ex <= cols[k].fb1) { c = cols[k]; break; }
        L->p[i].offset = anchored_shift(&m, &c, e) * 2 / tw;
        Box sb = scissor_box(&f->draws[i]);
        for (int k = 0; k < nviews; k++) if (same_box(&views[k], &sb)) {
            L->p[i].hasScissor = 1; L->p[i].sx0 = vt[k].t0; L->p[i].sx1 = vt[k].t1;
            break;
        }
    }
    ok = 1;
done:
    free(boxes); free(has); free(screen); free(views); free(vt); free(cuts); free(cols); free(covered);
    free(hud); free(parent); free(elem); free(elemSet);
    if (!ok) L->maxViewWidening = 1;
    return ok;
}

void hle_wide_layout_free(HleWideLayout *L)
{
    free(L->p);
    memset(L, 0, sizeof *L);
}

/* ---- the front end's 4:3 background on a wider target (RHLEWidescreen.swift, RHLEWidescreenBackdrop) ----
 * A front-end screen draws its background art as one run of texture rectangles that tile the framebuffer (strips of one render
 * state side by side, none overlapping), over a layer of its own on the menus (four quadrants of one render state that cover the
 * framebuffer and write no depth: the blue glow). hle_backdrop.c draws the background alone into a 4:3 picture and extends it
 * across the target's sides. */
#define BACKDROP_EDGE 0.5f      /* framebuffer px of slack at the frame's edges and between neighbours */
#define BACKDROP_COVER 0.995f   /* the share of the framebuffer a run's areas must add up to */

static int same_state(const HleDraw *a, const HleDraw *b)
{
    return a->omH == b->omH && a->omL == b->omL && a->combW0 == b->combW0 && a->combW1 == b->combW1;
}
static int box_overlap(const Box *a, const Box *b)
{
    return fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0) > BACKDROP_EDGE && fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0) > BACKDROP_EDGE;
}

enum { FIT_RECT = 0, FIT_LAYER = 1 };
typedef struct {
    const HleFrame *f;
    const Box *boxes;
    const unsigned char *has;
    Box *run;               /* scratch: ndraws boxes */
    float W, H;
    int before;             /* FIT_LAYER: draws before this index */
} BackdropScan;

static int backdrop_fits(const BackdropScan *s, int k, int fit)
{
    if (!s->has[k]) return 0;
    if (fit == FIT_RECT) {
        const Box *b = &s->boxes[k];
        return s->f->draws[k].kind == 1 && b->x0 >= -BACKDROP_EDGE && b->y0 >= -BACKDROP_EDGE &&
               b->x1 <= s->W + BACKDROP_EDGE && b->y1 <= s->H + BACKDROP_EDGE;
    }
    return k < s->before && (s->f->draws[k].omL & 0x20) == 0;   /* Z_UPD off */
}

/* The end of the run of draws from i (i's render state, each fitting, their boxes clipped to the frame not overlapping) once their
 * areas add up to the framebuffer; -1: the run ends first. */
static int tiling_run(const BackdropScan *s, int i, int fit)
{
    int n = 0, j = i;
    float area = 0;
    while (area < s->W * s->H * BACKDROP_COVER && j < s->f->ndraws && backdrop_fits(s, j, fit) &&
           same_state(&s->f->draws[j], &s->f->draws[i])) {
        const Box *o = &s->boxes[j];
        Box b = { fmaxf(o->x0, 0), fmaxf(o->y0, 0), fminf(o->x1, s->W), fminf(o->y1, s->H) };
        if (!(b.x1 > b.x0 && b.y1 > b.y0)) break;
        int clash = 0;
        for (int k = 0; k < n && !clash; k++) clash = box_overlap(&s->run[k], &b);
        if (clash) break;
        s->run[n++] = b;
        area += (b.x1 - b.x0) * (b.y1 - b.y0);
        j++;
    }
    return area >= s->W * s->H * BACKDROP_COVER ? j : -1;
}

int hle_wide_backdrop_draws(const HleFrame *f, const uint8_t *verts, unsigned char *keep)
{
    if (f->fbW <= 0 || f->fbH <= 0 || f->ndraws <= 0) return 0;
    int n = f->ndraws, found = 0;
    float W = (float)f->fbW, H = (float)f->fbH;
    Box *boxes = calloc((size_t)n, sizeof *boxes), *run = calloc((size_t)n, sizeof *run);
    unsigned char *has = calloc((size_t)n, 1);
    if (!boxes || !run || !has) goto done;
    for (int i = 0; i < n; i++) {
        const HleDraw *d = &f->draws[i];
        if (d->n == 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        Box b = { INFINITY, INFINITY, -INFINITY, -INFINITY };
        int ok = 1;
        for (uint32_t v = d->first; v < d->first + d->n && ok; v++) {
            float p[4];
            memcpy(p, verts + (size_t)v * HLE_VERTEX_STRIDE, sizeof p);
            if (!(p[3] > 0)) { ok = 0; break; }
            float x = (p[0] / p[3] + 1) * W / 2, y = (1 - p[1] / p[3]) * H / 2;
            b.x0 = fminf(b.x0, x); b.x1 = fmaxf(b.x1, x); b.y0 = fminf(b.y0, y); b.y1 = fmaxf(b.y1, y);
        }
        if (ok) { boxes[i] = b; has[i] = 1; }
    }
    BackdropScan s = { f, boxes, has, run, W, H, 0 };
    for (int i = 0; i < n && !found; i++) {
        if (!backdrop_fits(&s, i, FIT_RECT)) continue;
        int end = tiling_run(&s, i, FIT_RECT);
        if (end < 0) continue;
        memset(keep, 0, (size_t)n);
        for (int k = i; k < end; k++) keep[k] = 1;
        s.before = i;
        for (int k = 0; k < i;) {   /* under it: the clears, the layers that tile the frame without writing depth */
            const Box *b = &boxes[k];
            if (f->draws[k].kind == 2 && has[k] && b->x0 <= BACKDROP_EDGE && b->y0 <= BACKDROP_EDGE && b->x1 >= W - BACKDROP_EDGE &&
                b->y1 >= H - BACKDROP_EDGE) { keep[k++] = 1; continue; }
            int e = backdrop_fits(&s, k, FIT_LAYER) ? tiling_run(&s, k, FIT_LAYER) : -1;
            if (e > k) { for (int m = k; m < e; m++) keep[m] = 1; k = e; } else k++;
        }
        found = 1;
    }
done:
    free(boxes); free(run); free(has);
    return found;
}

/* The title screen's art: the texture keys of its strips (RUSH_SPLASH_A / RUSH_SPLASH_B of resource 54;
 * tools/content/screens/screens_textures.json; RHLEWidescreenBackdrop.titleArtKeys). */
static const uint64_t title_art_keys[] = {
    0x0B3839AC25079DB5, 0x0C5F436DDD842477, 0x12401FFC43E94C68, 0x12FD734CF7E933A3,
    0x1535507EB4D79425, 0x15574535DFE7E4F6, 0x16C9C5A9399242CE, 0x210ACB1A49C305B7,
    0x22E45E1165D53B7D, 0x2A1B5C253A2AF5EA, 0x33BE679471657618, 0x35A9644756C6C914,
    0x53A49457F98E9ADF, 0x5BE24AEA31E15B38, 0x77BA3FF4D7A644D5, 0x7D7FFAB5F5C5E9E1,
    0x7D99D4A93E057157, 0x83305B308780E9FD, 0x8525BFFB9D2A365B, 0x89C5EACF33C1BF88,
    0x91135C43FB467555, 0x92AF9DDCDBDA3FD1, 0x9423208C89BB37EE, 0x9BA68541CECC0BA4,
    0xA993E5C4C4D931A5, 0xB3523708BA84BDA2, 0xBCBA62BC2CA9A4B3, 0xBDB3C1C75AF597A8,
    0xC3D463EAC952C088, 0xC5A0ECB2FB1D46B4, 0xCFF5ACA93132192C, 0xD952D508A40397E6,
    0xFA396C00382D16B8, 0xFAF26DEE30BADC91, 0xFBB7249F254C5B7B
};

int hle_wide_backdrop_is_title(const HleFrame *f, const unsigned char *keep)
{
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (!keep[i] || d->kind != 1) continue;
        for (int t = 0; t < d->ntiles && t < 8; t++) {
            if (d->tex[t] < 0 || d->tex[t] >= f->ntex) continue;
            for (size_t k = 0; k < sizeof title_art_keys / sizeof title_art_keys[0]; k++)
                if (f->tex[d->tex[t]].key == title_art_keys[k]) return 1;
        }
    }
    return 0;
}
