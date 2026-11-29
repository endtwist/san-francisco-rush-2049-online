/*
 * race_car_tracked — is the distance of this slot's car tracked this tick.
 *
 * Zero when the slot's record has its clear byte set, or the car's crash byte (enabled) is set, or the car is respawning
 * (respawn is not -1), or the finish byte done_b is clear, or the car is hidden (hide_car); otherwise 1. The slot is an
 * s16. The sessions also call it with slots 6 and 7 (recorded calls in pak_rumble (7), pt_circuit and race (6)), past the six records. The
 * original indexes the tables with them all the same: game_car[s] and cars[s] lie past their tables, so it reads the bytes of the records
 * that follow them (tracked_past_tables):
 *   slot 6: clear = top byte of hud_coin_icon[0].xf.m[5]; cars[6] is level_objects[14..18]: enabled = top byte of
 *           level_objects[14].uv[3], respawn = high half of level_objects[15].uv[8], done_b = low byte of level_objects[18].key,
 *           hide_car = low byte of the word level_objects[17].ctrl, a pointer: the low byte of the original address of the venue pool record it
 *           names (venue_record_n64);
 *   slot 7: clear = high byte of gShadowTextureId[3].skill[8]; cars[7] is level_objects[32..36]: enabled = top byte of
 *           level_objects[32].blast[1], respawn = level_objects[33].victim and the alignment byte after it (the halfword at +0x5C; nothing
 *           accesses the byte at +0x5D in the 22 sessions' access trace, so it keeps its power-on 0 and the halfword is victim * 256, never -1),
 *           done_b = low byte of level_objects[36].uv[7], hide_car = low byte of level_objects[36].uv[4].
 *
 * ROM: 0x800CF604 (152 bytes)
 */
#include <string.h>
#include "native/types.h"
#include "native/layout.h"
#include "physics/venue_native.h"
#include "native/array_bounds.h"
#include "race/race_seats.h"

s32 race_car_tracked(s32 slot);

/* the word of an f32 as the N64 holds it */
static u32 f32_word(f32 v)
{
    u32 w;

    memcpy(&w, &v, sizeof w);
    return w;
}

/* slots 6 and 7: the bytes the original reads past game_car[] and cars[] (see the header) */
static s32 tracked_past_tables(s32 s)
{
    if (s == 6) {
        const AnimCtl *ctrl = level_objects[17].ctrl;

        if ((s8)(f32_word(hud_coin_icon[0].xf.m[5]) >> 24) != 0)
            return 0;
        if ((s8)(f32_word(level_objects[14].uv[3]) >> 24) != 0)
            return 0;
        if ((s16)(f32_word(level_objects[15].uv[8]) >> 16) != -1)
            return 0;
        if ((s8)level_objects[18].key == 0)
            return 0;
        return (s8)(ctrl != NULL ? venue_record_n64(ctrl) : 0u) == 0;   /* the low byte of the pool record's original address */
    }
    if ((s8)((u16)gShadowTextureId[3].skill[8] >> 8) != 0)
        return 0;
    if ((s8)(f32_word(level_objects[32].blast[1]) >> 24) != 0)
        return 0;
    if ((s16)((u16)(u8)level_objects[33].victim << 8) != -1)
        return 0;
    if ((s8)f32_word(level_objects[36].uv[7]) == 0)
        return 0;
    return (s8)f32_word(level_objects[36].uv[4]) == 0;
}

s32 race_car_tracked(s32 slot)
{
    s32 s = (s16)slot;
    CarData *rec;
    Car *car;

    if ((s == 6 || s == 7) && race_car_limit() <= ORIGINAL_RACE_CARS)   /* in a match of more cars, slots 6 and 7 are cars (race_seats.h) */
        return tracked_past_tables(s);
    rec = &ARRAY_AT(game_car, s);
    car = &ARRAY_AT(cars, s);
    if (rec->clear != 0)
        return 0;
    if (car->enabled != 0)
        return 0;
    if (car->respawn != -1)
        return 0;
    if (car->done_b == 0)
        return 0;
    return car->hide_car == 0;
}
