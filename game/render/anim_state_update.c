/*
 * anim_state_update — per-frame update of one wheel visual of a car.
 *
 * v is the visual slot (a CarSlot of the car: the tire index in the state word, the scene object in the handle, the car in the index, the
 * accumulated spin angle and its last update time). With op 0 it hides the scene object, clears the callback and object id and returns.
 * Otherwise it shows or hides the object (visual_show_set, visual_part_show_set), takes the wheel height from the suspension plus the tire radius
 * and position from the car spec (clamped to 0..0.5, with random jitter when the surface code is 1), adds a camera-shake term for the controlling
 * player's front-left wheel, advances the spin angle by angular velocity times elapsed time (a fixed step above 64 rad/s), steers the front
 * wheels, and for tire 0 picks the blurred or sharp tire texture. It then builds the rotation, applies a per-car-type scale and sets the scene
 * node pose; translucency toggles node flag bit 31.
 *
 * The pose, matrix and euler angles are locals that the callees (euler_to_matrix, mat3_scale, scene_node_pose_set) take by pointer. The per-tire
 * members of the car record (suspension, angular velocity, surface code, tire description) are named per tire in the model, hence the switches.
 *
 * ROM: 0x8008D93C (1840 bytes)
 *
 */
#include "native/types.h"
#include "car_native.h"
#include "race/race_seats.h"
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_pose_set(s16 node, const f32 *pos, const f32 *mat);
s32 pp_visual_show_set(s32 flag, const s16 *object);
s32 visual_part_show_set(const s16 *object, s32 show, s32 part);
void pp_scene_node_tex_set(s16 node_index, NlTexture *value, s32 word);   /* the typed form of the contract (render/scene_node_tex_set.c) */
void euler_to_matrix(f32 (*matrix)[3], const f32 *angle);
void mat3_scale(const f32 (*src)[3], f32 (*dst)[3], f32 scale);
s32 pp_rand(void);

static f32 tire_suspension(const Car *m, s32 tire)
{
    switch (array_index(tire, 4, __LINE__)) {
    case 0: return m->suscomp_0;
    case 1: return m->suscomp_1;
    case 2: return m->suscomp_2;
    default: return m->suscomp_3;
    }
}

static f32 tire_angvel(const Car *m, s32 tire)
{
    switch (array_index(tire, 4, __LINE__)) {
    case 0: return m->tire0_angvel;
    case 1: return m->tire1_angvel;
    case 2: return m->tire2_angvel;
    default: return m->tire3_angvel;
    }
}

static u16 tire_surface_code(const Car *m, s32 tire)
{
    return array_index(tire, 4, __LINE__) < 3 ? m->sviscode[tire] : m->sviscode_3;
}

static f32 tire_radius(const CarSpec *spec, s32 tire)
{
    const TireDesc *d;

    switch (array_index(tire, 4, __LINE__)) {
    case 0: d = spec->tire_info_0; break;
    case 1: d = spec->tire_info_1; break;
    case 2: d = spec->tire_info_2; break;
    default: d = spec->tire_info_3; break;
    }
    return d->v[0];
}

/* a byte the model has no member of its own for: the high byte of bbox_vertices[596].pos16[2] */
static s8 bbox_vertex_596_high_byte(void)
{
    return (s8)((u16)bbox_vertices[596].pos16[2] >> 8);
}

void pp_anim_state_update(CarSlot *v, s16 op)
{
    f32 pos[3];
    f32 mat[3][3];
    f32 euler[3];
    f32 spring, spring2, t, vel, lastpos, scale;
    const Car *m;
    const CarData *car;
    const CarSpec *config;
    s16 tire, slot, mph, row, index;
    s8 controller;
    s32 lucent, show, appearance;

    if (op == 0) {
        scene_node_hide(v->handle, 1, 15);
        v->cb = 0;
        v->handle = -1;
        return;
    }
    slot = v->index;
    tire = v->state;
    m = &ARRAY_AT(cars, slot);
    car = &ARRAY_AT(game_car, slot);
    spring = tire_suspension(m, tire);
    lucent = cheat_invisible_car != 0;
    if (!lucent)
        lucent = (car->flags & 8) != 0;
    mph = (s16)(car->mph >> 2);
    controller = car->view_slot;
    appearance = (s32)car->flags;
    if (m->kind == 2)
        row = (s16)(race_seat_setup_player(m->slot) + 1);   /* a remote human past the four: player 0's row (race_seats.h) */
    else
        row = 0;
    config = ARRAY_AT(car_spec_table, m->car_type).spec;
    show = (appearance & 16) == 0;
    if (show)
        show = car->hidden == 0;
    if (!pp_visual_show_set(show, &v->handle))
        return;
    visual_part_show_set(&v->handle, car->render_state >= 2, (s32)controller);
    if (tire_surface_code(m, tire) == 1) {
        t = (f32)(mph >> 2) * wheel_jitter_per_speed;
        if (t > wheel_jitter_max)
            t = wheel_jitter_max;
        spring = spring + ((f32)pp_rand() * t) / 32768.0f;
    }
    if (spring < 0.0f)
        spring = 0.0f;
    else if (spring > 0.5f)
        spring = 0.5f;
    memset(pos, 0, sizeof pos);
    memset(mat, 0, sizeof mat);
    memset(euler, 0, sizeof euler);
    pos[0] = ARRAY_AT(config->tire_pos_x, tire);
    pos[1] = (tire_radius(config, tire) + ARRAY_AT(config->tire_pos_y, tire)) + spring;
    pos[2] = ARRAY_AT(config->tire_positions, tire);
    if (controller >= 0 && car->render_state == 1 && tire == 0) {
        View *view = &ARRAY_AT(views, controller);

        t = (f32)(mph >> 2) * wheel_shake_per_speed;
        if (tire_surface_code(m, tire) == 1)
            spring2 = (((f32)pp_rand() * 2.0f) / 32768.0f - 1.0f) * t;
        else if (tire_surface_code(m, tire) == 8)
            spring2 = 0.0f;
        else
            spring2 = ((((f32)pp_rand() * 2.0f) / 32768.0f - 1.0f) * t) * 0.25f;
        view->spring_save = view->spring_save * 0.75f + spring2;
    }
    vel = tire_angvel(m, tire);
    lastpos = v->angle;
    if (vel > 64.0f)
        lastpos = lastpos + wheel_spin_step_fast;
    else
        lastpos = lastpos + vel * (race_clock - v->time);
    v->angle = lastpos;
    v->time = race_clock;
    euler[0] = -lastpos;
    euler[1] = tire < 2 ? -m->steerangle : 0.0f;
    euler[2] = 0.0f;
    if (tire == 0) {
        index = m->body_type;
        if (vel > 64.0f) {
            if (!expansion_pak && bbox_vertex_596_high_byte() >= 0 && bbox_vertex_596_high_byte() < 6)
                index = 0;
            else
                index = ARRAY_AT(tire_blur_texdef_by_body, index);
        } else {
            index = (s16)(index + 3);
            if (!expansion_pak && bbox_vertex_596_high_byte() >= 0 && bbox_vertex_596_high_byte() < 6)
                index = 16;
        }
        pp_scene_node_tex_set(v->handle, (NlTexture *)ARRAY_AT(texdef_ref, index).def, -1);
    }
    euler_to_matrix(mat, euler);
    if (m->kind == 2 && race_seat_setup(m->slot) != NULL)   /* a remote seat's own wheels (race_seats.h) */
        scale = tire >= 2 ? race_seat_setup(m->slot)->wheel_rear : race_seat_setup(m->slot)->wheel_front;
    else if (tire >= 2)
        scale = ARRAY_AT(wheel_scale_rear, row * 13 + m->car_type);
    else
        scale = ARRAY_AT(wheel_scale_front, row * 13 + m->car_type);
    if (scale != 1.0f)
        mat3_scale((const f32 (*)[3])mat, mat, scale);
    scene_node_pose_set(v->handle, pos, &mat[0][0]);
    if (lucent)
        ARRAY_AT(models, v->handle).flags ^= 2147483648u;
    else
        ARRAY_AT(models, v->handle).flags &= 2147483647u;
}
