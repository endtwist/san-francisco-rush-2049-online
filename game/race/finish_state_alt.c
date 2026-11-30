/*
 * finish_state_alt — one frame of the post-race results screen.
 *
 * Called by the race state handler while game state bit 0x00800000 is set. On the first
 * frame (byte results_menu_state == 0) it shows the results menu boxes, selects the first
 * enabled results menu row (0..6, kept in results_menu), creates the menu's blit and
 * sets the byte to 1. Every frame it runs blink_resurrecting_cars. Then, when
 * abort_flag is set, it leaves the screen: it releases the track data, the effect
 * nodes and the polygon pool, removes the blit, clears the screen, sends the sound
 * and audio queue messages, sets gstate_latch to 1 and requests game state 4 in
 * gstate_next. Otherwise, in results mode 1 (word results_menu) it runs
 * results_menu_input, and in mode 2 it reselects the resource type and redraws
 * the boxes when a pad edge bit (any_edge & 7) is set.
 *
 * ROM: 0x800F8B70 (556 bytes)
 * Native: the results menu, the blit handles and the queue are the native globals; the effect nodes are the typed freelist.
 */
#include "native/mutexes.h"
void RemoveBlit(Blit *blit);
s32 split_views_setup_2p_narrow(s32 players);
void pp_results_menu_boxes_set(s32 mode);
void blink_resurrecting_cars(void);
SndCmdSlot * snd_cmd_alloc(void);
void track_data_release(s32 arg0);
void effect_node_free(EffectNode *node, s32 unlink);
void pp_poly_pool_reset(void);
s32 split_views_setup_2p_narrow(s32 players);
void RemoveBlit(Blit *blit);
void gfx_fill_screen(u16 color);
void results_menu_close(void);
void pp_results_menu_input(void);
void pp_menu_input_sound_play(s32 arg0);
s32 pp_results_menu_row_enabled(s32 row);

Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);   /* hud/NewMultiBlit.c */
void pp_finish_state_alt(void);

void pp_finish_state_alt(void)
{
    if (results_menu_state.shown == 0) {
        pp_results_menu_boxes_set(1);
        results_menu.selected = 0;
        if (pp_results_menu_row_enabled(0) == 0) {
            for (;;) {
                s32 i = results_menu.selected + 1;

                results_menu.selected = i;
                if (i >= 7) {
                    results_menu.selected = 0;
                    break;
                }
                if (pp_results_menu_row_enabled(i) != 0)
                    break;
            }
        }
        results_menu_state.handle = pp_NewMultiBlit(0, 0, &results_menu_blit, 1);
        results_menu_state.shown = 1;
    }
    blink_resurrecting_cars();
    if (abort_flag != 0) {
        SndCmdSlot *msg;

        mutex_take(MUTEX_SOUND);
        msg = snd_cmd_alloc();
        if (msg != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
            msg->kind = 1;
        mutex_give(MUTEX_SOUND);
        snd_cmd_send(msg);
        track_data_release((s32)track_index);
        while (freelist != NULL)
            effect_node_free(freelist, 1);
        pp_poly_pool_reset();
        nplayers = 1;
        split_views_setup_2p_narrow(1);
        if (players_hud_blit != NULL) {
            RemoveBlit(players_hud_blit);
            players_hud_blit = NULL;
        }
        gfx_fill_screen(1);
        gstate_latch = 1;
        results_menu_close();
        gstate_next = 4;
    } else if (results_menu.mode == 1) {
        pp_results_menu_input();
    } else if (results_menu.mode == 2) {
        if (any_edge & 7) {
            pp_menu_input_sound_play(4);
            pp_results_menu_boxes_set(1);
        }
    }
}
