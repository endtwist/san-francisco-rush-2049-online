/*
 * name_entry_init — prepares the high-score name entry.
 *
 * For each human player on this machine (num_humans; a host's match: race_local_humans) records the source of the player's name (name_entry_source: the profile when it has a saved note, otherwise the
 * preset name row of the player's port, port_name_index). A player who finished in a place of the results table (places) gets an entry: without a
 * saved note new_aux is set, the cell is -1 and entry_names (13 bytes) starts as the preset name of the port (empty when it has none) with name_cursor
 * at its end; with a saved note new_aux is cleared and entry_names gets the profile's saved name. A preset index outside the 20 names of name_table is
 * a fault.
 *
 * ROM: 0x800F2888 (416 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/lib.h"
#include "native/rank_id.h"
#include "race/race_seats.h"

u8 *pp_strcpy(u8 *dest, const u8 *src);

void pp_name_entry_init(void)
{
    s32 i;
    s32 j;
    s32 k;
    ProfileRef *profile;
    u8 *entry;

    for (i = 0; i < race_local_humans(); i++) {   /* the players on this machine (race_seats.h): a remote player enters its name at home */
        PlayerRec *player = &ARRAY_AT(players, i);

        profile = player->profile;
        if (profile == NULL) {
            pp_fault("name_entry_init: player has no profile handle", (u32)i);
        }
        if (profile->slot->note == NULL) {
            ARRAY_AT(name_entry_source, i).owner = rank_id_name_row(ARRAY_AT(port_name_index, player->port));
        } else {
            ARRAY_AT(name_entry_source, i).owner = rank_id_owner(profile);
        }
        for (j = 0; j < 3; j++) {
            for (k = 0; k < 5; k++) {
                if (places[j].slot[k] == i) {
                    ARRAY_AT(new_aux, i).flag = 1;
                }
            }
        }
        if (ARRAY_AT(new_aux, i).flag == 0) {
            continue;
        }
        entry = ARRAY_AT(entry_names, i).chars;
        if (profile->slot->note == NULL) {
            ARRAY_AT(new_aux, i).flag = 1;
            ARRAY_AT(name_entry, i).cell = -1;
            if (rank_id_is_none(ARRAY_AT(name_entry_source, i).owner)) {
                memset(entry, 0, 13);
            } else {
                pp_strcpy(entry, ARRAY_AT(name_table, rank_id_name_row_below(ARRAY_AT(name_entry_source, i).owner, 0xFFFFFFFFu)).chars);
            }
            ARRAY_AT(name_cursor, i) = (s16)lib_strlen((const char *)entry);
        } else {
            ARRAY_AT(new_aux, i).flag = 0;
            pp_strcpy(entry, profile->slot->name);
        }
    }
}
