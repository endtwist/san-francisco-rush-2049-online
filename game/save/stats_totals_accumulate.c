/*
 * stats_totals_accumulate — adds one player's statistics into the running totals.
 *
 * Takes a profile handle (returns at once if it has no profile data) and merges the profile's five statistics tables into the
 * totals tables:
 *   a: 12 track rows (rank_weights: float total, nine u16 counts, u32 sum added; flag bits OR-ed)
 *   b: 4 rows (stunt_stats: two u32 maxima kept; total, counts and ten sums added; flags OR-ed)
 *   c: 8 rows (battle_stats: four u16 counts added)
 *   d: 1 row (obstacle_stats: smallest non-zero float minimum kept; total and five counts added)
 *   e: 4 rows (circuit_stats: six u16 counts added, u16 maximum kept, u32 total added)
 *
 * ROM: 0x800F769C (1020 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"
#include "native/loaders/nl_core.h"
#include "race/race_seats.h"

void stats_totals_accumulate(const ProfileRef *handle)
{
    const ProfileBlock *data;
    const u8 *row;
    s32 i;
    s32 j;
    s32 k;

    if (!handle->slot->next)
        return;
    data = handle->slot->next->data;
    for (i = 0; i < 12; i++) {                                   /* a: 96-byte rows */
        RankWeights *t = &rank_weights[ARRAY_IDX(i, 12)];
        row = &data->prog_a[96 * i];
        t->sum = t->sum + nl_bef32(row + 64);
        t->flagged = (u16)(t->flagged + nl_be16(row + 68));
        t->count = (u16)(t->count + nl_be16(row + 70));
        t->first_count = (u16)(t->first_count + nl_be16(row + 72));
        t->second_count = (u16)(t->second_count + nl_be16(row + 74));
        t->third_count = (u16)(t->third_count + nl_be16(row + 76));
        t->samples = (u16)(t->samples + nl_be16(row + 78));
        t->flag_count = (u16)(t->flag_count + nl_be16(row + 80));
        t->flag_all_samples_count = (u16)(t->flag_all_samples_count + nl_be16(row + 82));
        t->updates = (u16)(t->updates + nl_be16(row + 84));
        t->distance = t->distance + nl_be32(row + 88);
        rank_weights[i].flags = (u16)(rank_weights[i].flags | nl_be16(row + 92));
    }
    for (i = 0; i < 4; i++) {                                    /* b: 64-byte rows */
        StuntStat *t = &stunt_stats[ARRAY_IDX(i, RACE_SEATS)];
        row = &data->prog_b[64 * i];
        if (t->maximum < nl_be32(row + 4))
            t->maximum = nl_be32(row + 4);
        if (t->rate < nl_be32(row + 8))
            t->rate = nl_be32(row + 8);
        t->total = t->total + nl_be32(row + 12);
        t->frames = (u16)(t->frames + nl_be16(row + 16));
        t->extra = (u16)(t->extra + nl_be16(row + 18));
        for (j = 0; j < 10; j++)
            t->counters[ARRAY_IDX(j, 10)] = t->counters[j] + nl_be32(row + 20 + 4 * j);
        stunt_stats[i].flags = (u16)(stunt_stats[i].flags | nl_be16(row + 60));
    }
    for (i = 0; i < 8; i++) {                                    /* c: 12-byte rows */
        BattleStat *t = &battle_stats[ARRAY_IDX(i, RACE_SEATS)];
        row = &data->prog_c[12 * i];
        t->count = (u16)(t->count + nl_be16(row + 4));
        t->wins = (u16)(t->wins + nl_be16(row + 6));
        t->others = (u16)(t->others + nl_be16(row + 8));
        t->absolute = (u16)(t->absolute + nl_be16(row + 10));
    }
    row = data->prog_d;                                          /* d: one 24-byte row */
    if (nl_bef32(row + 4) > 0.0f && (obstacle_stats.minimum == 0.0f || nl_bef32(row + 4) < obstacle_stats.minimum))
        obstacle_stats.minimum = nl_bef32(row + 4);
    obstacle_stats.total = obstacle_stats.total + nl_bef32(row + 8);
    obstacle_stats.count = (u16)(obstacle_stats.count + nl_be16(row + 12));
    obstacle_stats.finished = (u16)(obstacle_stats.finished + nl_be16(row + 14));
    obstacle_stats.sum = (u16)(obstacle_stats.sum + nl_be16(row + 16));
    obstacle_stats.enabled = (u16)(obstacle_stats.enabled + nl_be16(row + 18));
    obstacle_stats.enabled_finished = (u16)(obstacle_stats.enabled_finished + nl_be16(row + 20));
    for (k = 0; k < 4; k++) {                                    /* e: 28-byte rows */
        CircuitStat *t = &circuit_stats[ARRAY_IDX(k, 4)];
        row = &data->prog_e[28 * k];
        t->total = (u16)(t->total + nl_be16(row + 4));
        for (j = 0; j < 3; j++)
            t->count[ARRAY_IDX(j, 3)] = (u16)(t->count[j] + nl_be16(row + 6 + 2 * j));
        t->unkC = (u16)(t->unkC + nl_be16(row + 12));
        t->unkE = (u16)(t->unkE + nl_be16(row + 14));
        if (t->best < nl_be16(row + 16))
            t->best = nl_be16(row + 16);
        t->sum = (s32)((u32)t->sum + nl_be32(row + 24));
    }
}
