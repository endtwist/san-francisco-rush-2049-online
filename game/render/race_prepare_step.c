/*
 * race_prepare_step — race start step: sets up the race and starts the countdown.
 *
 * Called with arg1 != 0 it only clears the start latch (race_prepare_latch) and returns 0. On the first call (latch clear) it begins state init
 * and, when debug_flags bit 25 marks a restart, resets each player's race records, rebuilds the two order tables (rr_list and ai_list), resets view
 * tables and the race cars, calls race_hud_and_hint_update and returns 1. Otherwise it resets the viewport, HUD and lap state, then sets one
 * full-screen view per player (split_views_setup_2p_narrow, 1 view in mode 2), loads the track state through race_load_venue (returns 0 while it is
 * not ready), sets fog per view, resets the cars, music and HUD, and for modes 6 and 4 clears the extra battle and stunt state. Returns 1 when the
 * step completed. The name is wrong: it flushes no display list.
 *
 * rr_count is the word whose upper half is the original's halfword count (as in munge_gLink_data); the player records are players[] with the car slot
 * as their first byte (raw_0); the fog colours are the rows of battle_state.fog indexed by the track slot old_trans_flag; the field of view scale is
 * fov_and_search_clock.fov (the float of the record one past the last car); the battle and stunt state of modes 6 and 4 are the named blocks cleared
 * below with memset. The two queue operations to the sound thread are platform calls.
 *
 * ROM: 0x800FB2C8 (2356 bytes)
 *
 */
#include "native/types.h"
#include "native/mutexes.h"
#include "native/array_bounds.h"
#include "race/native_bound.h"
#include "native/profile_types.h"
#include "native/profile_view.h"
#include "race/race_seats.h"
void scene_view_nodes_reset(void);   /* render/scene_node_create.c: the view's nodes (render/scene_native.h) */

SndCmdSlot * snd_cmd_alloc(void);
void pp_init_state_begin(const ProfileOwner *owner);
void race_load_slots_reset(void);
void race_load_ghosts(void);
void race_init(void);
void battle_player_reset(s32 player);
void battle_init(void);   /* battle/src/battle_core.c */
void race_car_reset(s32 action, s32 index);
s32 race_load_venue(s32 idx, s32 async, s32 quiet);
void pp_sfx_flag_set_effects_volume(s32 flag);
void car_model_appearance_set(s16 player, u8 mode, s32 apply);
void race_slot_configs_assign(void);
void view_float_tables_reset(void);
void pp_race_hud_and_hint_update(void);
void viewport_fullscreen_set(void);
void hud_obj_pool_init(void);
void pp_munge_gLink_data(void);
void race_lap_state_reset(void);
s32 split_views_setup_2p_narrow(s32 players);
void pp_tex_anim_init(void);
void view_fog_set(s16 near_clip, s16 far_clip, s8 red, s8 green, u8 blue, u8 alpha, s32 view);
void view_fog_update(s32 index, const f32 *pos);
void car_models_quads_create(void);
void init_view(void);
void controller_and_player_input_clear(void);
void snd_listeners_init(void);

#define LATCH race_prepare_latch         /* the first call of the step has run */
#define FIELD_OF_VIEW fov_and_search_clock.fov
#define RESTART 0x02000000u        /* gstate bit 25: first frame of a restart */
#define DEMO 8u                    /* gstate bit 3 */

/* rr_count is a s16 count in the game, the model keeps the word as s32: the s16 is its upper half (big-endian word). */
static s16 hi16_get(s32 word)
{
    return (s16)((u32)word >> 16);
}

static void hi16_set(s32 *word, s16 v)
{
    *word = (s32)(((u32)*word & 0xFFFFu) | ((u32)(u16)v << 16));
}

/* appends car to the round-robin list and to the list of the drones */
static void order_push(s32 car)
{
    s16 n = hi16_get(rr_count);
    s16 a;

    rr_list[nb_idx(n, RACE_SEATS)] = (s16)car;
    a = ai_count;
    hi16_set(&rr_count, (s16)(n + 1));
    ai_list[nb_idx(a, RACE_SEATS)].car_index = (s16)car;
    ai_count = (s16)(a + 1);
}

/* posts a command block of the given kind to the sound thread's queue */
static void post_status(u8 kind)
{
    SndCmdSlot *msg;

    mutex_take(MUTEX_SOUND);
    msg = snd_cmd_alloc();
    if (msg != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
        msg->kind = kind;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(msg);
}

s32 pp_race_prepare_step(s32 arg0, s32 arg1)
{
    s32 i;

    if (arg1 != 0) {
        LATCH = 0;
        return 0;
    }
    if (LATCH == 0) {
        u32 state;

        LATCH = 1;
        {
            const ProfileOwner *owner = current_player < 4 ? profile_owner_of(players[current_player].profile) : NULL;   /* the player's profile chain */

            pp_init_state_begin(owner);
            if (owner != NULL)
                profile_owner_release(owner);
        }
        state = gstate;
        pp_sfx_flag_set_effects_volume((state & DEMO) ? 0 : (state & RESTART) == 0);
        state = gstate;
        if (state & RESTART) {
            /* first frame of a restart: rebuild the records and the order tables, reset the cars */
            s16 first;

            ai_count = 0;
            first = ai_count;
            hi16_set(&rr_count, first);
            local_player_count = first;
            for (i = 0; i < num_humans; i++) {
                s32 slot = players[nb_idx(i, RACE_SEATS)].car_slot;
                Car *car = &cars[nb_idx(slot, RACE_SEATS)];
                CarData *data = &ARRAY_AT(game_car, slot);

                slots[nb_idx(slot, RACE_SEATS)].kind = (u8)(ARRAY_AT(slots, slot).kind - 6);
                data->pl_excluded = 0;
                data->place_locked = 0;
                data->pl_input = NULL;
                car->kind = 1;
                car->s7CA = 1;
                car->autotrans = 1;
                car->flags = 0;
                data->flags = 0;
                car_model_appearance_set((s16)slot, car->car_type, 1);
                order_push(i);
            }
            for (; i < num_cars; i++) {
                Car *car = &cars[nb_idx(i, RACE_SEATS)];
                CarData *data = &game_car[i];

                data->pl_excluded = 0;
                data->place_locked = 0;
                data->flags = 0;
                car->flags = 0;
                car_model_appearance_set((s16)i, car->car_type, 1);
                order_push(i);
            }
            ai_sched_row = ai_count;
            track_state_block.sched_row = ai_sched_row;
            ai_sched_col = -1;
            track_state_block.ai_cursor = 0;
            race_slot_configs_assign();
            race_over_b = 0;
            laps_left = (s8)total_laps;
            view_float_tables_reset();
            race_over.flag = 0;
            gRaceControlByte = 0;
            force_scale = force_scale_restart;
            for (i = 0; i < num_cars; i++)
                race_car_reset(0, cars[nb_idx(i, RACE_SEATS)].slot);
            pp_race_hud_and_hint_update();
            LATCH = 0;
            return 1;
        }
        FIELD_OF_VIEW = 90.0f;
        if ((state & DEMO) == 0)
            post_status(1);
        if (no_hud != 0) {
            scene_node_count = 0;
            scene_misc_state.bbox_slot_count = 0;
            ui_sprite_list.sprite_count = 0;
            xform_count = 0;
            prim_pool.count = 0;
            scene.root = -1;
            scene_view_nodes_reset();
            viewport_fullscreen_set();
            scene_scale.view_scale = 1.0f;
            viewport_lights_layout = 0;
            viewport_ptr = &default_view;
            hud_obj_pool_init();
        } else if ((gstate & DEMO) == 0) {
            race_load_slots_reset();
        }
        pp_munge_gLink_data();
        race_load_ghosts();
        race_lap_state_reset();
    }
    /* countdown start */
    if (old_trans_flag < 0x13)
        old_trans_flag = track_index;
    if ((gstate & DEMO) == 0) {
        FIELD_OF_VIEW = 90.0f;
        viewport_fullscreen_set();
        nplayers = (game_mode == 2) ? 1 : race_local_views(num_humans);   /* the views on this machine: remote humans have none (race_seats.h) */
        split_views_setup_2p_narrow((s32)nplayers);
        if (race_view_seat() >= 0)   /* the view seat (race_seats.h): this machine watches its own player's car */
            for (i = 0; i < nplayers; i++)
                views[nb_idx(i, 4)].player = (s8)race_view_car(i);
    }
    if (no_hud != 0) {
        repeat[4].buttons &= 0x00FFFFFFu;
        (void)race_load_venue(track_index, 0, 1);
    } else if (race_load_venue(track_index, 1, 0) == 0) {
        return 0;
    }
    pp_tex_anim_init();
    no_hud = 0;
    for (i = 0; i < nplayers; i++) {
        FogColor *fog = &ARRAY_AT(battle_state.fog, old_trans_flag);

        view_fog_set(1000, 999, fog->r, fog->g, fog->b, 0xFF, i);
        view_fog_update(i, views[nb_idx(i, 4)].eye);
    }
    if ((gstate & DEMO) == 0)
        post_status(7);
    race_over_b = 0;
    laps_left = (s8)total_laps;
    race_init();
    for (i = 0; i < race_car_slots(); i++)
        car_appearance_applied[i] = 0;
    view_float_tables_reset();
    race_over.flag = 0;
    gRaceControlByte = 0;
    over2 = 0;
    force_scale = ARRAY_AT(force_scale_by_difficulty, ai_settings.difficulty) * force_scale_difficulty_unit;
    for (i = 0; i < num_cars; i++) {
        s16 slot = cars[nb_idx(i, RACE_SEATS)].slot;
        u8 kind = ARRAY_AT(slots, slot).kind;

        if (kind == 0 || kind == 6)
            race_car_reset(0, slot);
    }
    car_models_quads_create();
    init_view();
    if (arg0 != 0)
        pp_race_hud_and_hint_update();
    for (i = 0; i < num_humans; i++) {
        players[nb_idx(i, RACE_SEATS)].count = 0;
        game_car[i].pl_health = 800;
        game_car[i].pl_kills = 0;
        game_car[i].pl_refire_time = 0.0f;
        if (game_mode == 6)
            battle_player_reset((s16)i);
        battle_state.match_point_sfx_played = 0;
    }
    if ((gstate & DEMO) == 0)
        controller_and_player_input_clear();
    snd_listeners_init();
    if (game_mode == 6) {
        memset(score_grid, 0, sizeof score_grid);
        memset(team_kills, 0, sizeof team_kills);
        battle_init();
    }
    if (game_mode == 4) {
        memset(stunt_scores, 0, sizeof stunt_scores);
        for (i = 0; i < 4; i++) {
            memset(&stunt_tricks[i], 0, sizeof stunt_tricks[i]);
            stunt_tricks[i].flags |= 0x15000000;
        }
        ltimer = 0.0f;
        roundover = 0;
    }
    if ((gstate & DEMO) == 0)
        rumble.enabled = 1;
    mirror_a = (s8)cheats.track_orientation_value;
    LATCH = 0;
    return 1;
}
