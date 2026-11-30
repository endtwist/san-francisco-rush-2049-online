/*
 * race_teardown — end-of-race teardown.
 *
 * Stops the sounds, runs the records screen, resets the car sounds, frees the
 * sound listeners and entities, and requests the next game state.
 *
 * Native: the state is the model's roots (num_cars, cars[].slot, players_hud_blit, freelist, no_hud, nplayers, gstate_next); the sound
 * command node is a SndCmdSlot (as results_menu_input posts it); every callee is a direct call (the front-end screen dispatch is fe_after_title_screen). No session calls the function: its evidence is targeted cases.
 *
 * ROM: 0x800D5A04 (428 bytes)
 */
#include "native/mutexes.h"
#include "native/array_idx.h"
s32 split_views_setup_2p_narrow(s32 players);
SndCmdSlot * snd_cmd_alloc(void);
void race_countdown_numbers_draw(s32 show);
void race_hud_release(void);
void RemoveBlit(Blit *blit);
void pp_players_frame_update(void);
void snd_listeners_free(void);
void effect_node_free(EffectNode *node, s32 unlink);
void pp_poly_pool_reset(void);
void track_data_release(s32 arg0);
s32 split_views_setup_2p_narrow(s32 players);
void pp_playgame_state_change(void);
void controller_and_player_input_clear(void);
void car_sound_reset(s16 arg0);
void RemoveBlit(Blit *blit);

void race_teardown(void);
void ghost_race_setup(void);   /* frontend/fe10_ptpak.c: ghost_race_setup */
void fe_after_title_screen(void);   /* boot/boot_frontend.c: the screen after the title (front-end state 4) */

/* the sound command of the end of a race: kind 7 (as post_sound_command of results_menu_input) */
static void post_sound_command(u8 kind)
{
    SndCmdSlot *msg;

    mutex_take(MUTEX_SOUND);
    msg = snd_cmd_alloc();
    if (msg != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
        msg->kind = kind;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(msg);
}

void race_teardown(void)
{
    s16 i;

    race_countdown_numbers_draw(0);
    race_hud_release();
    if (players_hud_blit != NULL) {
        RemoveBlit(players_hud_blit);
        players_hud_blit = NULL;
    }
    for (i = 0; i < num_cars; i++)
        car_sound_reset(cars[ARRAY_IDX(i, 9)].slot);
    pp_players_frame_update();
    snd_listeners_free();
    while (freelist != NULL)
        effect_node_free(freelist, 1);
    pp_poly_pool_reset();
    post_sound_command(7);
    if (no_hud) {
        gstate_next = 262144;
    } else {
        ghost_race_setup();
        track_data_release((s32)track_index);
        nplayers = 1;
        split_views_setup_2p_narrow(1);
        gstate_next = 4;
        pp_playgame_state_change();
        fe_after_title_screen();
    }
    controller_and_player_input_clear();
}
