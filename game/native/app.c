/*
 * app.c -- the race and car state the Mac bridge reports, read from (and a few writes into) the native records. See app.h.
 */
#include <math.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include "native/array_idx.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/app.h"
#include "native/gfx3d.h"
#include "native/loaders/nl_gen.h"
#include "race/race_seats.h"

#define BRIDGE_MAX_CARS CAR_COUNT   /* every car of a race: 6 in the original, up to 16 in a 16-seat match */

_Static_assert(sizeof(Car) + sizeof(CarData) <= APP_CAR_STATE_MAX, "APP_CAR_STATE_MAX holds a car and its race record");
#define CP_COUNT ((s32)(sizeof checkpoints / sizeof checkpoints[0]))
#define SLOT_COUNT ((s32)(sizeof slots / sizeof slots[0]))
#define GAME_CAR_COUNT ((s32)(sizeof game_car / sizeof game_car[0]))
#define CAR_COUNT ((s32)(sizeof cars / sizeof cars[0]))

int app_num_cars(void)
{
    int n = (s8)num_cars;
    return n < 0 ? 0 : (n > BRIDGE_MAX_CARS ? BRIDGE_MAX_CARS : n);
}

int app_player_car(void)
{
    return players[0].car_slot;
}

int app_player_car_of(int player)
{
    return player >= 0 && player < (int)(sizeof players / sizeof players[0]) ? players[player].car_slot : -1;
}

static int car_in_range(int car) { return car >= 0 && car < (int)(sizeof game_car / sizeof game_car[0]); }
int app_car_brake_lit(int car)
{
    if (!car_in_range(car)) return 0;
    uint32_t flags = game_car[car].flags;
    return (flags & 4096u) != 0 && (flags & 16u) == 0;
}
int app_car_battle_kills(int car) { return car_in_range(car) ? game_car[car].pl_kills : 0; }
int app_car_team_kills(int car)
{
    int team = car_in_range(car) && car < (int)(sizeof team_table / sizeof team_table[0]) ? team_table[car] : -1;
    return team >= 0 && team < (int)(sizeof team_kills / sizeof team_kills[0]) ? team_kills[team].kills : 0;
}
int app_car_stunt_score(int car) { return car_in_range(car) ? stunt_scores[car].key : 0; }

void app_car(int i, AppCar *o)
{
    const Car *car;
    int slot;

    memset(o, 0, sizeof *o);
    if (i < 0 || i >= CAR_COUNT)
        return;
    car = &cars[i];
    o->pos[0] = car->RWR[0];
    o->pos[1] = car->RWR[1];
    o->pos[2] = car->RWR[2];
    o->vel[0] = car->RWV_x;
    o->vel[1] = car->RWV_y;
    o->vel[2] = car->RWV_z;
    o->M[0] = car->UV_00;
    o->M[1] = car->UV_01;
    o->M[2] = car->UV_02;
    o->M[3] = car->UV_10;
    o->M[4] = car->UV_11;
    o->M[5] = car->UV_12;
    o->M[6] = car->UV_20;
    o->M[7] = car->UV_21;
    o->M[8] = car->UV_22;
    o->speed = sqrtf(o->vel[0] * o->vel[0] + o->vel[1] * o->vel[1] + o->vel[2] * o->vel[2]);
    o->rpm = car->rpm;
    o->gear = car->mainin_gear;
    o->steer = car->steer;
    o->gas = car->gas;
    o->brake = car->mainin_brake;
    o->lap = car->laps;
    o->next_cp = car->next_cp;
    o->kind = car->kind;
    slot = car->slot;
    if (slot >= 0 && slot < GAME_CAR_COUNT) {
        const CarData *record = &game_car[slot];

        o->place = record->place;
        o->finished = record->place_locked;
        o->finish_time = record->fintime;
        o->race_dist = record->distance;
    }
}

void app_place_car(int i, const float pos[3], const float M[9])
{
    Car *car;

    if (i < 0 || i >= CAR_COUNT)
        return;
    car = &cars[i];
    car->RWR[0] = pos[0];
    car->RWR[1] = pos[1];
    car->RWR[2] = pos[2];
    car->lastRWR_x = pos[0];
    car->lastRWR_y = pos[1];
    car->lastRWR_z = pos[2];
    car->RWV_x = 0.0f;
    car->RWV_y = 0.0f;
    car->RWV_z = 0.0f;
    car->V_x = 0.0f;
    car->V_y = 0.0f;
    car->V_z = 0.0f;
    car->W_x = 0.0f;
    car->W_y = 0.0f;
    car->W_z = 0.0f;
    car->UV_00 = M[0];
    car->UV_01 = M[1];
    car->UV_02 = M[2];
    car->UV_10 = M[3];
    car->UV_11 = M[4];
    car->UV_12 = M[5];
    car->UV_20 = M[6];
    car->UV_21 = M[7];
    car->UV_22 = M[8];
}

float app_race_time(void) { return race_clock; }
uint32_t app_sim_ticks(void) { return (uint32_t)framecount; }
long app_frame_state_tick(void)
{
    long latest = -1;
    if (!(tick_len > 0.0f))
        return -1;
    for (s32 i = 0; i < race_car_slots(); i++) {
        if (!cars[i].in_game || game_car[i].pl_excluded >= 2)
            continue;
        long t = lroundf(game_car[i].time / tick_len);
        if (t > latest)
            latest = t;
    }
    return latest;
}
int app_car_shown_pos(int i, float out[3])
{
    if (i < 0 || i >= GAME_CAR_COUNT)
        return 0;
    for (int k = 0; k < 3; k++)
        out[k] = game_car[i].pos[k];
    return 1;
}

int app_car_wheels(int i, float out[4][4])
{
    float shown[3];

    if (i < 0 || i >= CAR_COUNT || !app_car_shown_pos(i, shown))
        return 0;
    const Car *car = &cars[i];
    const f32 *tire = &car->TIRERWR_0_x, *comp = &car->suscomp_0;
    const s32 *road = &car->roadcode_0;
    for (int k = 0; k < 4; k++) {
        for (int a = 0; a < 3; a++)
            out[k][a] = tire[3 * k + a] + (shown[a] - car->RWR[a]);
        float air = car->wheel_gap[k] + (shown[1] - car->RWR[1]);   /* (moved with the car to its shown place too: the frame's time) */
        out[k][3] = comp[k] >= 0.0f && road[k] != 8 ? 0.0f : (air > 1e-3f ? air : 1e-3f);
    }
    return 1;
}

int app_laps_to_win(void) { return total_laps; }

void app_set_laps_to_win(int n) { total_laps = (s16)n; }
void app_set_random_seed(uint32_t state) { seed.state = (s32)state; }

int app_num_checkpoints(void) { return cp_hdr.count; }

void app_checkpoint(int i, float p[3])
{
    const Checkpoint *cp;

    if (i < 0 || i >= CP_COUNT) {
        p[0] = p[1] = p[2] = 0.0f;
        return;
    }
    cp = &checkpoints[i];
    p[0] = cp->pos[0];
    p[1] = cp->pos[1];
    p[2] = cp->pos[2];
}

void app_wreck(int i, AppWreck *o)
{
    const Car *car;
    int slot;

    memset(o, 0, sizeof *o);
    if (i < 0 || i >= CAR_COUNT)
        return;
    car = &cars[i];
    o->crash = car->enabled;
    o->respawn = car->respawn;
    o->selected = car->selected;
    o->clock = car->clock;
    slot = car->slot;
    if (slot >= 0 && slot < GAME_CAR_COUNT) {
        o->wreck = game_car[slot].clear;
        o->respawn_event = game_car[slot].respawn_event;
    }
}

void road_tables_init(const u8 *road);   /* game/track/road_tables_init.c */

int app_road_header(uint16_t counts[6])
{
    const u8 *h = (const u8 *)chase_cam_target;
    int i;

    if (h == NULL)
        return 0;
    for (i = 0; i < 6; i++)
        counts[i] = (uint16_t)((h[2 * i] << 8) | h[2 * i + 1]);
    return 1;
}

void app_road_clear_caches(void)
{
    s32 i, w;

    for (i = 0; i < (s32)(sizeof cars / sizeof cars[0]); i++) {   /* every car seat (16 in the online version) */
        Car *car = &cars[i];

        car->wheel_cell_0 = 0; car->wheel_cell_1 = 0; car->wheel_cell_2 = 0; car->wheel_cell_3 = 0;
        for (w = 0; w < 4; w++)
            car->wheelPoly[w] = 0;
        car->push_poly = NULL;
    }
}

int app_road_swap(const uint8_t *road, size_t len)
{
    u8 *block;
    u16 n[6];
    size_t need;
    int i;

    if (len < 16)
        return -1;
    for (i = 0; i < 6; i++)
        n[i] = (u16)((road[2 * i] << 8) | road[2 * i + 1]);
    need = 16u + (size_t)n[0] * 132 + (size_t)n[1] * 20 + (size_t)n[2] * 24 + (size_t)n[3] * 8 + (size_t)n[4] * 32 + (size_t)n[5];
    if (len < need)
        return -1;
    block = (u8 *)calloc(1, len + 16);
    memcpy(block, road, len);
    road_tables_init(block);
    app_road_clear_caches();
    return 0;
}

int app_car_body(int slot)
{
    return slot >= 0 && slot < SLOT_COUNT ? slots[slot].model : 0;
}

void car_paint_palette_build(s16 index, s16 palette, u8 first, u8 second, u8 third);   /* audio/car_paint_palette_build.c */

/* Review runs of the paint-keyed car models (RUSH_DEV_PAINT_CYCLE, RUSH_DEV_PAINT_TRIM): car `car`'s paint palette rebuilt with paint
 * colours first, second and third (0..31; -1 keeps the car's own). Game state: never called in play. */
void app_car_paint_set(int car, int first, int second, int third)
{
    if (car < 0 || car >= SLOT_COUNT || first >= 32 || second >= 32 || third >= 32) return;
    car_paint_palette_build((s16)car, (s16)slots[car].model, (u8)(first >= 0 ? first : cars[car].tune),
                            (u8)(second >= 0 ? second : cars[car].variant), (u8)(third >= 0 ? third : cars[car].style));
}

int app_track_id(void) { return cp_hdr.start_time; }

int app_track_index(void) { return track_index; }

float app_car_speed(int car) { return car >= 0 && car < 16 ? cars[car].magvel : 0.0f; }

int app_car_on_boost_pad(int car)
{
    if (car < 0 || car >= 16) return 0;
    const Car *c = &cars[car];
    return c->roadboost > 0 || c->roadboost_1 > 0 || c->roadboost_2 > 0 || c->roadboost_3 > 0;
}

uint32_t app_game_state(void) { return gstate; }

uint32_t app_race_panel(void) { return (uint32_t)walk_disable; }

int app_road_points(void)
{
    return route_pts != NULL ? (int)map_net : 0;
}

int app_road_point(int i, int *x, int *z)
{
    if (route_pts == NULL || i < 0 || i >= (int)(sizeof route_pts->pts / sizeof route_pts->pts[0]))
        return 0;
    *x = route_pts->pts[i].x;
    *z = route_pts->pts[i].z;
    return 1;
}

int app_track_path(int path, float *xz, int max)
{
    int n = 0;
    if (path == 0) {
        if (route_pts == NULL) return 0;
        int count = (int)map_net, cap = (int)(sizeof route_pts->pts / sizeof route_pts->pts[0]);
        for (int i = 0; i < count && i < cap && n < max; i++, n++) { xz[2 * n] = route_pts->pts[i].x; xz[2 * n + 1] = route_pts->pts[i].z; }
        return n;
    }
    if (path < 1 || path > (int)(sizeof routes / sizeof routes[0])) return 0;
    const Route *r = &routes[path - 1];
    if (r->points == NULL) return 0;
    int count = (int)(u16)(r->numPoints >> 16);
    for (int i = 0; i < count && n < max; i++, n++) { xz[2 * n] = r->points[i].x; xz[2 * n + 1] = r->points[i].z; }
    return n;
}

int app_view_eyes(float (*eyes)[3], int max, int *mirrored)
{
    int n = (int)nviews < max ? (int)nviews : max;
    for (int v = 0; v < n; v++) for (int k = 0; k < 3; k++) eyes[v][k] = views[v].eye[k];
    *mirrored = mirror_b.mirrored != 0;
    return n;
}

size_t app_car_state_size(void) { return sizeof(Car) + sizeof(CarData); }

void app_car_state_save(int i, void *dst)
{
    u8 *out = (u8 *)dst;

    memcpy(out, &cars[ARRAY_IDX(i, CAR_COUNT)], sizeof(Car));
    memcpy(out + sizeof(Car), &game_car[ARRAY_IDX(i, GAME_CAR_COUNT)], sizeof(CarData));
}

void app_car_state_restore(int i, const void *src)
{
    const u8 *in = (const u8 *)src;

    memcpy(&cars[ARRAY_IDX(i, CAR_COUNT)], in, sizeof(Car));
    memcpy(&game_car[ARRAY_IDX(i, GAME_CAR_COUNT)], in + sizeof(Car), sizeof(CarData));
}

int app_car_kind(int i) { return cars[ARRAY_IDX(i, CAR_COUNT)].kind; }

uint32_t app_game_frames(void) { return game_frames; }

int app_car_battle_view(int car, float pos[3], float nose[3], int *weapon)
{
    const CarData *c = &game_car[ARRAY_IDX(car, CAR_COUNT)];
    for (int k = 0; k < 3; k++) { pos[k] = c->pos[k]; nose[k] = c->matrix[6 + k]; }
    *weapon = c->pl_weapon;
    return cars[ARRAY_IDX(car, CAR_COUNT)].in_game != 0;
}

#define BATTLE_PICKUP_FIRST 350
#define BATTLE_PICKUP_LAST 360
int app_level_objects(void) { return (int)(sizeof level_objects / sizeof level_objects[0]); }
int app_battle_pickup(int i, float pos[3])
{
    if (i < 0 || i >= app_level_objects()) return 0;
    const LevelObject *o = &level_objects[i];
    if (o->kind < BATTLE_PICKUP_FIRST || o->kind > BATTLE_PICKUP_LAST || !(o->flags & 2u)) return 0;
    for (int k = 0; k < 3; k++) pos[k] = o->pos[k];
    return 1;
}

int app_cheat_code(int k, int *n, uint32_t held[20], uint32_t pressed[20])
{
    const CheatCode *code;
    int i;

    if (k < 0 || k >= (int)(sizeof cheat_codes / sizeof cheat_codes[0]))
        return 0;
    code = &cheat_codes[k];
    *n = (int)(code->words[0] >> 24);                  /* the step count is the first byte of the record */
    for (i = 0; i < 20; i++) {
        held[i] = code->words[1 + i];                  /* +4 + 4 * i */
        pressed[i] = code->words[21 + i];              /* +0x54 + 4 * i */
    }
    return 1;
}

void app_menu_row_enable(int row)
{
    if (row >= 0 && row < (int)(sizeof menu_row_enabled / sizeof menu_row_enabled[0]))
        menu_row_enabled[row] = 1;
}

int app_menu_selected(void) { return (int)menu_sel; }

/* ---- "Unlock all" ---- */

void unl_recompute(void);   /* modes/unl_recompute.c */

int app_unlock_switches_apply(void)
{
    int changed = cheat_allcars != 1 || cheat_alltracks != 1 || cheat_allparts != 1;

    if (changed) {
        cheat_allcars = 1;
        cheat_alltracks = 1;
        cheat_allparts = 1;
    }
    return changed;
}

/* every active player's profile reference -> slot -> data link -> profile block: the chain unl_recompute reads. A player whose slot has no data link
 * ends the chain there (no profile loaded); a missing reference or slot, or a link without its block, is a chain the recompute cannot read yet. */
int app_unlock_players_ready(void)
{
    s32 n = num_humans;
    s32 p;

    if (n < 1 || n > 4)
        return 0;
    for (p = 0; p < n; p++) {
        const ProfileRef *ref = players[p].profile;

        if (ref == NULL || ref->slot == NULL)
            return 0;
        if (ref->slot->next == NULL)
            continue;
        if (ref->slot->next->data == NULL)
            return 0;
    }
    return 1;
}

void app_unlock_recompute(void)
{
    unl_recompute();
}

uint32_t gfx_rsp_task_word(const OSScTask *task)
{
    return gfx_address_of(&task->task_type);
}

/* ---- the frame's output buffers as the RSP reads them ----
 * The frame blocks (frame_dl: the head with the viewports, the light-direction vertices, the matrices and look-at lights, then the command area) and
 * the vertex buffers (vtx_buffer) are native records the game writes typed, placed at the addresses the display list's words name (game_late_init).
 * The word at byte `off` of each, big-endian, from its members. */
static u32 vertex_word(const s16 ob[3], u16 flag, const s16 tc[2], const u8 color[4], u32 off)
{
    switch ((off & 15) / 4) {
    case 0: return (u32)(u16)ob[0] << 16 | (u16)ob[1];
    case 1: return (u32)(u16)ob[2] << 16 | flag;
    case 2: return (u32)(u16)tc[0] << 16 | (u16)tc[1];
    default: return (u32)color[0] << 24 | (u32)color[1] << 16 | (u32)color[2] << 8 | color[3];
    }
}

static u32 frame_block_word(const FrameDl *f, u32 off)
{
    const FrameHead *h = (const FrameHead *)f->head;
    const u8 *p;
    u32 w;

    if (off >= GFX3D_CMD_OFFSET) {
        const GfxCmd *c = &f->cmds[(off - GFX3D_CMD_OFFSET) / 8];

        return (off & 4) ? c->w1 : c->w0;
    }
    p = f->head + off;                                /* a byte of the head (the command area is cmds, above) */
    if (off < 64) {                                   /* the viewports: halfwords */
        const FrameVp *v = &h->vp[off / 16];
        const s16 *q = (off & 8) ? v->translate : v->scale;
        u32 k = (off & 7) / 2;

        return (u32)(u16)q[k] << 16 | (u16)q[k + 1];
    }
    if (off < 128) {                                  /* the light-direction vertices */
        const FrameVtx *v = &h->vtx[(off - 64) / 16];

        return vertex_word(v->ob, v->flag, v->tc, v->color, off);
    }
    if (off >= 640 && off < 1664)                     /* the look-at lights: bytes */
        return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
    memcpy(&w, p, 4);                                 /* the matrices (projection, look-at, identity, the scene walk's): words */
    return w;
}

/* the word at byte `off` of a wide block (gfx3d.h): an original block's, then the rest of the command area, the matrices, the look-at
 * records, the vertices and the 2D list */
static u32 frame_wide_word(const FrameDlWide *f, u32 off)
{
    u32 w;

    if (off < (u32)sizeof f->base)
        return frame_block_word(&f->base, off);
    if (off < (u32)offsetof(FrameDlWide, more_mtx)) {
        const GfxCmd *c = &f->more_cmds[(off - (u32)sizeof f->base) / 8];

        return (off & 4) ? c->w1 : c->w0;
    }
    if (off < (u32)offsetof(FrameDlWide, more_la)) {     /* the matrices: words */
        memcpy(&w, (const u8 *)f + off, 4);
        return w;
    }
    if (off < (u32)offsetof(FrameDlWide, vtx)) {         /* the look-at lights: bytes */
        const u8 *p = (const u8 *)f + off;

        return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
    }
    if (off < (u32)offsetof(FrameDlWide, cmds_2d)) {
        const VtxRec *v = &f->vtx[(off - (u32)offsetof(FrameDlWide, vtx)) / 16];

        return vertex_word(v->ob, v->flag, v->tc, v->color, off - (u32)offsetof(FrameDlWide, vtx));
    }
    {   /* the 2D list */
        const GfxCmd *c = &f->cmds_2d[(off - (u32)offsetof(FrameDlWide, cmds_2d)) / 8];

        return (off & 4) ? c->w1 : c->w0;
    }
}

static void word_put(uint8_t *d, u32 w)
{
    d[0] = (uint8_t)(w >> 24);
    d[1] = (uint8_t)(w >> 16);
    d[2] = (uint8_t)(w >> 8);
    d[3] = (uint8_t)w;
}

void gfx_frame_bytes(uint32_t phys, uint8_t *dst, uint32_t n)
{
    s32 i;
    u32 a;

    for (i = 0; i < 2; i++) {
        u32 fb = taskrec[i].commands != NULL ? gfx_physical(&frame_dl[i]) : 0;   /* the original blocks are placed once game_late_init set the records */
        u32 fe = taskrec[i].commands != NULL ? fb + (u32)sizeof frame_dl[i] : fb;
        u32 vb = gfx_physical(vtx_buffer[i]);
        u32 ve = vb + GFX3D_VTX_BYTES;
        u32 wb = gfx_physical(&frame_dl_wide[i]);
        u32 we = wb + (u32)sizeof frame_dl_wide[i];

        if ((phys + n <= fb || phys >= fe) && (phys + n <= vb || phys >= ve) && (phys + n <= wb || phys >= we))
            continue;
        for (a = phys; a < phys + n; a += 4) {
            if (a >= fb && a < fe) {
                word_put(dst + (a - phys), frame_block_word(&frame_dl[i], a - fb));
            } else if (a >= vb && a < ve) {
                const VtxRec *v = &vtx_buffer[i][(a - vb) / 16];

                word_put(dst + (a - phys), vertex_word(v->ob, v->flag, v->tc, v->color, a - vb));
            } else if (a >= wb && a < we) {
                word_put(dst + (a - phys), frame_wide_word(&frame_dl_wide[i], a - wb));
            }
        }
    }
}
