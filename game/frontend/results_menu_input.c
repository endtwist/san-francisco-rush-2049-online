/*
 * results_menu_input — handles the pad on the results menu.
 *
 * On A or B (any_edge bits 0 and 1) it consumes the press and acts on the selected row (results_menu.selected): row 0 switches the menu boxes to mode
 * 2, row 1 closes the menu and (outside game mode 2) tears the race down, rows 2 to 6 post sound command 1, release the race data for a restart
 * (track_data_release, effect_node_free, poly_pool_reset, split_views_setup_2p_narrow, RemoveBlit) and latch the game state of the row. Up and down
 * (any_repeat bits 10 and 11) move the selection over the enabled rows with the cursor sound (menu_input_sound_updown).
 *
 * ROM: 0x800F87A0 (968 bytes)
 */
#include "native/types.h"
#include "native/mutexes.h"
void RemoveBlit(Blit *blit);
void track_data_release(s32 arg0);
void effect_node_free(EffectNode *node, s32 unlink);
s32 split_views_setup_2p_narrow(s32 players);
void race_teardown(void);
SndCmdSlot *snd_cmd_alloc(void);
void results_menu_close(void);
void pp_poly_pool_reset(void);
void menu_input_sound_updown(s32 arg0);
void pp_menu_input_sound_play(s32 arg0);
void pp_results_menu_boxes_set(s32 mode);
s32 pp_results_menu_row_enabled(s32 row);

/* the game state latched by each of the rows 2 to 6 */
static const u32 restart_latch[5] = { 64, 128, 256, 16384, 16 };

/* posts a command block of the given kind to the sound thread's queue */
static void post_sound_command(u8 kind)
{
    SndCmdSlot *msg;

    snd_mutex_take();
    msg = snd_cmd_alloc();
    if (msg != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
        msg->kind = kind;
    snd_mutex_release();
    snd_cmd_send(msg);
}

/* leaves the results for a new race: drops the track data and the effect nodes, resets the polygon pool and the split screen */
static void release_race_for_restart(void)
{
    track_data_release((s32)track_index);
    while (freelist != 0) {
        effect_node_free(freelist, 1);
    }
    pp_poly_pool_reset();
    nplayers = 1;
    split_views_setup_2p_narrow(1);
    if (players_hud_blit != NULL) {
        RemoveBlit(players_hud_blit);
        players_hud_blit = NULL;
    }
}

void pp_results_menu_input(void)
{
    s32 buttons;

    buttons = any_edge;
    if (buttons & 3) {
        pp_menu_input_sound_play(buttons);
        switch (results_menu.selected) {
        case 0:
            pp_results_menu_boxes_set(2);
            break;
        case 1:
            if (game_mode == 2) {
                post_sound_command(1);
                release_race_for_restart();
                results_menu_close();
                gstate_latch = 262144;
                gstate_next = 4;
            } else {
                results_menu_close();
                no_hud = 1;
                post_sound_command(7);
                race_teardown();
            }
            break;
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
            post_sound_command(1);
            release_race_for_restart();
            gstate_latch = restart_latch[results_menu.selected - 2];
            results_menu_close();
            gstate_next = 4;
            break;
        }
    } else {
        buttons = any_repeat;
        if (buttons & 1024) {
            menu_input_sound_updown(buttons);
            do {
                results_menu.selected = results_menu.selected - 1;
                if (results_menu.selected < 0) {
                    results_menu.selected = 6;
                }
            } while (pp_results_menu_row_enabled(results_menu.selected) == 0);
        } else if (buttons & 2048) {
            menu_input_sound_updown(buttons);
            do {
                results_menu.selected = results_menu.selected + 1;
                if (results_menu.selected >= 7) {
                    results_menu.selected = 0;
                }
            } while (pp_results_menu_row_enabled(results_menu.selected) == 0);
        }
    }
}
