/*
 * audio_options_input — per-frame input handler of the audio options screen.
 *
 * Reads the new-press word of the pad (any_edge when the debug flags select the combined word, otherwise pad_edge_latched of menu_player). If
 * audio_options.open is 0 it first builds the screen with audio_options_setup. Confirm / back (buttons 1 and 4) plays the confirm sound and
 * sets audio_options.leave_state to 2. Button 2 on row 2 posts a sound command and starts the chosen song. Up and down move
 * audio_options.selected_row (0..3, wrapping) and play the up/down sound. Left and right change the selected row's setting: row 0 options.sfx_volume
 * and row 1 options.music_volume (both 0..10, wrapping), row 2 the song (audio_options.song, 0..13, also stored in audio_options.current_song and
 * options.song, and the song is started), row 3 toggles options.music_mode and posts snd_cmd_music_fade_post. Volume changes go through
 * snd_master_volume_queue.
 *
 * Every frame it then runs audio_options_anim and, in the modes selected by AUDIO_TITLE_MASK, tracks the pad's connected flag in
 * audio_options.controller_flag and calls audio_options_title_box_set when it changes. When abort_flag is set or leave_state is non-zero it calls
 * audio_options_exit and either sets gstate_next (4 for abort, 16 for leave, in the any_edge modes) or calls pp_pause_panel_setup(1).
 *
 * ROM: 0x800D7634 (1804 bytes)
 */
#include "pp_rt.h"
#include "native/types.h"
#include "native/mutexes.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include <string.h>
void pp_audio_options_exit(void);
void pp_audio_options_title_box_set(void);
void audio_options_anim(void);
void menu_input_sound_leftright(s32 arg0);
void menu_input_sound_updown(s32 arg0);
void pp_menu_input_sound_play(s32 arg0);
void pp_audio_options_setup(void);
void music_start_selected(s32 mode);
void pp_sync_entry_register(s32 arg0, s32 arg1);
SndCmdSlot * snd_cmd_alloc(void);
void snd_cmd_music_fade_post(s32 arg0);
void pp_snd_master_volume_queue(f32 blend, f32 amount, s32 first, s32 second);
void pp_pause_panel_setup(s32 kind);

#define AUDIO_DEBUG_MASK 0x7C03FFFEu   /* the debug flag bits that select the any_edge pad word and the exit to the game state */
#define AUDIO_TITLE_MASK 0x7C0000u     /* the debug flag bits of the modes that track the controller flag */

/* Posts a command block with kind 1 to the sound queue under the command lock. */
static void sound_cmd_post_kind1(void)
{
    SndCmdSlot *cmd;
    mutex_take(MUTEX_SOUND);
    cmd = snd_cmd_alloc();
    if (cmd != NULL)   /* NEW (online): a full command pool posts nothing (snd_cmd_send) */
        cmd->kind = 1;
    mutex_give(MUTEX_SOUND);
    snd_cmd_send(cmd);
}

/* Starts the selected song: a sync entry for songs 0 to 11, song 12 is the sync entry 6 with debug flags or the selected music without. */
static void song_start(void)
{
    if (audio_options.song < 12) {
        pp_sync_entry_register(audio_options.song, 1);
    } else if (audio_options.song == 12) {
        if (gstate & AUDIO_DEBUG_MASK)
            pp_sync_entry_register(6, 1);
        else
            music_start_selected(0);
    }
}

void audio_options_input(void)
{
    u32 pad;
    s32 step;
    s32 row;
    s32 song;

    if (gstate & AUDIO_DEBUG_MASK)
        pad = any_edge;
    else
        pad = ARRAY_AT(pad_edge_latched, menu_player);
    if (audio_options.open == 0)
        pp_audio_options_setup();
    if (pad & 5) {
        pp_menu_input_sound_play(pad);
        audio_options.leave_state = 2;
    } else if (pad & 2) {
        if (audio_options.selected_row == 2) {
            sound_cmd_post_kind1();
            pp_snd_master_volume_queue((f32)options.music_volume / 1.0e1f, options_back_amount, 1, 0);
            song_start();
        }
    } else if (pad & 3072) {
        step = (pad & 1024) ? -1 : 1;
        menu_input_sound_updown(pad);
        row = audio_options.selected_row + step;
        audio_options.selected_row = row;
        if (row >= 4) {
            audio_options.selected_row = 0;
            row = 0;
        } else if (row < 0) {
            audio_options.selected_row = 3;
            row = 3;
        }
        if (row == 1 || row == 2) {
            pp_snd_master_volume_queue((f32)options.music_volume / 1.0e1f, options_row_amount, 1, 0);
            song_start();
        }
    } else if (pad & 12288) {
        step = (pad & 4096) ? -1 : 1;
        menu_input_sound_leftright(pad);
        switch (audio_options.selected_row) {
        case 0:
            options.sfx_volume = (s8)(options.sfx_volume + step);
            if (options.sfx_volume >= 11)
                options.sfx_volume = 0;
            else if (options.sfx_volume < 0)
                options.sfx_volume = 10;
            pp_snd_master_volume_queue((f32)options.sfx_volume / 1.0e1f, options_sfx_amount, 0, 1);
            break;
        case 1:
            options.music_volume = (s8)(options.music_volume + step);
            if (options.music_volume >= 11)
                options.music_volume = 0;
            else if (options.music_volume < 0)
                options.music_volume = 10;
            pp_snd_master_volume_queue((f32)options.music_volume / 1.0e1f, options_music_amount, 1, 0);
            break;
        case 2:
            sound_cmd_post_kind1();
            song = audio_options.song + step;
            audio_options.song = song;
            if (song >= 14) {
                audio_options.song = 0;
                song = 0;
            } else if (song < 0) {
                song = 13;
                audio_options.song = 13;
            }
            audio_options.current_song = song;
            options.song = (s8)song;
            pp_snd_master_volume_queue((f32)options.music_volume / 1.0e1f, options_song_amount, 1, 0);
            song_start();
            break;
        case 3:
            options.music_mode = (s8)(options.music_mode == 0);
            snd_cmd_music_fade_post((s32)options.music_mode);
            break;
        }
    }
    audio_options_anim();
    if (gstate & AUDIO_TITLE_MASK) {
        if ((ARRAY_AT(pads, menu_player).connected == 0) != audio_options.controller_flag) {
            audio_options.controller_flag = (s8)(ARRAY_AT(pads, menu_player).connected == 0);
            pp_audio_options_title_box_set();
        }
    }
    if (abort_flag != 0) {
        pp_audio_options_exit();
        if (gstate & AUDIO_DEBUG_MASK) {
            gstate_next = 4;
            return;
        }
        pp_pause_panel_setup(1);
        return;
    }
    if (audio_options.leave_state != 0) {
        pp_audio_options_exit();
        if (gstate & AUDIO_DEBUG_MASK) {
            gstate_next = 16;
            return;
        }
        pp_pause_panel_setup(1);
    }
}
