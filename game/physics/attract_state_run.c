/*
 * attract_state_run -- the attract-mode state: runs the demo race and decides what follows it.
 *
 * On the first call it creates the on-screen element (attract_blit, from attract_blit_desc), starts a deadline tick of 30 and steps a counter
 * (attract_step, 0..5) that sets hints_enabled to 1 when it wraps (at 5 if there is no expansion pak). Every call runs the demo race. When the demo
 * has finished (abort_flag and attract_race_running), it removes the element, ends the demo and sets the next state (gstate_next) to 4. A press of a
 * button (any_edge bits 0-2, or the deadline) does the same, except that counter 5 with a passed deadline selects state 2; otherwise state 4, and
 * with bit 0 pressed gstate_latch is set to 16. NEW, not original behaviour: the host's MAIN MENU request (boot_menu_request, boot/boot.h; 0 in
 * the game) leaves as that press of bit 0 does.
 *
 * ROM: 0x800FD024
 */
#include "native/types.h"
void RemoveBlit(Blit *blit);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);   /* hud/NewMultiBlit.c */
void bv_deadline_set(f32 secs);   /* boot/boot_vi.c: viScheduleTick */
void pp_attract_demo_race(s32 start);
void controller_and_player_input_clear(void);
s32 viDeadlinePassed(void);   /* boot/boot_vi.c */
extern int boot_menu_request;   /* NEW (boot/boot.h): the host asks for the MAIN MENU: leave as START does (0 in the game) */

void attract_state_run(void);

void attract_state_run(void)
{
    s32 selected;

    if (!attract_run_state.started) {
        attract_blit = pp_NewMultiBlit(0, 0, &attract_blit_desc, 1);
        bv_deadline_set(3.0e1f);
        attract_step = (s16)(attract_step + 1);
        hints_enabled = 0;
        if (attract_step >= 6) {
            hints_enabled = 1;
            attract_step = 0;
        }
        if (!expansion_pak && attract_step >= 5) {
            hints_enabled = 1;
            attract_step = 0;
        }
        attract_run_state.started = 1;
        controller_and_player_input_clear();
    }
    pp_attract_demo_race(1);
    if (abort_flag && attract_race_running) {
        if (attract_blit) {
            RemoveBlit(attract_blit);
            attract_blit = NULL;
        }
        pp_attract_demo_race(0);
        attract_run_state.started = 0;
        gstate_next = 4;
    } else if (((any_edge & 7) && attract_race_running) || viDeadlinePassed() || boot_menu_request) {
        selected = (any_edge & 1) != 0 || boot_menu_request;
        if (attract_blit) {
            RemoveBlit(attract_blit);
            attract_blit = NULL;
        }
        pp_attract_demo_race(0);
        attract_run_state.started = 0;
        if (attract_step == 5 && viDeadlinePassed() && !boot_menu_request) {
            gstate_next = 2;
        } else {
            gstate_next = 4;
            if (selected)
                gstate_latch = 16;
        }
    }
}
