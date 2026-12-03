/*
 * car_visuals_update — update callback of a car's trail effect object (op 0 hides it).
 *
 * v is the visual slot (a CarSlot: state = the scale step, handle = the scene object, index = the car, flags, time; the callback is set by
 * car_trail_slot_init). With op 0 it hides the scene object and clears the callback and object id. Otherwise, while the car's model state is
 * nonzero it shows the object, plays sound 61 for the car (kept in the car's sound member), and scales the object up in six steps (index 0..6,
 * one step per timer interval); when the state returns to zero it steps back down to nothing, frees the sound and clears the flags. While active
 * it also poses the object from the car's pose angle and, in a one-player game (num_humans == 1), spawns the crash effect for the car. Visibility
 * and translucency follow the car flags (0x10 hides, 0x08 makes translucent). The car's model record is cars[slot] and its game record
 * game_car[slot]. The sound start of the two show paths is one helper; NEW (online): it plays only for this machine's own car
 * (race_seats.h race_car_sounds_own).
 *
 * ROM: 0x800924F4 (1676 bytes)
 */
#include "native/types.h"
#include "native/mutexes.h"
#include "car_native.h"
#include "race/race_seats.h"
s32 pp_visual_show_set(s32 flag, const s16 *object);
void scene_node_hide(s32 node, s32 mode, u32 views);
void scene_node_show(s32 node, s32 mode, u32 views);
void car_vis_flag_clear(s16 car, s16 which);
s32 visual_part_show_set(const s16 *object, s32 show, s32 part);
u32 snd_play(u32 index, u32 other, u32 value, u8 mode);
void snd_params_set(s32 h, f32 x, f32 y, f32 z, f32 w);
void snd_volume_set(s32 h, f32 opacity);
void snd_free(s32 h);
void crash_effect_spawn(s32 slot_w, u32 type, s32 alt, const f32 *vec);

void scene_node_pose_set(s16 node, const f32 *pos, const f32 *mat);
void mat3_copy(const f32 *src, f32 *dst);
void mat3_rotate_x(f32 angle, f32 (*uv)[3]);

#define FLAG_REVERSE   1u        /* the slot is the second trail of the car */
#define FLAG_ANIM_ON   0x10u     /* the trail is shown */
#define FLAG_GROW      0x100u
#define FLAG_SHRINK    0x200u
#define FLAG_ACTIVE    0x1000u
#define STEPS 6

static const f32 identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };   /* the 3x3 identity matrix */

/* The scale vector and the object's matrix. */
typedef struct Frame {
    f32 pos[3];
    f32 mat[9];
} Frame;

/* Starts the car's sound 61 and sets its parameters under the sound command lock. */
static void sound_start(Car *model)
{
    s32 handle;

    if (!race_car_sounds_own(model->slot))   /* NEW (online): another player's wings are not this machine's to hear (race_seats.h) */
        return;
    handle = snd_play(61, model->slot, 2, 2);

    model->sound = handle;
    mutex_take(MUTEX_SOUND);
    snd_params_set(handle, -2.0f, -2.0f, -2.0f, 0.75f);
    mutex_give(MUTEX_SOUND);
    snd_volume_set(model->sound, 0.5f);
}

static void sound_release(Car *model)
{
    if (model->sound != -1) {
        snd_free(model->sound);
        model->sound = -1;
    }
}

/* One scale step of the trail object: the vector scaled by step / 6, posed, and the next step's time. */
static void scale_step(CarSlot *v, Frame *frame, s32 delta, f32 interval)
{
    frame->pos[0] = frame->pos[0] * ((f32)v->state / 6.0f);
    scene_node_pose_set(v->handle, frame->pos, NULL);
    v->state = (s16)(v->state + delta);
    v->time = race_clock + interval;
}

void pp_car_visuals_update(CarSlot *v, s16 op)
{
    Frame frame;
    s16 slot;
    s32 reverse;
    s32 lucent;
    s32 hulk;
    f32 sign;
    Car *model;
    const CarData *car;

    if (op == 0) {
        if (v->handle >= 0)
            scene_node_hide(v->handle, 0, 15);
        v->cb = 0;
        v->handle = -1;
        return;
    }
    slot = v->index;
    reverse = (v->flags & FLAG_REVERSE) != 0;
    sign = reverse ? 1.0f : -1.0f;
    model = &ARRAY_AT(cars, slot);
    frame.pos[0] = sign * ARRAY_AT(car_trail_offset, model->car_type).offset_x;
    frame.pos[1] = ARRAY_AT(car_trail_offset, model->car_type).offset_y;
    frame.pos[2] = 0.0f;
    if (model->wing_deployed == 0 || race_over.flag != 0) {
        if (v->flags & FLAG_ANIM_ON) {
            v->flags = v->flags & (u32)~FLAG_GROW;
            v->flags = v->flags | 4608;
            if (model->sound == -1)
                sound_start(model);
        } else if (!(v->flags & FLAG_ACTIVE)) {
            car_vis_flag_clear(slot, (s16)reverse);
            scene_node_hide(v->handle, 0, 15);
            return;
        }
    }
    if (model->wing_deployed != 0 && !(v->flags & FLAG_ANIM_ON)) {
        scene_node_show(v->handle, 0, 15);
        v->flags = v->flags | 4368;
        v->state = 0;
        v->time = race_clock + trail_start_delay;
        if (model->sound == -1)
            sound_start(model);
    }
    if (v->flags & FLAG_ACTIVE) {
        s32 growing = (v->flags & FLAG_GROW) != 0;

        if (!growing && (v->flags & FLAG_SHRINK) && model->wing_deployed != 0 && race_over.flag == 0) {
            v->flags = v->flags & (u32)~FLAG_SHRINK;
            v->flags = v->flags | FLAG_GROW;
            growing = 1;
        }
        if (growing) {
            if (v->time < race_clock) {
                scale_step(v, &frame, 1, trail_grow_interval);
                if (v->state == STEPS) {
                    v->flags = v->flags & (u32)~4352;
                    sound_release(model);
                }
            }
        } else if (v->flags & FLAG_SHRINK) {
            if (v->time < race_clock) {
                scale_step(v, &frame, -1, trail_shrink_interval);
                if (v->state == -1) {
                    v->flags = v->flags & (u32)~4624;
                    sound_release(model);
                }
            }
        }
    }
    if (v->flags & FLAG_ANIM_ON) {
        mat3_copy(identity, frame.mat);
        mat3_rotate_x(ARRAY_AT(game_car, slot).pl_input->sy * trail_pitch_gain, (f32 (*)[3])frame.mat);
        scene_node_pose_set(v->handle, NULL, frame.mat);
        if (num_humans == 1) {
            crash_effect_spawn(slot, reverse ? 7 : 6, 0, frame.pos);
        }
    }
    car = &ARRAY_AT(game_car, slot);
    hulk = (car->flags & 16) != 0;
    lucent = cheat_invisible_car != 0 || (car->flags & 8) != 0;
    if (pp_visual_show_set(!hulk && !car->hidden, &v->handle)) {
        visual_part_show_set(&v->handle, car->render_state >= 2, (s32)car->view_slot);
        if (lucent)
            ARRAY_AT(models, v->handle).flags ^= 2147483648u;
        else
            ARRAY_AT(models, v->handle).flags &= 2147483647u;
    }
}
