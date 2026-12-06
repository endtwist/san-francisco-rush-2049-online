/*
 * CheckCameraView — per-viewport camera and player update.
 *
 * Runs every rendered frame, from race_frame_players. In replay playback it moves
 * the viewed-car cursor (the player byte of viewport 0) to the next active car. For each viewport
 * it picks the camera view: in attract mode a random view every 2.5 to 3.5 s
 * (from a linear congruential generator, seed), and pad input cycles the
 * views. It then updates the viewport's wheel-contact average, which needs at
 * least three wheels on the ground, and places each car's model object at its
 * record position, 0.25 higher. The scan for the viewed car has no exit when no
 * car qualifies; that is the ROM's behaviour and it is kept.
 *
 * The name is the arcade source's (rushtherock game/scamera.c CheckCameraView, called once per frame from mdrive.c): the demo-mode view
 * swap and the pad view switching are the same work, done here for each viewport, with the wheel-contact average and the model
 * placement that the N64 build adds after it.
 *
 * ROM: 0x800EB90C (2000 bytes)  CheckCameraView
 * Native: the viewports are views[] (the car of a viewport is View.player), the car records game_car[] (CarData: render_state is the camera view
 * mode, view_slot the viewport of the car) and cars[] (Car), the pad words p1_cur_words / edge words, the per-viewport tables cam_hold (the fourth viewport's word is cheat_frame_scale_table[0]), vec,
 * wheel_contact_count and wheel_contact_avg, the car models models[].obj (Xform). The camera functions init_view3, profile_view_set, blink_resurrecting_cars,
 * mat3_copy are called directly; init_camera_on_track_for and setcamview_for gather the road and the profile and call the typed functions.
 *
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"
#include "native/view_pass.h"
#include "race/car_view_smooth.h"

void CheckCameraView(void);
void init_view3(CarData *gc);
void pp_profile_view_set(ProfileRef *handle, u8 value);
void blink_resurrecting_cars(void);
void mat3_copy(const f32 *src, f32 *dst);
void car_matrix_frame_scale(const CarData *car, const f32 *vel, const f32 *mat);   /* render/car_matrix_frame_scale.c */
void init_camera_on_track_for(const CarData *object);   /* camera/init_camera_on_track.c */
void setcamview_for(CarData *e);                         /* camera/setcamview.c */
f32 viGetTimeToDeadline(void);   /* boot/boot_vi.c: (deadline - tick) * seconds per tick */

static u32 lcg(void)
{
    u32 x = (u32)seed.state * 0x41C64E6Du + 0x3039u;

    seed.state = (s32)x;
    return x;
}

/* the hold time of viewport s: cam_hold has three words, the fourth viewport's word is the first entry of cheat_frame_scale_table */
static f32 *hold_time(s32 s)
{
    if (s == 3)
        return &cheat_frame_scale_table[0];
    return &ARRAY_AT(cam_hold, s).time;
}

/* The human cars no view of this machine shows (NEW, not original behaviour): an online match's remote humans. The loop above places the
 * drones' models; a human car's model is placed by its view's camera (setcamview: the car's position, 0.25 higher, through
 * car_matrix_frame_scale), and on the N64 every human had a view. A remote human has none here, so its model stayed where it was created
 * (the origin) and its body was drawn nowhere near the car: on the other human's screen the car was its player arrow and its shadow. Its
 * model is placed as its own view's camera places it. The models' transforms are the view side's (xform_pool). */
static void remote_humans_place(void)
{
    s32 i;

    view_pass_enter();
    for (i = 0; i < race_car_slots(); i++) {
        const Car *car = &cars[i];
        const CarData *rec = &game_car[i];
        f32 pos[3];

        if (car->in_game == 0 || car->kind != 2 || car->hide_car != 0 || rec->objnum < 0 || rec->view_slot >= 0)
            continue;
        pos[0] = rec->pos[0];
        pos[1] = rec->pos[1] + 0.25f;
        pos[2] = rec->pos[2];
        car_matrix_frame_scale(rec, pos, &rec->dr_uvs_tilt_00);
    }
    view_pass_leave();
}

static void zero_vec(vec_t *v)
{
    v->x = 0.0f;
    v->y = 0.0f;
    v->z = 0.0f;
}

/* cvt.w.s under round-to-zero: the IDO unsigned conversion sequence of the
 * ROM (pp_f2i_u32: negative -> 0xFFFFFFFF; out of range traps on the R4300).
 * Here the operand is always in [0, 11). */
static u32 f2u_rz(f32 f)
{
    return pp_f2i_u32(f);
}

/* the cursor goes to the next car that is in the game or whose viewport is not taken */
static void viewed_car_cycle(void)
{
    s32 v = (u8)ARRAY_AT(views, 0).player;
    CarData *rec = &ARRAY_AT(game_car, v);

    rec->view_slot = -1;
    do {
        v++;
        if (v >= track_state_block.nslots)
            v = 0;
        rec = &ARRAY_AT(game_car, v);
    } while (ARRAY_AT(cars, v).in_game == 0 && rec->view_slot < 0);
    rec->view_slot = 0;
    ARRAY_AT(views, 0).player = (u8)v;
}

static s32 attract_camera(CarData *rec, s32 s, s32 m)
{
    f32 clock = race_clock;
    f32 t0 = ARRAY_AT(cam_y_damp_misc.last_clock, s);
    u32 r1;
    u32 r2;
    f32 a;

    if (!(*hold_time(s) < clock - t0) && !(clock < t0))
        return m;
    if (m == 4)
        return m;
    if (!(viGetTimeToDeadline() > 3.0f))
        return m;
    ARRAY_AT(cam_y_damp_misc.last_clock, s) = race_clock;
    r1 = lcg();
    r2 = lcg();
    a = (f32)(s32)((r1 >> 16) & 0x7FFF) * 1.0f / 32768.0f;
    *hold_time(s) = (f32)(a + 2.5);
    switch (f2u_rz((f32)(s32)((r2 >> 16) & 0x7FFF) * 11.0f / 32768.0f)) {
    case 0: return 0;
    case 1: zero_vec(&ARRAY_AT(vec, s)); return 1;
    case 2: return m == 3 ? m : 2;
    case 3: return m == 2 ? m : 3;
    case 4: init_view3(rec); return 10;
    default:
        init_camera_on_track_for(rec);
        *hold_time(s) = 3.0f;
        return 6;
    }
}

static s32 pad_camera(PlayerRec *in, CarData *rec, s32 m)
{
    ProfileSlot *handle;

    /* the player record's car index: the high byte of its car word */
    if (ARRAY_AT(finished, (u32)in->car >> 24).controller != 0 && m != 4)
        return 5;
    if (m == 4)
        return m;
    if ((in->pressed & in->edge) == 0)
        return m;
    m++;
    if (!(m < 4))
        m = 0;
    handle = in->profile != NULL ? in->profile->slot : NULL;
    if (handle != NULL && handle->next != NULL)
        pp_profile_view_set((ProfileRef *)in->profile, (u8)m);
    if (m == 1) {
        zero_vec(&ARRAY_AT(vec, rec->view_slot));
    } else if (m == 2) {
        View *cam;

        init_view3(rec);
        cam = &ARRAY_AT(views, rec->view_slot);
        cam->eye_smoothed[0] = rec->pos[0];
        cam->eye_smoothed[1] = rec->pos[1] + 1.0f;
        cam->eye_smoothed[2] = rec->pos[2];
    } else if (m == 3) {
        init_view3(rec);
    }
    return m;
}

static void wheel_contacts(const Car *car, s32 s)
{
    const f32 suscomp[4] = { car->suscomp_0, car->suscomp_1, car->suscomp_2, car->suscomp_3 };
    s32 w;
    s32 n;

    ARRAY_AT(wheel_contact_count, s) = 0;
    ARRAY_AT(wheel_contact_avg, s) = 0.0f;
    for (w = 0; w < 4; w++) {
        if (car->wheel_gap[w] < 4.0f) {
            ARRAY_AT(wheel_contact_count, s) = (s8)(ARRAY_AT(wheel_contact_count, s) + 1);
            ARRAY_AT(wheel_contact_avg, s) = ARRAY_AT(wheel_contact_avg, s) + suscomp[w];
        }
    }
    n = ARRAY_AT(wheel_contact_count, s);
    if (n >= 3)
        ARRAY_AT(wheel_contact_avg, s) = ARRAY_AT(wheel_contact_avg, s) / (f32)n;
    else
        ARRAY_AT(wheel_contact_avg, s) = 0.0f;
}

void CheckCameraView(void)
{
    s32 v;
    s32 i;

    if (game_mode == 2 && (p1_cur_words[1] & 2u) && (pad_edge_latched[1] & 4u))
        viewed_car_cycle();

    view_pass_enter();   /* the cameras of this machine's views (native/view_pass.h) */
    for (v = 0; v < nplayers; v++) {
        View *view = &ARRAY_AT(views, v);
        PlayerRec *in = &ARRAY_AT(players, race_view_player(v));   /* the camera buttons of the view's player (race_seats.h view seat) */
        u32 c = (u8)view->player;
        CarData *rec = &ARRAY_AT(game_car, c);
        Car *car = &ARRAY_AT(cars, c);
        s32 m = rec->render_state;
        s32 s = rec->view_slot;

        if (gstate & 8u)
            m = attract_camera(rec, s, m);
        else
            m = pad_camera(in, rec, m);
        if (m != rec->render_state) {
            rec->saved_render_state = (s8)m;
            rec->render_state = (s8)m;
        }
        setcamview_for(rec);
        wheel_contacts(car, s);
    }
    view_pass_leave();

    blink_resurrecting_cars();
    for (i = 0; i < race_car_slots(); i++) {
        Car *car = &cars[i];
        CarData *rec = &game_car[i];
        s32 model;
        Xform *obj;
        f32 y;

        if (car->in_game == 0)
            continue;
        model = rec->objnum;
        if (model < 0 || car->kind == 2 || car->hide_car != 0)
            continue;
        obj = ARRAY_AT(models, (s16)model).obj;
        obj->pos_x = rec->pos[0];
        obj->pos_y = rec->pos[1];
        y = obj->pos_y;          /* ROM order: y re-read before z is stored */
        obj->pos_z = rec->pos[2];
        obj->pos_y = y + 0.25f;
        mat3_copy(&rec->dr_uvs_tilt_00, obj->m);
    }
    remote_humans_place();
    /* NEW (online): the cars no view of this machine follows eased onto their path after a rollback's correction (race/car_view_smooth.h) */
    view_pass_enter();
    car_view_smooth_apply();
    view_pass_leave();
}
