/* tools/rollback/rb_state.c -- the race state of a match start by name (test programs only): what the race load built from the menus' (or the
 * direct start's) choices, and the cars as they drive. Two starts' files compared line by line (tools/rollback/start_compare.sh) show each
 * field where the direct start differs from the menu-driven one. Raw memory cannot be compared: the two paths ran different screens, so the
 * heap's blocks, the frame counters and the audio differ, and every pointer into the heap with them. */
#include "native/types.h"
#include "race/race_seats.h"
#include "rb_state.h"

static void car_line(FILE *f, long tick, int i)
{
    const Car *c = &cars[i];
    const CarData *d = &game_car[i];
    fprintf(f, "%ld car%d kind=%d s7CA=%d in_game=%d car_type=%d trans=%d autotrans=%d tune_type=%d category=%d traction=%d mass=%d body=%d "
               "tune=%d variant=%d style=%d laps=%d place=%d\n",
            tick, i, c->kind, c->s7CA, c->in_game, c->car_type, c->transmission_type, c->autotrans, c->tune_type, c->category, c->traction_type,
            c->mass_type, c->body_type, c->tune, c->variant, c->style, c->laps, d->place);
    fprintf(f, "%ld car%d pos=%.4f,%.4f,%.4f vel=%.4f,%.4f,%.4f distance=%.4f dt=%.4f\n", tick, i, c->reckonRWR[0], c->reckonRWR[1], c->reckonRWR[2],
            c->RWV_x, c->RWV_y, c->RWV_z, d->distance, c->dt);
}

void race_state_write(FILE *f, long tick, int with_setup)
{
    int n = race_car_slots();
    if (with_setup) {
        fprintf(f, "setup game_mode=%d track_index=%d num_humans=%d num_cars=%d nslots=%d local_player_count=%d nplayers=%d\n", (int)game_mode,
                (int)track_index, (int)num_humans, (int)num_cars, (int)track_state_block.nslots, (int)local_player_count, (int)nplayers);
        fprintf(f, "setup total_laps=%d laps_left=%d hhigh=%d mirrored=%d catchup_mode=%d diff=%d ai_difficulty=%d\n", (int)total_laps,
                (int)laps_left, (int)hhigh, (int)mirror_b.mirrored, (int)catchup_mode, (int)diff, (int)ai_settings.difficulty);
        fprintf(f, "setup battle win_type=%d minutes=%d kill_limit=%d stunt win_type=%d minutes=%d score_limit=%d\n", (int)battle_rules.win_type,
                (int)battle_rules.time_limit_minutes, (int)battle_kill_rules.kill_limit, (int)stunt_rules.win_type,
                (int)stunt_rules.time_limit_minutes, (int)stunt_rules.score_limit);
        fprintf(f, "setup ai_count=%d sched_row=%d/%d ai_list=", (int)ai_count, (int)ai_sched_row, (int)track_state_block.sched_row);
        for (int k = 0; k < ai_count && k < RACE_SEATS; k++) fprintf(f, "%d,", ai_list[k].car_index);
        fprintf(f, "\n");
        for (int s = 0; s < n; s++)
            fprintf(f, "setup slot%d model=%d paint=%d,%d,%d place=%d flags=%d kind=%d track=%d\n", s, slots[s].model, slots[s].car_type,
                    slots[s].tune_3_, slots[s].variant_4_, slots[s].start_place, slots[s].flags_6_, slots[s].kind, slots[s].track);
        for (int p = 0; p < num_humans && p < RACE_SEATS; p++)
            fprintf(f, "setup player%d port=%d car_slot=%d active=%d team=%d\n", p, players[p].port, players[p].car_slot, players[p].active,
                    team_table[p]);
    }
    fprintf(f, "%ld seed=%08x race_clock=%.4f\n", tick, (unsigned)seed.state, race_clock);
    for (int i = 0; i < n; i++)
        if (cars[i].in_game) car_line(f, tick, i);
}
