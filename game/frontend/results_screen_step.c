/*
 * results_screen_step — per-frame step of the post-race screens.
 *
 * On the first frame (results.started == 0) it runs results_flow_update, pak_note_scan(1, 0) and visual_objects_update. With the abort flag set it
 * goes to mode 0. Otherwise it switches on results_screen_mode: 1 runs unlocks_msg_update; 2 waits for A, B or the deadline (viDeadlinePassed) and
 * goes to mode 3; 3 runs GetHighScoreName for each player entering a name and, when all are done, compresses the ghost to save (game mode 2) and goes
 * to mode 4 or 5; 4 runs ghost_save_update; 5 switches the record table with left and right and leaves on A, B or the deadline.
 *
 * ROM: 0x800F64D4 (976 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"
#include "native/array_bounds.h"
#include "native/n64_stage.h"
#include "frontend/text_native.h"
void bv_deadline_set(f32 secs);   /* boot/boot_vi.c: the frame deadline */
s32 viDeadlinePassed(void);   /* boot/boot_vi.c */
PakEntrySlot *pp_pak_ghost_compress(GhostHeader *arg0, s8 *arg1);
void pp_results_standings_text(void);
void pp_ghost_save_update(void);
void pp_unlocks_msg_update(void);
void pp_results_flow_update(void);
void pp_res_release_by_id(s32 a);
void pp_visual_objects_update(s32 action);
void menu_input_sound_leftright(s32 arg0);
void pp_results_screen_mode_set(s32 mode);
void pp_GetHighScoreName(s32 player);
void pp_menu_input_sound_play(s32 arg0);
void pp_pak_note_scan(u32 a0, u32 a1);
int records_online_postrace_input(void);   /* records_online.c (NEW) */

s32 pak_ghost_save(s32 port, ProfileRef *profile, PakEntrySlot *slot, s32 discard);   /* save/pak_ghost_save.c */

void pp_results_screen_step(void)
{
    s32 i;
    s32 flag;

    if (results.started == 0) {
        pp_results_flow_update();
        pp_pak_note_scan(1, 0);
        pp_visual_objects_update(0);
    }
    if (abort_flag != 0) {
        pp_results_screen_mode_set(0);
        return;
    }
    switch (results_screen_mode) {
    case 1:
        pp_unlocks_msg_update();
        break;
    case 2:
        for (i = 0; i < race_local_humans(); i++) {   /* the players on this machine (race_seats.h) */
            if ((ARRAY_AT(players, i).edge & 3) != 0 || viDeadlinePassed() != 0) {
                pp_menu_input_sound_play(ARRAY_AT(players, i).edge);
                pp_results_screen_mode_set(3);
            }
        }
        break;
    case 3:
        flag = 1;
        for (i = 0; i < race_local_humans(); i++) {
            if (ARRAY_AT(new_aux, i).flag == 1) {
                pp_GetHighScoreName(i);
                flag = 0;
            } else if (ARRAY_AT(results_boxes, i).handle != NULL) {
                ui_box_release(results_boxes[i].handle);
                results_boxes[i].handle = NULL;
            }
        }
        if (flag == 1) {
            if (game_mode == 2 && ghost_save_header != NULL) {
                pp_res_release_by_id(track_index + 139);
                ghost.compressed = pp_pak_ghost_compress(ghost_save_header, (s8 *)&ghost_entry_pages);
                ghost_save_header = NULL;
                if (unlocks.all_unlocked != 0) {
                    pp_results_screen_mode_set(4);
                } else {
                    pak_ghost_save((s32)ghost.save_port, players[0].profile, ghost.compressed, 1);
                    ghost.compressed = NULL;
                    pp_results_screen_mode_set(5);
                }
            } else {
                pp_results_screen_mode_set(5);
            }
        }
        break;
    case 4:
        pp_pak_note_scan(0, 0);
        pp_ghost_save_update();
        break;
    case 5:
        if (records_online_postrace_input()) {   /* NEW: R switches the online board and the pak's table (records_online.c) */
            bv_deadline_set(15.0f);
            break;
        }
        if (game_mode != 2 && (any_edge & 12288) != 0) {
            menu_input_sound_leftright(any_edge);
            if (results.record_kind == 0) {
                results.record_kind = 1;
            } else {
                results.record_kind = 0;
            }
            pp_results_standings_text();
            bv_deadline_set(15.0f);
        } else if ((any_edge & 3) != 0 || viDeadlinePassed() != 0) {
            if (game_mode != 2 && viDeadlinePassed() != 0 && results.record_kind == 0) {
                results.record_kind = 1;
                pp_results_standings_text();
                bv_deadline_set(15.0f);
            } else {
                pp_menu_input_sound_play(any_edge);
                pp_results_screen_mode_set(0);
            }
        }
        break;
    }
}
