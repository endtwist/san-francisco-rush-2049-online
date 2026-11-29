/*
 * circuit_session_rebuild — rebuilds the circuit session from the local player's saved session record.
 *
 * Reads the session record of the local player's profile and seeds the generator (circuit.seed) from it. From the record's mode it works
 * out the number of tracks and the schedule length (circuit_race_count, circuit). It picks distinct random ids (0..54) for the computer opponents,
 * shuffles their skill tables (from skill_rows) among them, and builds the schedule rows at circuit_schedule (5 bytes per race: track, direction,
 * extra flags and two random choices; in mode 3 each track is used at most four times and consecutive races differ). It then fills the six standings
 * rows at gShadowTextureId (76 bytes each): the scores come from the record's stored values (the circuit_score_rows table) when its flag is set,
 * otherwise from the packed result bits, and the rows are ranked by score. The file holds private copies of the generator step (rand_r)
 * and the bounded random helper.
 *
 * ROM: 0x800F34D8 (3568 bytes)
 * The exchanges the original did with three exclusive-ors are swaps (the two elements are never the same one). The record's mode is 0..7 (the
 * 3-bit field of a circuit code); for 4..7 the mode tables give the words the original read behind them (modes/circuit_tables.h), and a nine-track
 * mode 7 clears the byte after track_use_count.
 */
#include "native/array_bounds.h"
#include "native/profile_view.h"
#include "modes/circuit_tables.h"
#include "race/race_seats.h"

void pp_circuit_session_rebuild(const ProfileOwner *owner);

/* the linear congruential step, the result the bits 16 to 30 of the new seed */
static s32 rand_r_step(u32 *seed)
{
    *seed = *seed * 1103515245u + 12345u;
    return (s32)((*seed >> 16) & 32767);
}

/* irand: a random value in 0..max from the session generator */
static u16 irand(u16 max)
{
    return (u16)pp_rem_u32((u32)rand_r_step(&circuit.seed), (u32)(max + 1));
}

/* the points of a finishing position: the six scale words, and for the values 6 and 7 the two words that follow them in the ROM's table (circuit_mode[0..1]) */
static s32 position_points(u32 position)
{
    if (position < 6)
        return place_points[position];
    return ARRAY_AT(circuit_mode, position - 6).track_count;
}

/* whether one of the first `count` schedule rows has the same (track, direction, mirror) triple as `row` */
static s32 schedule_row_taken(const circuit_schedule_t *row, s32 count)
{
    s32 k;

    for (k = 0; k < count; k++) {
        if (row->track == circuit_schedule[k].track && row->direction == circuit_schedule[k].direction && row->mirror == circuit_schedule[k].mirror)
            return 1;
    }
    return 0;
}

/* the schedule row of race i: the track and direction of the next race of a mode 3 circuit (each track at most four times, never the same one twice running,
 * and no (track, direction, mirror) triple twice) */
static void schedule_random_row(s32 i, s32 n)
{
    circuit_schedule_t *row = &ARRAY_AT(circuit_schedule, i);
    s32 k;
    s32 r;

    row->track = (u8)irand((u16)(n - 1));
    row->direction = (u8)(u16)(rand_r_step(&circuit.seed) & 1);
    row->mirror = (u8)irand(1);
    if (i == 0)
        return;
    k = 0;
    while ((row->track == circuit_schedule[i - 1].track && k < n) || ARRAY_AT(track_use_count, row->track) == 4) {
        row->track = (u8)(row->track + 1);
        if (row->track >= n)
            row->track = 0;
        k++;
    }
    while (schedule_row_taken(row, i)) {
        r = (row->direction | (row->mirror << 1)) + 1;
        r = pp_rem_s32(r, 4);
        row->direction = (u8)(r & 1);
        row->mirror = (u8)((r >> 1) & 1);
    }
}

/* NEW content (not in the original; race_seats.h): a match of more than six cars races drones in rows 6 .. 15, which the circuit code (six
 * racers) does not hold. Each takes an opponent id after the original's (distinct, 55 ids), the skill row of the original's opponent
 * (i - 6) % 5 (skill_rows, before its shuffle: the five opponents' strengths repeat), no points and the standings place after the six. */
static void circuit_seat_rows_fill(void)
{
    s32 i;
    s32 k;

    if (race_car_limit() <= ORIGINAL_RACE_CARS)
        return;
    for (i = ORIGINAL_RACE_CARS; i < RACE_SEATS; i++) {
        gShadowTextureId_t *racer = &ARRAY_AT(gShadowTextureId, i);

        racer->id_vj_id = (u8)((ARRAY_AT(gShadowTextureId, ORIGINAL_RACE_CARS - 1).id_vj_id + 1 + (i - ORIGINAL_RACE_CARS) * 3) % 55);
        for (k = 0; k != 12; k++)
            racer->skill[k] = (s16)ARRAY_AT(skill_rows, (i - ORIGINAL_RACE_CARS) % 5).skill[k];
        racer->h2 = 0;
        for (k = 0; k < circuit_race_count; k++) {
            ARRAY_AT(racer->races, k) = 6;
            ARRAY_AT(racer->points, k) = 0;
        }
        racer->place = (u8)i;
    }
}

void pp_circuit_session_rebuild(const ProfileOwner *owner)
{
    const NlProfSession *info = &owner->object->resource->fields->session;
    s32 order[6];
    s32 n;
    s32 i;
    s32 j;
    s32 k;
    s32 r;
    s32 x;
    s32 cnt;
    s32 m;
    s32 t;
    s32 mode = info->b8;

    circuit.seed = info->w12;
    n = circuit_mode_track_count((u32)mode);
    if (expansion_pak == 0 && n >= 5)
        n = 5;
    if (mode == 3)
        circuit_race_count = (s8)(n * 4);
    else
        circuit_race_count = (s8)(n * 2);
    circuit.race_index = (s8)(info->b9 < circuit_race_count - 1 ? (s32)info->b9 : circuit_race_count - 1);
    for (i = 0; i < n; i++)
        circuit_track_use_clear((u32)i);
    cnt = 6 - num_humans;
    for (i = 0; i < cnt; i++) {
        s32 duplicate;

        do {
            ARRAY_AT(gShadowTextureId, i + num_humans).id_vj_id = (u8)irand(54);
            duplicate = 0;
            for (j = 0; j < i; j++) {
                if (ARRAY_AT(gShadowTextureId, i + num_humans).id_vj_id == ARRAY_AT(gShadowTextureId, j + num_humans).id_vj_id) {
                    duplicate = 1;
                    break;
                }
            }
        } while (duplicate);
    }
    for (i = 0; i < cnt; i++)
        ARRAY_AT(order, i) = i;
    for (i = 0; i < cnt; i++) {
        do {
            k = irand((u16)(cnt - 1));
        } while (i == k);
        t = ARRAY_AT(order, i);
        ARRAY_AT(order, i) = ARRAY_AT(order, k);
        ARRAY_AT(order, k) = t;
    }
    for (i = 0; i < cnt; i++)
        for (k = 0; k != 12; k++)
            ARRAY_AT(gShadowTextureId, ARRAY_AT(order, i) + num_humans).skill[k] = (s16)ARRAY_AT(skill_rows, i).skill[k];
    for (k = 0; k < 12; k++) {
        do {
            x = irand(11);
        } while (k == x);
        for (i = 0; i < cnt; i++) {
            gShadowTextureId_t *racer = &ARRAY_AT(gShadowTextureId, ARRAY_AT(order, i) + num_humans);
            s16 tmp = racer->skill[k];

            racer->skill[k] = racer->skill[x];
            racer->skill[x] = tmp;
        }
    }
    for (i = 0; i <= circuit.race_index; i++) {
        if (mode == 3) {
            schedule_random_row(i, n);
            ARRAY_AT(track_use_count, ARRAY_AT(circuit_schedule, i).track)++;
        } else {
            ARRAY_AT(circuit_schedule, i).track = (u8)pp_rem_s32(i, n);
            ARRAY_AT(circuit_schedule, i).direction = (u8)(i >= n);
        }
        r = irand(circuit_fog_roll_bound((u32)mode));
        ARRAY_AT(circuit_schedule, i).fog_level = (u8)(r < 4 ? 0 : (r < 7 ? 1 : (r < 9 ? 2 : 3)));
        ARRAY_AT(circuit_schedule, i).wind_level = (u8)irand(circuit_wind_roll_bound((u32)mode));
    }
    m = 6 - (num_humans == 1 ? 0 : 2);
    for (i = 0; i < m; i++) {
        gShadowTextureId_t *racer = &ARRAY_AT(gShadowTextureId, i);
        s32 port = ARRAY_AT(players, current_player).port;

        racer->h2 = (u16)(info->f6 ? (s32)ARRAY_AT(circuit_score_rows, port).score[i] : 0);
        for (j = 0; j < info->b9; j++) {
            if (info->f6 && j < ARRAY_AT(code_race_count, port)) {
                ARRAY_AT(racer->races, j) = 6;
                ARRAY_AT(racer->points, j) = 0;
            } else {
                ARRAY_AT(racer->races, j) = 0;
                for (r = 0, x = j * 3; r < 3; r++, x++)
                    ARRAY_AT(racer->races, j) = (u8)(ARRAY_AT(racer->races, j) | (((ARRAY_AT(info->bits, i * 9 + (x >> 3)) >> (x & 7)) & 1) << r));
                ARRAY_AT(racer->points, j) = (u8)position_points(ARRAY_AT(racer->races, j));
                racer->h2 = (u16)(racer->h2 + ARRAY_AT(racer->points, j));
            }
        }
        for (; j < circuit_race_count; j++) {
            ARRAY_AT(racer->races, j) = 6;
            ARRAY_AT(racer->points, j) = 0;
        }
    }
    for (; i < 6; i++) {
        gShadowTextureId_t *racer = &ARRAY_AT(gShadowTextureId, i);

        racer->h2 = 0;
        for (j = 0; j < circuit_race_count; j++) {
            ARRAY_AT(racer->races, j) = 6;
            ARRAY_AT(racer->points, j) = 0;
        }
    }
    for (i = 0; i < 6; i++)
        ARRAY_AT(order, i) = i;
    for (i = 0; i < 5; i++) {
        for (k = i + 1; k < 6; k++) {
            if (gShadowTextureId[ARRAY_AT(order, i)].h2 < gShadowTextureId[ARRAY_AT(order, k)].h2) {
                t = ARRAY_AT(order, i);
                ARRAY_AT(order, i) = ARRAY_AT(order, k);
                ARRAY_AT(order, k) = t;
            }
        }
    }
    for (i = 0; i < 6; i++)
        gShadowTextureId[ARRAY_AT(order, i)].place = (u8)i;
    circuit_seat_rows_fill();
}

/* the profile of the current player slot */
void circuit_session_rebuild(void)
{
    ProfileView view;

    pp_circuit_session_rebuild(current_player < 4 ? profile_view_of(&view, players[current_player].profile) : NULL);
}
