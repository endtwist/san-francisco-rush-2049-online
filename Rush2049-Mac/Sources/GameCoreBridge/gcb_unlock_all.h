/* gcb_unlock_all.h — optional extra "Unlock all" (NEW, NOT original behaviour, off by default; references/unlocks-and-cheats.md).
 *
 * Header-only, so the app bridge (gcb.c: gcb_set_unlock_all_option) and the headless runner
 * (tools/playable/run --unlock-all) run the same code. The state is read and written through the typed bridge (native/app.h).
 *
 * It uses the game's own mechanism, the one the developer-name backdoor uses (references/unlocks-and-cheats.md: the
 * profile loader 0x800CCEFC sets the CHEATS screen's ALL CARS / ALL TRACKS / ALL PARTS switches). The
 * three switches are the s16 cheat mirrors 0x801164C0 / 0x801164C2 / 0x801164C4 (CHEATS items 14-16),
 * read only by the game's unlock recompute 0x800F2A28 (unl_recompute), which rebuilds every per-player
 * unlock array (tracks, cars, circuits, parts) from the profile and these switches. They live outside
 * the 0x810-byte player profile and are never written to the Controller Pak; the defaults init
 * 0x800DE45C zeroes them.
 *
 * What it does, from the game-loop entry 0x800FD464 (once per game frame, between frames; the boot layer's
 * boot_game_loop_hook, game/boot/boot.h):
 *   1. any of the three switches not 1 (power-on, after the defaults init, or turned OFF on the CHEATS
 *      screen) -> all three = 1, and a recompute is owed;
 *   2. on every entry to the MAIN MENU (state 0x801174B4 == 0x10) a recompute is owed too;
 *   3. an owed recompute runs in a front-end menu state (MAIN MENU, PLAYERS, SELECT MODE, SELECT TRACK,
 *      car select, CHEATS: never in a race or the results flow) when every active player's profile
 *      chain (reference, slot, data link, block) is there: the game's own 0x800F2A28 (app_unlock_recompute, a direct call).
 *   The game also runs 0x800F2A28 itself when the PLAYERS screen is left (game/boot/boot_players.c)
 *   and after every race (results flow 0x800F5F90), with the switches already on.
 *   4. the apps' option (gcb_set_unlock_all_option) also reveals the CHEATS menu (the main menu's CHEATS row, 0x801164A1) and every
 *      item of the CHEATS screen (0x8011648C + i), as their button codes would; every cheat stays off until it is switched on there.
 *      The headless runner's --unlock-all sets gcb_ua_on alone: its scripted sessions see the main menu they always saw.
 * Not set: 0x801148E4 (the backdoor's "do not save the ghost" flag, read by the results flow 0x800F64D4): saving stays exactly as
 * without the option. */
#ifndef GCB_UNLOCK_ALL_H
#define GCB_UNLOCK_ALL_H

#include "native/app.h"

static volatile int gcb_ua_on;          /* the option */
static volatile int gcb_ua_cheats;      /* the apps' option: the CHEATS menu and its items revealed too (step 4) */
static int gcb_ua_busy, gcb_ua_owed;
static uint32_t gcb_ua_last_state = 0xFFFFFFFFu;
static long gcb_ua_applied, gcb_ua_recomputes;

static int gcb_ua_menu_state(uint32_t st)
{
    return st == 0x10u || st == 0x20u || st == 0x40u || st == 0x80u || st == 0x100u || st == 0x2000u;
}

/* call at every entry to game_loop (boot_game_loop_hook) */
static void gcb_ua_frame(void)
{
    if (!gcb_ua_on || gcb_ua_busy) return;
    uint32_t st = app_game_state();
    if (st == 0xFFFFFFFFu) return;   /* the game thread has not run yet (static value, references/input-and-controls.md) */
    if (app_unlock_switches_apply()) {
        gcb_ua_applied++;
        gcb_ua_owed = 1;
    }
    if (gcb_ua_cheats) app_cheats_reveal_apply();
    if (st == 0x10u && gcb_ua_last_state != 0x10u) gcb_ua_owed = 1;
    gcb_ua_last_state = st;
    if (gcb_ua_owed && gcb_ua_menu_state(st) && app_unlock_players_ready()) {
        gcb_ua_busy = 1;
        app_unlock_recompute();
        gcb_ua_busy = 0;
        gcb_ua_owed = 0;
        gcb_ua_recomputes++;
    }
}

#endif
