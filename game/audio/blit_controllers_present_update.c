/*
 * blit_controllers_present_update — updates a blit's flag byte from controller presence.
 *
 * The flag is 1 unless one of the num_humans player records refers to a port whose controller is not present (the rumble-pak flag of the port's
 * record). If the flag differs from the blit's hide byte it is stored there and UpdateBlit is called. Always returns 1.
 *
 * ROM: 0x80094FE8 (164 bytes)
 */
#include "pp_rt.h"
#include "race/race_seats.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/array_bounds.h"
#include <string.h>
void pp_UpdateBlit(Blit *spr);

s32 blit_controllers_present_update(Blit *spr)
{
    s32 i;
    s32 flag = 1;

    for (i = 0; i < race_local_humans(); i++) {   /* the controllers on this machine (race_seats.h) */
        if (ARRAY_AT(paks, ARRAY_AT(players, i).port).rumble_pak == 0)
            flag = 0;
    }
    if (flag != spr->hide) {
        spr->hide = (s8)flag;
        pp_UpdateBlit(spr);
    }
    return 1;
}
