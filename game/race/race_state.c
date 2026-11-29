/*
 * race_state — the race phase of the game state machine.
 *
 * race_state_update advances the requested state (gstate_next; the
 * state switch applies it to gstate) and calls the per-frame
 * race update. The state bits, first match wins: 0x00040000 set-up begin;
 * 0x00080000 set-up; 0x00200000 pre-GO grid and countdown; 0x00100000 GO (sets the
 * deadline, requests racing); 0x00400000 racing (checkpoints and end checks);
 * 0x01000000 results; 0x02000000 and 0x00800000 call their own routines. Every
 * viewport is updated in states with 0x00600000 set. snd_master_volume_queue is given 3.0 as
 * its amount because f22 still holds the 3.0 loaded for the every-three-seconds
 * test (the music fade time).
 *
 * ROM: 0x800FBF88 (2672 bytes)
 * Native: the state words are gstate and gstate_next (gstate_latch the word set at the set-up begin), the cars cars[] (Car) and game_car[] (CarData),
 * the local players players[] (their first byte, raw_0, is the car slot), the stunt and battle rules stunt_rules / battle_rules (battle_kill_rules
 * the kill limit), the team tables team_table / team_kills, the replay test the ghost chain of ghost_binds[]. The converted callees are called
 * directly, including ghost_race_setup, race_countdown, race_go_reset, race_time_limit, bv_deadline_set (the frame deadline) and
 * init_state_begin (on the profile chain of the current player).
 *
 */
#include "native/array_bounds.h"
#include "native/ghost.h"
#include "native/profile_types.h"
#include "race/match_start.h"

void race_state_update(void);
void race_frame_update(void);
void race_frame_players(void);
void race_hud_release(void);
void music_start_selected(s32 mode);
void pp_pak_note_scan(u32 a0, u32 a1);
void camera_race_setup(void);
void tex_anim_update(void);
void pp_race_car_object_hit_test(s16 player);
void pp_race_clock_preset(s32 t);
void pp_countdown_player_noop(void);
s32 race_car_tracked(s32 slot);
s32 pp_race_all_finished_check(void);
void pp_results_sort(void);
void snd_listeners_free(void);
void pp_players_frame_update(void);
void pp_car_effects_update(s16 player);
void car_sound_reset(s16 arg0);
void pp_snd_master_volume_queue(f32 blend, f32 amount, s32 first, s32 second);
void view_fog_update(s32 index, const f32 *pos);
void controller_and_player_input_clear(void);
void race_slot_configs_assign(void);
s32 pp_race_prepare_step(s32 arg0, s32 arg1);
void pp_finish_state_alt(void);
void pp_results_screen_step(void);
s32 sfx_play(s32 arg0, s32 arg1, s32 arg2, u8 arg3);

void bv_deadline_set(f32 secs);          /* boot/boot_vi.c: the frame deadline (viScheduleTick) */
s32 viDeadlinePassed(void);   /* boot/boot_vi.c */
void ghost_race_setup(void);        /* frontend/fe10_ptpak.c */
void init_state_begin(void);   /* modes/init_state_begin.c: the set-up begin on the current player's profile chain */
void race_countdown(void);
void race_go_reset(void);
f32 race_time_limit(void);

static void deadline(f32 s) { bv_deadline_set(s); }
static s32 deadline_passed(void) { return viDeadlinePassed(); }
/* the ROM sets a0 = 0, a1 = 1 before the call; the wrapper passes both through
 * to the pak note scan, which branches on a1 */
static void ping(void) { pp_pak_note_scan(0, 1); }
static void over(void) { race_over.flag = 1; over2 = 1; }
static void sfx(s32 id, s32 b) { sfx_play(id, 0, b, 0); }
static void end_race(void)
{
    ghost_race_setup();
    race_hud_release();
}
static void music_fade(void)     /* the ROM wrapper (s1 1, s2 0, f20 0.0, f22 3.0) */
{
    pp_snd_master_volume_queue(0.0f, 3.0f, 1, 0);
}

/* a replay is playing on the slot: its bind holds a stream record whose mode byte is not negative */
static int replay_playing(s32 slot)
{
    PakEntrySlot *bind = ARRAY_AT(ghost_binds, slot).slot;

    return bind != NULL && ghost_header(ghost_entry(bind))->loaded >= 0;
}

static void pre_go(void)
{
    if (no_hud != 0) return;
    camera_race_setup();
    race_frame_players();
    tex_anim_update();
    pp_race_car_object_hit_test(ARRAY_AT(cars, 0).slot);
    if (first != 0) {
        deadline(3.5f);
        pp_race_clock_preset(pp_f2i_s32(3.5f * ticks_per_sec));
        first = 0;
    }
    race_countdown();
    pp_countdown_player_noop();
    ping();
}

static void go(void)
{
    s32 m = game_mode;
    if (m == 1) deadline(1800.0f);
    else if (m == 4) deadline(stunt_rules.win_type == 0 ? (f32)(stunt_rules.time_limit_minutes * 60) : 600.0f);
    else if (m == 5) deadline(300.0f);
    else if (m == 6) deadline(battle_rules.win_type == 1 ? (f32)(battle_rules.time_limit_minutes * 60) : 1200.0f);
    else deadline(race_time_limit());
    sfx(0x4E, 1);
    music_start_selected(0);
    race_go_reset();
    gstate_next = 0x400000u;                                 /* GO */
    lastping = race_clock;
}

/* race over (race_over set): wait for the finishers, then end */
static void over_wait(void)
{
    s32 ok = 1;
    s32 i;
    for (i = 0; i < num_humans; i++)
        if (elimination_rule == 0 && race_car_tracked((s32)(s16)i) == 0) ok = 0;
    if (pp_race_all_finished_check() != 0 && ok) {
        if (game_mode == 4) pp_results_sort();
        gstate_next = 0x1000000u;
        end_race();
    }
    if (deadline_passed() == 0) {
        s32 m = game_mode;
        if (m != 4 && m != 5 && m != 6) { race_over.flag = 0; over2 = 0; }
    }
}

static void stunt_end(void)
{
    switch (stunt_rules.win_type) {
    case 0:
        if (deadline_passed()) over();
        break;
    case 1: {
        s32 n = num_humans, lim = stunt_rules.score_limit;
        s32 i;
        for (i = 0; i < n; i++)
            if (ARRAY_AT(stunt_scores, i).key >= lim) over();
        break;
    }
    case 2: {
        s32 n = num_humans, lim = stunt_count_limit, cnt = 0;
        s32 i;
        for (i = 0; i < n; i++) {
            CarData *rec = &ARRAY_AT(game_car, i);
            /* a record with no player input reads as zero */
            u16 count = rec->pl_input != NULL ? rec->pl_input->count : 0;
            if (count >= lim) { rec->pl_excluded = 1; cnt++; }
        }
        if (cnt == n) over();
        break;
    }
    }
}

static void battle_end(void)
{
    s32 b = battle_rules.win_type;
    s32 i;
    if (b != 0) {
        if (b == 1 && deadline_passed()) {
            pp_results_sort();
            over();
        }
        return;
    }
    for (i = 0; i < 4; i++) ARRAY_AT(team_kills, i).kills = 0;
    for (i = 0; i < num_humans; i++) {
        team_kills_t *t = &ARRAY_AT(team_kills, (s32)ARRAY_AT(team_table, i));
        t->kills = (s8)(t->kills + ARRAY_AT(game_car, i).pl_kills);
    }
    for (i = 0; i < 4; i++) {
        team_kills_t *t = &ARRAY_AT(team_kills, i);
        if (battle_state.match_point_sfx_played == 0 && battle_kill_rules.kill_limit == t->kills + 1) {
            battle_state.match_point_sfx_played = 1;
            sfx(2, 2);
        }
        if (!(t->kills < battle_kill_rules.kill_limit)) {
            pp_results_sort();
            over();
        }
    }
}

static void lap_end(void)          /* modes 0, 1, 3: the local players' laps */
{
    s32 n = num_humans;
    s32 i;
    s32 team;
    for (i = 0; i < n; i++)
        if (ARRAY_AT(game_car, ARRAY_AT(players, i).car_slot).place_locked == 0) return;
    race_state.local_finished_all_laps = 0;
    team = total_laps;
    for (i = 0; i < n; i++)
        if (team == ARRAY_AT(cars, i).laps) race_state.local_finished_all_laps = 1;
    /* the ROM tests the race_over value it loaded before the mode switch (0 on this path) */
    if (elimination_rule != 0) elimination_timer.elapsed = 0.0f;
    race_over.flag = 1;
    pp_results_sort();
    music_fade();
}

static void other_end(void)        /* any other mode: the deadline ends the race */
{
    s32 n;
    s32 team;
    s32 i;
    if (!deadline_passed()) return;
    if (race_over.flag == 0) {
        race_over.flag = 1;
        pp_results_sort();
        music_fade();
    }
    n = num_humans;
    team = total_laps;
    for (i = 0; i < n; i++) {
        u32 slot = ARRAY_AT(players, i).car_slot;
        int quiet = 0;
        if (team == ARRAY_AT(cars, slot).laps) continue;
        if (game_mode == 2 && replay_playing((s32)slot)) quiet = 1;
        if (!quiet) sfx(0x16, 1);
        over2 = 1;
        break;
    }
}

static void racing(void)
{
    s32 m;
    if (lastping + 3.0f < race_clock) {
        ping();
        lastping = race_clock;
    }
    race_frame_update();
    pp_countdown_player_noop();
    if (gRaceControlByte != 0) {
        pp_results_sort();
        gstate_next = 0x1000000u;
        end_race();
        return;
    }
    if (race_over.flag != 0) { over_wait(); return; }
    m = game_mode;
    if (m == 4) stunt_end();
    else if (m == 6) battle_end();
    else if (m == 0 || m == 1 || m == 3) lap_end();
    else other_end();
}

static void results_begin(void)
{
    s32 i;
    for (i = 0; i < num_cars; i++) {
        CarData *rec = &ARRAY_AT(game_car, i);
        car_sound_reset(ARRAY_AT(cars, i).slot);
        rec->flags = rec->flags & ~8u;
        pp_car_effects_update(rec->pl_car);
    }
    pp_players_frame_update();
    snd_listeners_free();
    deadline(4.0f);
    gstate_next = 0x2000000u;
}

void race_state_update(void)
{
    u32 v = gstate;
    if (v & 0x40000u) {
        gstate_latch = 1;
        match_race_load_apply();   /* NEW: an online match's seed (race/match_start.h); nothing without one */
        init_state_begin();
        race_slot_configs_assign();
        catchup_mode = catchup_setting.catchup_mode;
        gstate_next = 0x80000u;
    }
    if ((v & 0x40000u) || (v & 0x80000u)) {   /* the set-up begin continues into the set-up step */
        if (pp_race_prepare_step(1, 0) != 0) {
            first = 1;
            gstate_next = 0x200000u;
            controller_and_player_input_clear();
            pre_go();
        } else {
            ping();
        }
    } else if (v & 0x200000u) pre_go();
    else if (v & 0x100000u) go();
    else if (v & 0x400000u) racing();
    else if (v & 0x1000000u) results_begin();
    else if (v & 0x2000000u) pp_results_screen_step();
    else if (v & 0x800000u) pp_finish_state_alt();

    if (gstate & 0x600000u) {
        s32 i;
        for (i = 0; i < nplayers; i++)
            view_fog_update(i, ARRAY_AT(views, i).eye);
    }
}
