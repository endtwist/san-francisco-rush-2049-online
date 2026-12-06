/*
 * rdl_blend — draw-time interpolation between two interpreted game frames.
 *
 * The game builds its frame at 30 Hz; the view keeps the last two interpreted
 * frames A (older) and B (newer) and, at every display refresh (60/120 Hz),
 * draws B with each vertex re-transformed by a blend of the two frames'
 * matrices at t = the tick-accumulator fraction. Presentation only: this file
 * reads the two frame copies the interpreter produced (RdlBlendFrame is a
 * private copy) and has no access to the game's memory.
 *
 * Contract:
 *   t <= 0: every matched, unsnapped vertex is transformed with A's own MVP in
 *           the interpreter's arithmetic order, so it is bit-identical to frame
 *           A for the same model vertex;
 *   t >= 1: B's vertices verbatim, bit-identical to frame B (and to its
 *           rdl_pack_frame vertex section);
 *   between: modelview = lerp(T), slerp(R), lerp(S) of A's and B's; projection
 *           = blend(camera pmul, same decomposition) * lerp(pload).
 * Not blended (B exact): screen-space rects (vxf -1), orthographic states (2D /
 * HUD), forced MVPs (G_MV_MATRIX), unmatched states (pop-in, new objects),
 * snaps (translation or camera eye jump > move_snap, rotation > rot_snap_deg:
 * teleport / respawn / camera cut). Pop-out needs nothing: only B is drawn.
 *
 * ROM: none (C helper)
 */
#include "rdl.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

struct RdlBlendFrame {
    uint32_t  nverts, nxf;
    RdlVertex *verts;
    float    (*vmodel)[3];
    int32_t  *vxf;
    RdlXform *xf;
    int32_t  *match;      /* per B state: A state index, -1 none */
    uint8_t  *snap;       /* per B state: 1 = matched but snapped / not blendable */
    uint16_t  fb_w, fb_h;
    uint32_t  dl_start;
};

RdlBlendFrame *rdl_blend_keep(const RdlFrame *f)
{
    RdlBlendFrame *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->nverts = f->nverts; b->nxf = f->nxforms;
    b->fb_w = f->fb_w ? f->fb_w : 320; b->fb_h = f->fb_h ? f->fb_h : 240;
    b->dl_start = f->dl_start;
    size_t nv = b->nverts ? b->nverts : 1, nx = b->nxf ? b->nxf : 1;
    b->verts = malloc(nv * sizeof *b->verts);
    b->vmodel = malloc(nv * sizeof *b->vmodel);
    b->vxf = malloc(nv * sizeof *b->vxf);
    b->xf = malloc(nx * sizeof *b->xf);
    b->match = malloc(nx * sizeof *b->match);
    b->snap = calloc(nx, 1);
    if (!b->verts || !b->vmodel || !b->vxf || !b->xf || !b->match || !b->snap) { rdl_blend_free(b); return NULL; }
    if (b->nverts) {
        memcpy(b->verts, f->verts, (size_t)b->nverts * sizeof *b->verts);
        if (f->vmodel && f->vxf) {
            memcpy(b->vmodel, f->vmodel, (size_t)b->nverts * sizeof *b->vmodel);
            memcpy(b->vxf, f->vxf, (size_t)b->nverts * sizeof *b->vxf);
        } else {
            for (uint32_t i = 0; i < b->nverts; i++) b->vxf[i] = -1;
        }
    }
    if (b->nxf) memcpy(b->xf, f->xforms, (size_t)b->nxf * sizeof *b->xf);
    for (uint32_t i = 0; i < nx; i++) b->match[i] = -1;
    return b;
}

void rdl_blend_free(RdlBlendFrame *b)
{
    if (!b) return;
    free(b->verts); free(b->vmodel); free(b->vxf); free(b->xf); free(b->match); free(b->snap);
    free(b);
}

uint32_t rdl_blend_nverts(const RdlBlendFrame *b) { return b ? b->nverts : 0; }

/* ---- the blend copy as bytes (a frame built in one module instance, drawn in another: the web build's simulation worker) ----
 * header (5 u32: nverts, nxf, fb_w | fb_h << 16, dl_start, has_model), then verts, vmodel, vxf (when has_model), xf. The match and
 * snap arrays are not carried: the receiver matches the frame against its own previous one. Same build on both sides: the records
 * are copied as they are laid out. */
enum { BLEND_HEADER_WORDS = 5 };

size_t rdl_blend_pack(const RdlBlendFrame *b, uint8_t *out, size_t cap)
{
    if (!b) return 0;
    int has_model = 0;   /* a frame whose every vertex is screen space (vxf -1) carries no model positions */
    for (uint32_t i = 0; i < b->nverts && !has_model; i++) has_model = b->vxf[i] != -1;
    size_t need = BLEND_HEADER_WORDS * 4 + (size_t)b->nverts * sizeof *b->verts + (size_t)b->nxf * sizeof *b->xf;
    if (has_model) need += (size_t)b->nverts * (sizeof *b->vmodel + sizeof *b->vxf);
    if (!out || cap < need) return need;
    uint32_t h[BLEND_HEADER_WORDS] = { b->nverts, b->nxf, (uint32_t)b->fb_w | (uint32_t)b->fb_h << 16, b->dl_start, (uint32_t)has_model };
    uint8_t *o = out;
    memcpy(o, h, sizeof h); o += sizeof h;
    memcpy(o, b->verts, (size_t)b->nverts * sizeof *b->verts); o += (size_t)b->nverts * sizeof *b->verts;
    if (has_model) {
        memcpy(o, b->vmodel, (size_t)b->nverts * sizeof *b->vmodel); o += (size_t)b->nverts * sizeof *b->vmodel;
        memcpy(o, b->vxf, (size_t)b->nverts * sizeof *b->vxf); o += (size_t)b->nverts * sizeof *b->vxf;
    }
    memcpy(o, b->xf, (size_t)b->nxf * sizeof *b->xf);
    return need;
}

RdlBlendFrame *rdl_blend_unpack(const uint8_t *in, size_t len)
{
    uint32_t h[BLEND_HEADER_WORDS];
    if (!in || len < sizeof h) return NULL;
    memcpy(h, in, sizeof h);
    uint32_t nverts = h[0], nxf = h[1];
    int has_model = h[4] != 0;
    size_t need = sizeof h + (size_t)nverts * sizeof(RdlVertex) + (size_t)nxf * sizeof(RdlXform);
    if (has_model) need += (size_t)nverts * (sizeof(float[3]) + sizeof(int32_t));
    if (len < need) return NULL;
    RdlBlendFrame *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->nverts = nverts; b->nxf = nxf;
    b->fb_w = (uint16_t)(h[2] & 0xFFFF); b->fb_h = (uint16_t)(h[2] >> 16);
    b->dl_start = h[3];
    size_t nv = nverts ? nverts : 1, nx = nxf ? nxf : 1;
    b->verts = malloc(nv * sizeof *b->verts);
    b->vmodel = malloc(nv * sizeof *b->vmodel);
    b->vxf = malloc(nv * sizeof *b->vxf);
    b->xf = malloc(nx * sizeof *b->xf);
    b->match = malloc(nx * sizeof *b->match);
    b->snap = calloc(nx, 1);
    if (!b->verts || !b->vmodel || !b->vxf || !b->xf || !b->match || !b->snap) { rdl_blend_free(b); return NULL; }
    const uint8_t *p = in + sizeof h;
    memcpy(b->verts, p, (size_t)nverts * sizeof *b->verts); p += (size_t)nverts * sizeof *b->verts;
    if (has_model) {
        memcpy(b->vmodel, p, (size_t)nverts * sizeof *b->vmodel); p += (size_t)nverts * sizeof *b->vmodel;
        memcpy(b->vxf, p, (size_t)nverts * sizeof *b->vxf); p += (size_t)nverts * sizeof *b->vxf;
    } else {
        for (uint32_t i = 0; i < nverts; i++) b->vxf[i] = -1;
    }
    memcpy(b->xf, p, (size_t)nxf * sizeof *b->xf);
    for (uint32_t i = 0; i < nx; i++) b->match[i] = -1;
    return b;
}

int32_t rdl_blend_matched(const RdlBlendFrame *b, uint32_t i, int *snap)
{
    if (!b || i >= b->nxf) return -1;
    if (snap) *snap = b->snap[i];
    return b->match[i];
}

/* ---- rigid decomposition (row-vector matrices: v' = v * M) ---------------- */

typedef struct { float t[3], s[3], q[4], w; } Trs;

static void quat_from_rows(const float r[3][3], float q[4])
{
    /* r = rotation with rows = images of the basis vectors (row vectors). The
     * column-vector matrix is r^T; standard extraction on R = r^T. */
    float R00 = r[0][0], R11 = r[1][1], R22 = r[2][2];
    float R01 = r[1][0], R10 = r[0][1], R02 = r[2][0], R20 = r[0][2], R12 = r[2][1], R21 = r[1][2];
    float tr = R00 + R11 + R22;
    if (tr > 0) {
        float s = sqrtf(tr + 1.f) * 2.f;
        q[3] = 0.25f * s; q[0] = (R21 - R12) / s; q[1] = (R02 - R20) / s; q[2] = (R10 - R01) / s;
    } else if (R00 > R11 && R00 > R22) {
        float s = sqrtf(1.f + R00 - R11 - R22) * 2.f;
        q[3] = (R21 - R12) / s; q[0] = 0.25f * s; q[1] = (R01 + R10) / s; q[2] = (R02 + R20) / s;
    } else if (R11 > R22) {
        float s = sqrtf(1.f + R11 - R00 - R22) * 2.f;
        q[3] = (R02 - R20) / s; q[0] = (R01 + R10) / s; q[1] = 0.25f * s; q[2] = (R12 + R21) / s;
    } else {
        float s = sqrtf(1.f + R22 - R00 - R11) * 2.f;
        q[3] = (R10 - R01) / s; q[0] = (R02 + R20) / s; q[1] = (R12 + R21) / s; q[2] = 0.25f * s;
    }
    float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 0) for (int i = 0; i < 4; i++) q[i] /= n;
}

static void rows_from_quat(const float q[4], float r[3][3])
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float R[3][3] = {
        { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w) },
        { 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w) },
        { 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r[i][j] = R[j][i];   /* rows = R^T */
}

/* M (affine, row vectors) -> T, S, R. Returns 0 if not decomposable (singular
 * or the rows are far from orthogonal: shear / projective). */
static int decompose(const float m0[4][4], Trs *o)
{
    /* affine up to a homogeneous scale w = m[3][3] (the HUD coin's modelview
     * carries w = 10): decompose m / w, blend w linearly */
    if (fabsf(m0[0][3]) > 1e-6f || fabsf(m0[1][3]) > 1e-6f || fabsf(m0[2][3]) > 1e-6f || !(fabsf(m0[3][3]) > 1e-6f)) return 0;
    float m[4][4], iw = 1.f / m0[3][3];
    o->w = m0[3][3];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) m[i][j] = m0[3][3] == 1.f ? m0[i][j] : m0[i][j] * iw;
    float r[3][3];
    for (int i = 0; i < 3; i++) {
        float l = sqrtf(m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2]);
        if (!(l > 1e-12f)) return 0;
        o->s[i] = l;
        for (int j = 0; j < 3; j++) r[i][j] = m[i][j] / l;
    }
    float det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (det < 0) { o->s[0] = -o->s[0]; for (int j = 0; j < 3; j++) r[0][j] = -r[0][j]; det = -det; }
    if (det < 0.98f || det > 1.02f) return 0;          /* not orthogonal: no TRS */
    for (int i = 0; i < 3; i++) o->t[i] = m[3][i];
    quat_from_rows((const float(*)[3])r, o->q);
    return 1;
}

static void compose(const Trs *x, float m[4][4])
{
    float r[3][3];
    rows_from_quat(x->q, r);
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) m[i][j] = r[i][j] * x->s[i]; m[i][3] = 0.f; }
    for (int j = 0; j < 3; j++) m[3][j] = x->t[j];
    m[3][3] = 1.f;
    if (x->w != 1.f) for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) m[i][j] *= x->w;
}

static float quat_angle_deg(const float a[4], const float b[4])
{
    float d = fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
    if (d > 1.f) d = 1.f;
    return 2.f * acosf(d) * 57.29578f;
}

static void slerp(const float a[4], const float b0[4], float t, float o[4])
{
    float b[4] = { b0[0], b0[1], b0[2], b0[3] };
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) { d = -d; for (int i = 0; i < 4; i++) b[i] = -b[i]; }
    float wa, wb;
    if (d > 0.9995f) { wa = 1.f - t; wb = t; }
    else {
        float th = acosf(d), s = sinf(th);
        wa = sinf((1.f - t) * th) / s; wb = sinf(t * th) / s;
    }
    float n = 0;
    for (int i = 0; i < 4; i++) { o[i] = wa * a[i] + wb * b[i]; n += o[i] * o[i]; }
    n = sqrtf(n);
    if (n > 0) for (int i = 0; i < 4; i++) o[i] /= n;
}

static void blend_trs(const Trs *a, const Trs *b, float t, Trs *o)
{
    for (int i = 0; i < 3; i++) { o->t[i] = a->t[i] + (b->t[i] - a->t[i]) * t; o->s[i] = a->s[i] + (b->s[i] - a->s[i]) * t; }
    o->w = a->w + (b->w - a->w) * t;
    slerp(a->q, b->q, t, o->q);
}

static void mtx_mul4(float out[4][4], const float a[4][4], const float b[4][4])
{
    float r[4][4];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
    memcpy(out, r, sizeof r);
}

/* eye position of a camera matrix (row vectors: v_view = v_world * C) */
static int cam_eye(const float c[4][4], float eye[3])
{
    /* v * C3 + T = 0 -> v = -T * inv(C3) */
    float a = c[0][0], b = c[0][1], cc = c[0][2], d = c[1][0], e = c[1][1], f = c[1][2], g = c[2][0], h = c[2][1], i = c[2][2];
    float det = a * (e * i - f * h) - b * (d * i - f * g) + cc * (d * h - e * g);
    if (fabsf(det) < 1e-20f) return 0;
    float inv[3][3] = {
        { (e * i - f * h) / det, (cc * h - b * i) / det, (b * f - cc * e) / det },
        { (f * g - d * i) / det, (a * i - cc * g) / det, (cc * d - a * f) / det },
        { (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det } };
    for (int j = 0; j < 3; j++) eye[j] = -(c[3][0] * inv[0][j] + c[3][1] * inv[1][j] + c[3][2] * inv[2][j]);
    return 1;
}

static float dist3(const float a[3], const float b[3])
{
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

/* ---- matching -------------------------------------------------------------- */

typedef struct { uint32_t k0, k1, k2; int32_t v; } Slot;

static uint32_t hash3(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t h = a * 2654435761u ^ (b + 0x9E3779B9u) * 2246822519u ^ (c + 0x7F4A7C15u) * 3266489917u;
    return h ^ (h >> 15);
}

static void tab_put(Slot *t, uint32_t cap, uint32_t k0, uint32_t k1, uint32_t k2, int32_t v)
{
    for (uint32_t h = hash3(k0, k1, k2) & (cap - 1);; h = (h + 1) & (cap - 1)) {
        if (t[h].v < 0) { t[h].k0 = k0; t[h].k1 = k1; t[h].k2 = k2; t[h].v = v; return; }
        if (t[h].k0 == k0 && t[h].k1 == k1 && t[h].k2 == k2) return;   /* first wins */
    }
}

static int32_t tab_get(const Slot *t, uint32_t cap, uint32_t k0, uint32_t k1, uint32_t k2)
{
    for (uint32_t h = hash3(k0, k1, k2) & (cap - 1);; h = (h + 1) & (cap - 1)) {
        if (t[h].v < 0) return -1;
        if (t[h].k0 == k0 && t[h].k1 == k1 && t[h].k2 == k2) return t[h].v;
    }
}

/* matrix-pool slot: offset of the modelview source below the frame DL */
static uint32_t pool_slot(const RdlBlendFrame *f, const RdlXform *x)
{
    if (!x->mv_src || x->mv_src >= f->dl_start || f->dl_start - x->mv_src > 0x40000u) return 0;
    return f->dl_start - x->mv_src;
}

static void params_or_default(const RdlBlendParams *p, float *move, float *rot, float *close)
{
    *move = p && p->move_snap > 0 ? p->move_snap : 250.f;   /* 4x the fastest legit motion seen (64 units per game frame, T2 camera) */
    *rot = p && p->rot_snap_deg > 0 ? p->rot_snap_deg : 150.f;  /* slerp takes the short arc below 180; spinning wheels turn 75-110 deg per game frame */
    *close = p && p->slot_close > 0 ? p->slot_close : 20.f;
}

/* why A->B for this pair cannot be blended: 0 = blend, else RDL_SNAP_* */
static int pair_reason(const RdlXform *a, const RdlXform *b, float move, float rot)
{
    if (a->ortho || b->ortho || a->hud || b->hud) return RDL_SNAP_2D;
    if (a->forced_mvp || b->forced_mvp) return RDL_SNAP_FORCED;
    if (a->pmul_n != b->pmul_n) return RDL_SNAP_PROJ_SHAPE;
    Trs ta, tb;
    if (!decompose(a->mv, &ta) || !decompose(b->mv, &tb)) return RDL_SNAP_MV_NOT_TRS;
    if (dist3(ta.t, tb.t) > move) return RDL_SNAP_MOVE;
    if (quat_angle_deg(ta.q, tb.q) > rot) return RDL_SNAP_ROT;
    if (b->pmul_n) {
        Trs ca, cb;
        float ea[3], eb[3];
        if (!decompose(a->pmul, &ca) || !decompose(b->pmul, &cb) || !cam_eye(a->pmul, ea) || !cam_eye(b->pmul, eb)) return RDL_SNAP_CAM_NOT_TRS;
        if (dist3(ea, eb) > move || quat_angle_deg(ca.q, cb.q) > rot) return RDL_SNAP_CAM_CUT;
    } else {
        /* camera folded into the loaded projection: element-wise blend only
         * for small changes (relative Frobenius distance) */
        float d = 0, n = 0;
        for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
            float x = b->pload[i][j] - a->pload[i][j];
            d += x * x; n += b->pload[i][j] * b->pload[i][j];
        }
        if (d > 0.01f * n) return RDL_SNAP_PROJ_JUMP;
    }
    return 0;
}

int rdl_blend_snap_reason(const RdlBlendFrame *a, const RdlBlendFrame *b, uint32_t i, const RdlBlendParams *p)
{
    if (!a || !b || i >= b->nxf || b->match[i] < 0) return -1;
    float move, rot, close;
    params_or_default(p, &move, &rot, &close);
    return pair_reason(&a->xf[b->match[i]], &b->xf[i], move, rot);
}

void rdl_blend_match(const RdlBlendFrame *a, RdlBlendFrame *b, const RdlBlendParams *p, RdlBlendStats *st)
{
    if (st) memset(st, 0, sizeof *st);
    if (!b) return;
    for (uint32_t i = 0; i < b->nxf; i++) { b->match[i] = -1; b->snap[i] = 0; }
    if (st) { st->xforms = b->nxf; st->verts = b->nverts; }
    if (!a || !a->nxf) { if (st) st->unmatched = b->nxf; return; }
    float move, rot, close;
    params_or_default(p, &move, &rot, &close);
    uint32_t cap = 16;
    while (cap < 2 * a->nxf + 16) cap <<= 1;
    Slot *id = malloc(cap * sizeof *id), *sl = malloc(cap * sizeof *sl);
    if (!id || !sl) { free(id); free(sl); return; }
    for (uint32_t h = 0; h < cap; h++) { id[h].v = -1; sl[h].v = -1; }
    for (uint32_t i = 0; i < a->nxf; i++) {
        const RdlXform *x = &a->xf[i];
        tab_put(id, cap, x->key_obj, x->key_occ, x->key_sub, (int32_t)i);
        uint32_t s = pool_slot(a, x);
        if (s) tab_put(sl, cap, s, 0, 0, (int32_t)i);
    }
    for (uint32_t i = 0; i < b->nxf; i++) {
        const RdlXform *x = &b->xf[i];
        int32_t m = tab_get(id, cap, x->key_obj, x->key_occ, x->key_sub);
        int how = 1;
        if (m < 0) {
            uint32_t s = pool_slot(b, x);
            if (s) {
                m = tab_get(sl, cap, s, 0, 0);
                how = 2;
                if (m >= 0) {   /* slot fallback only when the two modelviews are close */
                    Trs ta, tb;
                    if (!decompose(a->xf[m].mv, &ta) || !decompose(x->mv, &tb) || dist3(ta.t, tb.t) > close) m = -1;
                }
            }
        }
        int why = m >= 0 ? pair_reason(&a->xf[m], x, move, rot) : -1;
        if (why == RDL_SNAP_MOVE || why == RDL_SNAP_ROT || (m < 0 && x->key_obj)) {
            /* instances of one model may be emitted in another order (or one
             * appears / disappears): the nearest blendable instance of the same
             * object and ordinal within the snap distance, if any */
            int32_t best = -1; float bd = move;
            Trs tb;
            if (decompose(x->mv, &tb))
                for (uint32_t k = 0; k < a->nxf; k++) {
                    const RdlXform *y = &a->xf[k];
                    if (y->key_obj != x->key_obj || y->key_sub != x->key_sub || !x->key_obj) continue;
                    Trs ty;
                    if (!decompose(y->mv, &ty)) continue;
                    float d = dist3(ty.t, tb.t);
                    if (d <= bd && pair_reason(y, x, move, rot) == 0) { bd = d; best = (int32_t)k; }
                }
            if (best >= 0) { m = best; why = 0; how = 3; }
        }
        if (m < 0) { if (st) st->unmatched++; continue; }
        b->match[i] = m;
        if (st) { if (how == 1) st->by_identity++; else if (how == 2) st->by_slot++; else st->by_nearest++; }
        if (!why) continue;
        b->snap[i] = 1;
        if (st) { if (why == RDL_SNAP_2D) st->screen2d++; else if (why == RDL_SNAP_FORCED) st->forced++; else st->snapped++; }
    }
    free(id); free(sl);
}

/* ---- per-vertex blend -------------------------------------------------------- */

static void fb_pos_of(const RdlBlendFrame *f, const RdlXform *x, const float clip[4], float out[4])
{
    /* same arithmetic as rdl_interp.c fb_pos() with the frame's viewport / fb size */
    float W = f->fb_w, H = f->fb_h;
    float vsx = x->vp_scale[0] / 4.f, vsy = x->vp_scale[1] / 4.f;
    float vtx = x->vp_trans[0] / 4.f, vty = x->vp_trans[1] / 4.f;
    float cx = clip[0], cy = clip[1], cz = clip[2], w = clip[3];
    out[0] = (2.f * vsx / W) * cx + (2.f * vtx / W - 1.f) * w;
    out[1] = (2.f * vsy / H) * cy + (1.f - 2.f * vty / H) * w;
    out[2] = 0.5f * (cz + w);
    out[3] = w;
}

static void put_vertex(uint8_t *p, const float pos[4], const float st[2], const float world[3], const uint8_t rgba[4])
{
    /* rdl_pack.c vertex record: f32 pos[4], f32 st[2], f32 world[3], u8 rgba[4] (LE) */
    float v[9] = { pos[0], pos[1], pos[2], pos[3], st[0], st[1], world[0], world[1], world[2] };
    for (int k = 0; k < 9; k++) {
        uint32_t u; memcpy(&u, &v[k], 4);
        p[4 * k] = (uint8_t)u; p[4 * k + 1] = (uint8_t)(u >> 8); p[4 * k + 2] = (uint8_t)(u >> 16); p[4 * k + 3] = (uint8_t)(u >> 24);
    }
    memcpy(p + 36, rgba, 4);
}

void rdl_blend_verts(const RdlBlendFrame *a, const RdlBlendFrame *b, float t, uint8_t *out, RdlBlendStats *st)
{
    if (!b) return;
    if (st) { st->verts = b->nverts; st->verts_blended = st->verts_rect = st->verts_unmatched = st->verts_snapped = 0; }
    /* t in [0, 1) between A and B; t = 1 is B as built; t in (1, RDL_BLEND_T_MAX] carries the transforms on past B, away from A (the newest
     * frame drawn ahead of its time until the next one comes: the view's extrapolation, hle.c) */
    int exact_b = !a || t == 1.f || !(t <= RDL_BLEND_T_MAX) || t != t;
    /* per B state: blended MV / MVP for this t (0 = draw B exact) */
    float (*mv)[4][4] = NULL, (*mvp)[4][4] = NULL;
    uint8_t *use = NULL;
    if (!exact_b && b->nxf) {
        mv = malloc(b->nxf * sizeof *mv);
        mvp = malloc(b->nxf * sizeof *mvp);
        use = calloc(b->nxf, 1);
        if (!mv || !mvp || !use) { exact_b = 1; }
    }
    if (!exact_b) {
        float tt = t < 0.f ? 0.f : t;
        for (uint32_t i = 0; i < b->nxf; i++) {
            int32_t m = b->match[i];
            if (m < 0 || (uint32_t)m >= a->nxf || b->snap[i]) continue;
            const RdlXform *xa = &a->xf[m], *xb = &b->xf[i];
            if (tt == 0.f) {                 /* frame A exactly */
                memcpy(mv[i], xa->mv, sizeof mv[i]);
                memcpy(mvp[i], xa->mvp, sizeof mvp[i]);
                use[i] = 1;
                continue;
            }
            Trs ta, tb, tm;
            if (!decompose(xa->mv, &ta) || !decompose(xb->mv, &tb)) continue;
            blend_trs(&ta, &tb, tt, &tm);
            compose(&tm, mv[i]);
            float pl[4][4], proj[4][4];
            for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) pl[r][c] = xa->pload[r][c] + (xb->pload[r][c] - xa->pload[r][c]) * tt;
            if (xb->pmul_n) {
                Trs ca, cb, cm;
                float pm[4][4];
                if (!decompose(xa->pmul, &ca) || !decompose(xb->pmul, &cb)) continue;
                blend_trs(&ca, &cb, tt, &cm);
                compose(&cm, pm);
                mtx_mul4(proj, pm, pl);
            } else {
                memcpy(proj, pl, sizeof proj);
            }
            mtx_mul4(mvp[i], mv[i], proj);
            use[i] = 1;
        }
    }
    for (uint32_t v = 0; v < b->nverts; v++) {
        const RdlVertex *s = &b->verts[v];
        int32_t x = b->vxf[v];
        if (exact_b || x < 0 || (uint32_t)x >= b->nxf || !use[x]) {
            put_vertex(out + 40u * v, s->pos, s->st, s->world, s->rgba);
            if (st && !exact_b) {
                if (x < 0 || (uint32_t)x >= b->nxf) st->verts_rect++;
                else if (b->match[x] < 0) st->verts_unmatched++;
                else st->verts_snapped++;
            }
            continue;
        }
        const float *in3 = b->vmodel[v];
        float in[4] = { in3[0], in3[1], in3[2], 1.f }, clip[4], world[3], pos[4];
        /* interpreter order (rdl_interp.c load_vertices): clip = in * mvp, world = in * mv */
        for (int j = 0; j < 4; j++) {
            clip[j] = in[0] * mvp[x][0][j] + in[1] * mvp[x][1][j] + in[2] * mvp[x][2][j] + mvp[x][3][j];
            if (j < 3) world[j] = in[0] * mv[x][0][j] + in[1] * mv[x][1][j] + in[2] * mv[x][2][j] + mv[x][3][j];
        }
        /* t = 0: A's viewport and framebuffer (frame A exactly); else B's */
        if (t <= 0.f) fb_pos_of(a, &a->xf[b->match[x]], clip, pos);
        else          fb_pos_of(b, &b->xf[x], clip, pos);
        put_vertex(out + 40u * v, pos, s->st, world, s->rgba);
        if (st) st->verts_blended++;
    }
    free(mv); free(mvp); free(use);
}

/* ---- endpoint proof (see rdl.h) ------------------------------------------- */

void rdl_blend_selfcheck(const RdlBlendFrame *a, const RdlBlendFrame *b, const uint8_t *packed_b_verts, RdlBlendCheck *o)
{
    memset(o, 0, sizeof *o);
    if (!a || !b) return;
    size_t nb = (size_t)b->nverts * 40u;
    uint8_t *v1 = malloc(nb ? nb : 1), *v0 = malloc(nb ? nb : 1), *vm = malloc(nb ? nb : 1), *ref = NULL;
    if (!v1 || !v0 || !vm) { free(v1); free(v0); free(vm); return; }
    rdl_blend_verts(a, b, 1.f, v1, NULL);
    rdl_blend_verts(a, b, 0.f, v0, NULL);
    rdl_blend_verts(a, b, 0.5f, vm, NULL);
    if (!packed_b_verts) {
        ref = malloc(nb ? nb : 1);
        for (uint32_t v = 0; ref && v < b->nverts; v++)
            put_vertex(ref + 40u * v, b->verts[v].pos, b->verts[v].st, b->verts[v].world, b->verts[v].rgba);
        packed_b_verts = ref;
    }
    o->t1_bytes = (uint32_t)nb;
    for (size_t i = 0; packed_b_verts && i < nb; i++) o->t1_diff += v1[i] != packed_b_verts[i];
    /* vertex runs per state: first index + count (vertices of one state are
     * not necessarily contiguous: collect in order) */
    uint32_t *ra = calloc(a->nxf ? a->nxf : 1, sizeof *ra), *na = calloc(a->nxf ? a->nxf : 1, sizeof *na);
    uint32_t *la = malloc((a->nverts ? a->nverts : 1) * sizeof *la);
    if (ra && na && la) {
        /* counting sort of A's vertices by state */
        for (uint32_t v = 0; v < a->nverts; v++) if (a->vxf[v] >= 0 && (uint32_t)a->vxf[v] < a->nxf) na[a->vxf[v]]++;
        uint32_t acc = 0;
        for (uint32_t x = 0; x < a->nxf; x++) { ra[x] = acc; acc += na[x]; na[x] = 0; }
        for (uint32_t v = 0; v < a->nverts; v++) { int32_t x = a->vxf[v]; if (x >= 0 && (uint32_t)x < a->nxf) la[ra[x] + na[x]++] = v; }
        uint32_t *nbx = calloc(b->nxf ? b->nxf : 1, sizeof *nbx);
        for (uint32_t v = 0; nbx && v < b->nverts; v++) if (b->vxf[v] >= 0 && (uint32_t)b->vxf[v] < b->nxf) nbx[b->vxf[v]]++;
        for (uint32_t x = 0; nbx && x < b->nxf; x++) {
            int32_t m = b->match[x];
            if (m < 0 || (uint32_t)m >= a->nxf || b->snap[x] || nbx[x] == 0 || nbx[x] != na[m]) continue;
            /* same model vertices in the same order? */
            uint32_t k = 0, same = 1;
            for (uint32_t v = 0; v < b->nverts && same; v++) {
                if (b->vxf[v] != (int32_t)x) continue;
                const float *pb = b->vmodel[v], *pa = a->vmodel[la[ra[m] + k++]];
                same = pb[0] == pa[0] && pb[1] == pa[1] && pb[2] == pa[2];
            }
            if (!same) continue;
            o->t0_pairs++;
            k = 0;
            for (uint32_t v = 0; v < b->nverts; v++) {
                if (b->vxf[v] != (int32_t)x) continue;
                const RdlVertex *va = &a->verts[la[ra[m] + k++]];
                float p[4];
                memcpy(p, v0 + 40u * v, 16);
                o->t0_verts++;
                if (memcmp(p, va->pos, 16) != 0) o->t0_diff++;
            }
        }
        free(nbx);
    }
    for (uint32_t v = 0; v < b->nverts; v++) {
        float p[9];
        memcpy(p, vm + 40u * v, 36);
        o->mid_verts++;
        for (int k = 0; k < 9; k++) if (!isfinite(p[k])) { o->mid_nonfinite++; break; }
    }
    free(ra); free(na); free(la); free(v1); free(v0); free(vm); free(ref);
}
