/*
 * race_frame — the per-frame race update and the per-player calls.
 *
 * race_frame_update runs the mode's own frame (stunt in mode 4, race_route_progress in mode 5, the battle overlay in mode 6, otherwise the drone
 * catch-up), then the checkpoint check (not in modes 4 and 6), the camera update, the re-placement of cars that were just respawned, and the car
 * reset check. race_frame_players runs the player update (CheckCameraView) for each local player. In mode 2 it also calls scene_node_pose_set for
 * each extra local player.
 *
 * ROM: 0x800EC0DC (180 bytes)  race_frame_players
 * ROM: 0x800FA9B4 (924 bytes)  race_frame_update
 * Native: the cars are cars[] (Car) and game_car[] (CarData), the viewports views[], the local players players[], the slot kinds slots[]. The slot
 * the original kept in its frame (the s16 whose address goes to blast_effect_spawn as the car index) is a local. The replay test follows the ghost
 * chain of the car's bind (ghost_binds[].slot -> entry -> image -> header) to the stream record's mode byte (GhostHeader.loaded). CheckCameraView,
 * update_game_data, scene_node_pose_set, blast_effect_spawn, car_sounds_stop, snd_play, voice_play_3d, stunt_abort, view_vec_clear,
 * car_effects_update, race_car_object_hit_test, car_effect_entities_update, tex_anim_update and race_hud_and_hint_update are called directly.
 *
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include "native/ghost.h"
#include "race/race_seats.h"
void race_stunt_frame(void);

void race_frame_players(void);
void race_frame_update(void);
void CheckCameraView(void);
void race_route_progress(void);                 /* race/race_modes.c */
void race_check_checkpoints(void);              /* race/race.c */
void race_frame_human_visibility(void);         /* race/load_frame.c */
void race_car_reset_check(void);                /* race/race_car_reset_check.c */
void battle_frame(void);                        /* battle/src/battle_update.c */
void battle_pickups_frame(void);                /* battle/src/battle_main.c */
void stunt_records_settle(void);                /* battle/src/battle_hud2.c: NEW (online), the stunt HUD's record writes in the sim */
void race_drone_catchup(void);
void update_game_data(void);
void scene_node_pose_set(s16 node, const f32 *pos, const f32 *mat);
void pp_car_effect_entities_update(void);
void pp_blast_effect_spawn(const void *src, s32 attach, f32 level, s32 cue);
void car_sounds_stop(Car *car);
u32 snd_play(u32 index, u32 other, u32 value, u8 mode);
s32 voice_play_3d(const f32 *pos, u32 a1, f32 volume, f32 a3, f32 x, f32 y, u32 index, u32 other, u32 value, u8 mode);
void pp_stunt_abort(s32 idx);
void view_vec_clear(s16 view);
void pp_car_effects_update(s16 player);
void pp_race_car_object_hit_test(s16 player);
void tex_anim_update(void);
void pp_race_hud_and_hint_update(void);

void race_frame_players(void)
{
    s32 i;

    update_game_data();
    if (game_mode == 2 && num_humans >= 2) {
        for (i = 1; i < num_humans; i++) {
            CarData *rec = &ARRAY_AT(game_car, i);

            scene_node_pose_set(rec->pose_node, rec->pos, &rec->dr_uvs_tilt_00);
        }
    }
    CheckCameraView();
}

/* a replay is playing on the car's slot: its bind holds a stream record whose mode byte is not negative */
static int replay_playing(s32 slot)
{
    PakEntrySlot *bind = ARRAY_AT(ghost_binds, slot).slot;

    return bind != NULL && ghost_header(ghost_entry(bind))->loaded >= 0;
}

void race_frame_update(void)
{
    s32 mode;
    s32 i;

    race_frame_players();
    mode = game_mode;
    if (mode == 4) {
        race_stunt_frame();
        stunt_records_settle();   /* online only: the HUD's display fields of the score records (battle_hud2.c) */
    } else if (mode == 6) {
        battle_frame();
        battle_pickups_frame();
    } else {
        if (mode == 5)
            race_route_progress();
        else
            race_drone_catchup();
        race_check_checkpoints();
    }
    pp_car_effect_entities_update();
    race_frame_human_visibility();

    for (i = 0; i < num_cars; i++) {
        Car *car = &ARRAY_AT(cars, i);
        CarData *rec = &ARRAY_AT(game_car, i);
        s16 slot = car->slot;

        if (rec->respawn_event < 0) {
            /* re-placed this frame */
            s32 view = rec->view_slot;
            s32 quiet_mode;

            if (!(gstate & 8)) {
                if (slot < num_humans)
                    ARRAY_AT(players, slot).count = (u16)(ARRAY_AT(players, slot).count + 1);   /* resets counter */
            }
            if (view >= 0) {
                View *cam = &ARRAY_AT(views, view);
                s8 prev = rec->render_state;
                f32 x = cam->eye[0], y = cam->eye[1], z = cam->eye[2];

                rec->render_state = 4;
                rec->saved_render_state = prev;
                cam->eye_smoothed[0] = x;
                cam->eye_smoothed[1] = y;
                cam->eye_smoothed[2] = z;
            }
            pp_blast_effect_spawn(&slot, 1, 1.0f, 0);
            car_sounds_stop(car);
            if (car->kind == 2) {
                int quiet = 0;

                quiet_mode = game_mode;
                if (quiet_mode == 2 && replay_playing(car->slot))
                    quiet = 1;
                if (!quiet && sfx_enable.enabled != 0) {
                    if (race_car_sounds_own(car->slot))
                        snd_play(0x2D, (u32)(s32)car->slot, 1, 1);
                    else   /* NEW (online): another player's crash sounds where it is, as a drone's (race_seats.h) */
                        voice_play_3d(car->RWR, 0, 400.0f, 0.0f, 1.0f, 0.0f, 0x2D, (u32)(s32)car->slot, 0, 0x80);
                    quiet_mode = game_mode;
                }
            } else {
                s32 sl = car->slot;

                if (sfx_enable.enabled != 0)
                    /* the second operand is an int the callee never reads; the arguments 3 to 6 are floats */
                    voice_play_3d(car->RWR, 0, 400.0f, 0.0f, 1.0f, 0.0f, 0x2D, (u32)sl, 0, 0x80);
                quiet_mode = game_mode;
            }
            if (quiet_mode == 4)
                pp_stunt_abort((s32)slot);
            rec->respawn_event = 0;
        } else if (rec->respawn_event > 0) {
            s32 view = rec->view_slot;

            ARRAY_AT(carflags, slot).flags &= ~0x20u;
            if (view >= 0) {
                rec->render_state = rec->saved_render_state;
                view_vec_clear((s16)view);
            }
            rec->respawn_event = 0;
        }
        pp_car_effects_update(slot);
        {
            u32 kind = ARRAY_AT(slots, slot).kind;

            if (kind == 0 || kind == 6) {
                if (game_mode != 2 || slot == 0)
                    pp_race_car_object_hit_test(slot);
            }
        }
    }
    tex_anim_update();
    race_car_reset_check();
    if (no_hud == 0)
        pp_race_hud_and_hint_update();
}
