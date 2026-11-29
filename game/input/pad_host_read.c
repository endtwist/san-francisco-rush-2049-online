/*
 * pad_host_read — the host controllers into the game's pad records.
 *
 * Per pad: a pad that is present and error free is connected (a pad that is not has its sticks zeroed and its buttons cleared), the
 * button word is the set of game button bits whose controller mask (remap[bit].hw_button_mask, 19 entries) is held, then the two
 * stick bytes; the four bytes after them are zero. This is the record fill of the controller thread's pad read for a host that has
 * no controller thread.
 *
 * ROM: none (host adapter of pad_read, ROM 0x800E73D8)
 */
#include "native/array_idx.h"
#include "native/types.h"
#include "input/pad_host.h"
#include "race/race_seats.h"

#define PAD_BUTTON_BITS 19   /* entries of the controller mask table */

void pad_host_poll(const HostPad host[4])
{
    s32 pad;

    for (pad = 0; pad < 4; pad++) {
        PadState *record = &pads[ARRAY_IDX(pad, RACE_SEATS)];
        u16 raw = host[pad].buttons;
        s8 x = host[pad].stick_x;
        s8 y = host[pad].stick_y;
        u32 held = 0;
        u32 bit;

        if (host[pad].present) {
            record->connected = 1;
        } else {
            record->connected = 0;
            raw = 0;
            y = 0;
            x = 0;
        }
        for (bit = 0; bit < PAD_BUTTON_BITS; bit++) {
            if (remap[bit].hw_button_mask & raw)
                held |= 1u << bit;
        }
        record->buttons = held;
        record->sx = (u8)x;
        record->sy = y;
        record->unused_a = 0;
        record->unused_b = 0;
        record->throttle = 0;
        record->brake = 0;
    }
}
