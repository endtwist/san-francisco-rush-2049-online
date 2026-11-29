/*
 * in_stick_dpad_get — reads the per-port "stick also drives the d-pad" flag.
 *
 * With a port number returns that port's flag. With -1 returns 1 only if all four ports' flags are set, otherwise 0.
 *
 * ROM: 0x800DDEA4 (132 bytes)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "race/race_seats.h"

s8 in_stick_dpad_get(s32 port)
{
    s32 i;
    if (port == -1) {
        for (i = 0; i < 4; i++) {
            if (stick_dpad[i].enabled == 0) {
                return 0;
            }
        }
        return 1;
    }
    return stick_dpad[ARRAY_IDX(port, RACE_SEATS)].enabled;
}
