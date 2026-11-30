/*
 * results_flow_update — runs the post-race flow.
 *
 * Sends sound command 1, queues the music volume when a song is selected, snapshots the unlock arrays (old_unlock_*) and commits the statistics of the
 * game mode (results_stats_commit_by_mode). In circuit mode (game_mode 3) it packs the circuit code from the finishing places and, for a player
 * without a saved profile note, builds the code string (circuit_code_build). Then it recomputes the unlocks (unl_recompute), sets new_flag for each
 * human player whose unlock rows differ from the snapshot, clears new_aux, selects the record group and starts the name entry (name_entry_init) in
 * modes 0, 2 and 3. It ends by choosing the results screen mode with results_screen_mode_set: 1 for new unlocks, 2 for a circuit code, 3 for the
 * high-score entry; otherwise the results boxes are freed.
 *
 * ROM: 0x800F5F90 (1348 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
#include "native/n64_stage.h"
#include "native/mutexes.h"
#include "native/profile_types.h"
#include "native/profile_view.h"
#include "modes/modes.h"
void pp_results_stats_commit_by_mode(void);
void pp_results_screen_mode_set(s32 mode);
void pp_circuit_code_build(u8 *name, const ProfileOwner *owner);   /* save/circuit_code_build.c: name is the code string buffer, owner the profile chain of the current player */

SndCmdSlot *snd_cmd_alloc(void);
void pp_sync_entry_register(s32 arg0, s32 arg1);
void pp_snd_master_volume_queue(f32 blend, f32 amount, s32 first, s32 second);
void pp_circuit_code_pack(u8 *values, f32 time);
void pp_name_entry_init(void);
void controller_and_player_input_clear(void);
void pp_results_boxes_free(void);

_Static_assert(sizeof(UnlockTrackRow) == sizeof(unlock_tracks[0]), "snapshot row of the track unlocks");

/* the unlock rows of player i differ from the snapshot taken before unl_recompute */
static s32 unlocks_differ(s32 i)
{
    return memcmp(&old_unlock_tracks[i], &unlock_tracks[i], sizeof old_unlock_tracks[0]) != 0 ||
           memcmp(&old_unlock_cars[i], &unlock_cars[i], sizeof old_unlock_cars[0]) != 0 ||
           memcmp(&old_unlock_circuits[i], &unlock_circuits[i], sizeof old_unlock_circuits[0]) != 0 ||
           memcmp(&old_unlock_trans[i], &unlock_trans[i], sizeof old_unlock_trans[0]) != 0 ||
           memcmp(&old_unlock_engines[i], &unlock_engines[i], sizeof old_unlock_engines[0]) != 0 ||
           memcmp(&old_unlock_tires[i], &unlock_tires[i], sizeof old_unlock_tires[0]) != 0 ||
           memcmp(&old_unlock_frames[i], &unlock_frames[i], sizeof old_unlock_frames[0]) != 0;
}

void pp_results_flow_update(void)
{
    s32 changed = 0;
    SndCmdSlot *slot;
    s32 i;
    s32 add;

    ghost.compressed = 0;
    snd_mutex_take();
    slot = snd_cmd_alloc();
    if (slot != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
        slot->kind = 1;
    snd_mutex_release();
    snd_cmd_send(slot);
    if (options.song < 13) {
        f32 blend;

        pp_sync_entry_register(5, 1);
        blend = (f32)options.music_volume / 1.0e1f;
        pp_snd_master_volume_queue(blend, music_volume_fade_time, 1, 0);
    }
    memcpy(old_unlock_tracks, unlock_tracks, sizeof old_unlock_tracks);
    memcpy(old_unlock_cars, unlock_cars, sizeof old_unlock_cars);
    memcpy(old_unlock_circuits, unlock_circuits, sizeof old_unlock_circuits);
    memcpy(old_unlock_trans, unlock_trans, sizeof old_unlock_trans);
    memcpy(old_unlock_engines, unlock_engines, sizeof old_unlock_engines);
    memcpy(old_unlock_tires, unlock_tires, sizeof old_unlock_tires);
    memcpy(old_unlock_frames, unlock_frames, sizeof old_unlock_frames);
    pp_results_stats_commit_by_mode();
    results_screen_mode = 0;
    results.started = 1;
    circuit_code.circuit_code_ready = 0;
    if (game_mode == 3) {
        CarData *car = &ARRAY_AT(game_car, current_player);

        if (car->place_locked != 0) {
            u8 places[6];
            s8 keep;
            f32 time = car->fintime;

            for (i = 0; i < 6; i++)
                ARRAY_AT(places, i) = (u8)ARRAY_AT(game_car, i).place;
            keep = circuit.race_index;
            pp_circuit_code_pack(places, time);
            circuit.race_index = keep;
            if (ARRAY_AT(players, current_player).profile->slot->note == NULL) {
                if (circuit.race_index < circuit_race_count - 1) {
                    circuit_code.circuit_code_ready = 1;
                    const ProfileOwner *owner = profile_owner_build(ARRAY_AT(players, current_player).profile);

                    pp_circuit_code_build((u8 *)entry_name, owner);
                    profile_owner_release(owner);
                }
            }
        }
    }
    unl_recompute();
    for (i = 0; i < race_local_humans(); i++) {   /* the players on this machine (race_seats.h): a remote player's unlocks are its own */
        new_flag[ARRAY_IDX(i, 5)].flag = (s8)unlocks_differ(i);
        if (ARRAY_AT(new_flag, i).flag != 0)
            changed = 1;
        new_aux[ARRAY_IDX(i, 4)].flag = 0;
    }
    add = hhigh != 0 ? 6 : 0;
    results_records.records_group = (s16)(add + track_index);
    if (game_mode == 0 || game_mode == 2 || game_mode == 3)
        pp_name_entry_init();
    controller_and_player_input_clear();
    if (changed)
        pp_results_screen_mode_set(1);
    else if (circuit_code.circuit_code_ready != 0)
        pp_results_screen_mode_set(2);
    else if (game_mode == 0 || game_mode == 3 || game_mode == 2)
        pp_results_screen_mode_set(3);
    else
        pp_results_boxes_free();
}
