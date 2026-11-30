/*
 * coll_native -- the car-versus-track queries of the physics code on typed arguments: the collision grid, the polygon lists, the polygon test, the
 * tube and path refinements of the road. Each takes native values (a cell, a face, floats, arrays of the caller) and returns native results; the
 * callees (coll_quad_find, trk_polylist_decode, trk_vidx_decode, trk_poly_test, trk_road_tube, fPathInterp) are called directly.
 *
 * The road's collision data is the loaded road block (big-endian bytes): g_grid_base, g_polylists, g_vidx and the segment table g_segs.table_addr
 * are places in it (road_tables_init). This file decodes them into the typed views the callees take (QNode grid, RoadSegV segments, the polygon
 * list and vertex index streams). The faces (CollPoly) and the vertex table (CollVert) are typed records.
 *
 * A grid cell is named by the place of its node in the grid bytes (the pointer the car keeps for each wheel); coll_cell_find turns it into the node
 * of the decoded grid and back.
 *
 * ROM: none (C helper)
 */
#include <stdlib.h>
#include <string.h>
#include "native/track_b5.h"
#include "physics/contact_native.h"
#include "native/view_pass.h"   /* view_alloc_enter: the polygon test's scratch */

const QNode *coll_quad_find(const QNode *grid, s32 grid_count, const QNode *n, s16 x, s16 y, s16 *out);
void trk_polylist_decode(const u8 *input, s32 count, u16 *front, u32 marker);
s32 trk_vidx_decode(const u8 *input, s32 n, s16 *out);
s16 trk_poly_test(const CollPoly *poly, const VertV *verts, s32 vert_count, const u8 *vidx, const f32 wp[3], const f32 *q, f32 pt[3],
                  f32 *bound, s16 *outIdx, f32 mat[9], f32 zmin);
void trk_road_tube(const RoadSegV *segs, s32 count, u16 idx, const f32 position[3], f32 outPosition[3], f32 outMatrix[9], f32 threshold);
void fPathInterp(const RoadSegV *segs, s32 count, s32 flag, u16 idx, const f32 pos[3], f32 outPos[3], f32 outMat[9]);

#define LIST_SLACK 16            /* the decode of an inconsistent run writes this far outside its list */
#define LIST_MAX 255             /* a polygon list has at most 255 entries (its count is a byte) */
#define INDEX_STREAM_PAD 16      /* bytes of the vertex index stream read past the polygon's own */
#define DECODED_MAX (15 + 32)    /* the decoded vertex indices of one polygon (15) and the run the decode may write after them */
#define GRID_NODE_BYTES 20       /* a grid node in the road block */
#define SEGMENT_BYTES 132        /* a road segment in the road block (33 words) */
#define POLY_BYTES 24            /* a collision polygon in the road block */

static s32 be_s16(const u8 *p)
{
    return (s16)((p[0] << 8) | p[1]);
}

static f32 be_f32(const u8 *p)
{
    u32 w = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
    f32 v;

    memcpy(&v, &w, sizeof v);
    return v;
}

/* The number of grid nodes of the loaded road: the grid is followed by the polygon table (road_tables_init); QGRID_MAX when the places say
 * nothing sensible. */
s32 coll_grid_count(void)
{
    const u8 *base = g_grid_base;
    const u8 *end = (const u8 *)g_polys;

    if (base == NULL || end == NULL || end <= base || (end - base) / GRID_NODE_BYTES > QGRID_MAX)
        return QGRID_MAX;
    return (s32)((end - base) / GRID_NODE_BYTES);
}

/* A node index of the original is a sibling link (an s16: down to -32768) or a child index (a u16: up to 65535); the original forms
 * grid + index * 20 with no bound. The decoded grid holds a slot for every such index: the road's nodes are decoded once, a node past them is
 * decoded at each access from the original's bytes its address names (coll_grid_node). */
#define GRID_BELOW 32768
#define GRID_SLOTS (GRID_BELOW + 65536)

static void node_decode(const u8 *p, QNode *node)
{
    s32 j;

    node->next = (s16)be_s16(p);
    node->mask = p[3];
    node->x0 = (s16)be_s16(p + 4);
    node->x1 = (s16)be_s16(p + 6);
    node->y0 = (s16)be_s16(p + 8);
    node->y1 = (s16)be_s16(p + 10);
    for (j = 0; j < 4; j++)
        node->child[j] = (u16)be_s16(p + 12 + 2 * j);
}

/* `n` grid nodes decoded from the grid bytes at `grid`; the result is node 0 of the slots of every node index */
static QNode *grid_decode(const u8 *grid, s32 n)
{
    QNode *g = (QNode *)calloc(GRID_SLOTS, sizeof *g) + GRID_BELOW;
    s32 k;

    for (k = 0; k < n && k < GRID_SLOTS - GRID_BELOW; k++)
        node_decode(grid + GRID_NODE_BYTES * k, &g[k]);
    return g;
}

/* `n` road segments decoded from the segment bytes at `table` */
static RoadSegV *segments_decode(const u8 *table, s32 n)
{
    RoadSegV *g = (RoadSegV *)calloc((size_t)(n > 0 ? n : 1), sizeof *g);
    s32 k, j;

    for (k = 0; k < n; k++) {
        f32 *w = (f32 *)&g[k];

        for (j = 0; j < SEGMENT_BYTES / 4; j++)
            w[j] = be_f32(table + SEGMENT_BYTES * k + 4 * j);
    }
    return g;
}

void coll_poly_decode(const u8 *bytes, CollPoly *out)
{
    s32 j;

    out->type = (u16)be_s16(bytes);
    out->cnt = (u16)be_s16(bytes + 2);
    for (j = 0; j < 9; j++)
        out->body[j] = (s16)be_s16(bytes + 4 + 2 * j);
    out->off = (s16)be_s16(bytes + 22);
}

/* The road's collision grid and segment table are read-only while a road is loaded: each is decoded into its typed view once per road and kept
 * (road_tables_init starts a new road: coll_road_loaded). A query reads the kept view; a different table gathers it again. */
static u32 road_serial = 1;
static struct { u32 serial; const u8 *base; s32 count; QNode *nodes; } grid_view;
static struct { u32 serial; const u8 *table; s32 count; RoadSegV *segs; } segment_view;

void coll_road_loaded(void)
{
    road_serial++;
}

const QNode *coll_grid_nodes(const u8 *base, s32 count)
{
    if (grid_view.nodes == NULL || grid_view.serial != road_serial || grid_view.base != base || grid_view.count != count) {
        if (grid_view.nodes != NULL)
            free(grid_view.nodes - GRID_BELOW);
        grid_view.nodes = grid_decode(base, count);
        grid_view.serial = road_serial;
        grid_view.base = base;
        grid_view.count = count;
    }
    return grid_view.nodes;
}

const QNode *coll_grid_node(const QNode *grid, s32 count, s32 k)
{
    u8 bytes[GRID_NODE_BYTES];

    if (k >= 0 && k < count)
        return &grid[k];
    if (grid != grid_view.nodes || k < -GRID_BELOW || k >= GRID_SLOTS - GRID_BELOW)
        pp_fault("coll_grid_node: a node index of no kept grid", (u32)k);
    original_bytes(grid_view.base, (u32)(k * GRID_NODE_BYTES), bytes, sizeof bytes, __LINE__);
    node_decode(bytes, &grid_view.nodes[k]);
    return &grid[k];
}

const RoadSegV *coll_road_segments(const u8 *table, s32 count)
{
    if (segment_view.segs == NULL || segment_view.serial != road_serial || segment_view.table != table || segment_view.count != count) {
        free(segment_view.segs);
        segment_view.segs = segments_decode(table, count);
        segment_view.serial = road_serial;
        segment_view.table = table;
        segment_view.count = count;
    }
    return segment_view.segs;
}

/* the segments of the loaded road (the first halfword of the road header is their count) */
const RoadSegV *coll_loaded_segments(s32 *count)
{
    const u8 *header = (const u8 *)chase_cam_target;

    *count = header != NULL ? (s32)(u16)be_s16(header) : 0;
    return coll_road_segments(g_segs.table_addr, *count);
}

/* the grid node at (x, y) starting from `cell` (NULL: the root), and the slot of the node's quadrant; NULL when nothing holds the point. The cell is the
 * node's place in the grid bytes. */
const u8 *coll_cell_find(const u8 *cell, s16 x, s16 y, s16 *slot)
{
    const u8 *base = g_grid_base != NULL ? g_grid_base : cell;   /* the root is read when the call starts at the root or follows a sibling link */
    s32 count = coll_grid_count();
    const QNode *grid = coll_grid_nodes(base, count);
    s16 quadrant = *slot;
    const QNode *start = cell != NULL ? coll_grid_node(grid, count, (s32)((cell - base) / GRID_NODE_BYTES)) : NULL;
    const QNode *found = coll_quad_find(grid, count, start, x, y, &quadrant);
    const u8 *result = found ? base + GRID_NODE_BYTES * (found - grid) : NULL;

    if (found)
        *slot = quadrant;
    return result;
}

/* the face indices of the polygon list at `src` (its `n` run-length words), written to out[0 .. n) */
void coll_list_decode(const u8 *src, s32 n, u16 *out, u32 marker)
{
    u16 buffer[LIST_MAX + 2 * LIST_SLACK];
    u8 stream[2 * LIST_MAX + 16];
    s32 k;

    if (n <= 0 || n > LIST_MAX)
        return;
    memset(buffer, 0, sizeof buffer);
    memcpy(stream, src, (size_t)n * 2u + 16u);
    trk_polylist_decode(stream, n, buffer + LIST_SLACK, marker);
    for (k = 0; k < n; k++)
        out[k] = buffer[LIST_SLACK + k];
}

/* the vertex indices of a face: index[0 .. cnt) from its stream in the road's index data; returns the vertex count of the stream */
s32 coll_vertex_indices(const CollPoly *face, u16 *index)
{
    u8 stream[15 * 3 + INDEX_STREAM_PAD];
    s16 decoded[DECODED_MAX];
    u32 names = (u32)(face->cnt & 15);
    s32 count;
    u32 k;

    memcpy(stream, g_vidx + (u16)face->off, names * 3u + INDEX_STREAM_PAD);
    memset(decoded, 0, sizeof decoded);
    count = trk_vidx_decode(stream, (s32)names, decoded);
    for (k = 0; k < names; k++)
        index[k] = (u16)decoded[k];
    return count;
}

/* NEW (the online version): the vertex array of a polygon test, kept all zero between tests. The array is indexed by the table's vertex
 * numbers (tens of thousands), and a test fills in only the few its face names: a zeroed allocation per test (the C port's) cleared the
 * whole array every time, about a tenth of a race field's time. A test sees what that allocation gave it: zeros and its face's vertices.
 * The array is a cache of the host's, whoever grows it (a camera's probe in a view pass may): in an online match it lies in the view zone
 * and its statics are a view region (coll_poly_scratch_region), out of snapshots and the sim hash. */
static struct { VertV *verts; s32 count; } poly_scratch;

void coll_poly_scratch_region(const void **p, size_t *n)
{
    *p = &poly_scratch;
    *n = sizeof poly_scratch;
}

static VertV *poly_test_verts(s32 count)
{
    if (count > poly_scratch.count) {
        view_alloc_enter();
        VertV *grown = (VertV *)realloc(poly_scratch.verts, (size_t)count * sizeof *grown);
        view_alloc_leave();
        if (grown == NULL) pp_fault("coll_poly_test: out of host memory for the vertices", (u32)count);
        memset(grown + poly_scratch.count, 0, (size_t)(count - poly_scratch.count) * sizeof *grown);
        poly_scratch.verts = grown;
        poly_scratch.count = count;
    }
    return poly_scratch.verts;
}

/* the polygon test of a wheel (or of a wheel's last position, `last` non-NULL) against a face: the nearest point, the depth, the edge and the face basis */
s16 coll_poly_test(const CollPoly *face, const f32 wp[3], const f32 *last, f32 point[3], f32 *depth, s16 *vertex, f32 basis[9], f32 limit)
{
    u32 names = (u32)(face->cnt & 15);
    u32 read = names > 2 ? names : 2;    /* trk_poly_test reads the first two decoded indices whatever the face's count (0 when the face names none) */
    u8 stream[15 * 3 + INDEX_STREAM_PAD];
    s16 decoded[DECODED_MAX];
    VertV *verts;
    s32 vert_count = 1;
    s16 result;
    u32 k;

    memcpy(stream, g_vidx + (u16)face->off, names * 3u + INDEX_STREAM_PAD);
    memset(decoded, 0, sizeof decoded);
    trk_vidx_decode(stream, (s32)names, decoded);
    for (k = 0; k < read; k++) {
        if ((s32)(u16)decoded[k] + 1 > vert_count)
            vert_count = (s32)(u16)decoded[k] + 1;
    }
    verts = poly_test_verts(vert_count);   /* the vertices trk_poly_test reads are filled in from the table, the others zero */
    for (k = 0; k < read; k++) {
        const CollVert *v = coll_vert((u16)decoded[k]);

        verts[(u16)decoded[k]].x = v->pos[0];
        verts[(u16)decoded[k]].y = v->pos[1];
        verts[(u16)decoded[k]].z = v->pos[2];
        verts[(u16)decoded[k]].w = v->frac;
    }
    result = trk_poly_test(face, verts, vert_count, stream, wp, last, point, depth, vertex, basis, limit);
    for (k = 0; k < read; k++)   /* all zero again for the next test */
        memset(&verts[(u16)decoded[k]], 0, sizeof *verts);
    return result;
}

/* the point and basis of a tube road segment (the face's wall) at `position`: `point` and `basis` are the callee's outputs */
void coll_road_tube(u16 vertex, const f32 position[3], f32 point[3], f32 basis[9], f32 limit)
{
    s32 count;
    const RoadSegV *segs = coll_loaded_segments(&count);

    trk_road_tube(segs, count, vertex, position, point, basis, limit);
}

/* the point and basis of a smooth road segment (the face's path) at `position` */
void coll_path_interp(u16 vertex, const f32 position[3], f32 point[3], f32 basis[9])
{
    s32 count;
    const RoadSegV *segs = coll_loaded_segments(&count);

    fPathInterp(segs, count, 0, vertex, position, point, basis);
}
