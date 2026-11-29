/*
 * car_effect_pools_init — initialises the effect pools.
 *
 * Allocates 50 transforms into blast_effect_nodes, marks the handles of the six per-car effect records (car_effect_recs) and of the five particle
 * slots of each of the six car particle pools (car_particle_pools) as unused (-1), and clears blast_effects.next_slot.
 *
 * ROM: 0x800AF51C (196 bytes)
 */
#include "native/types.h"
#include "race/race_seats.h"

Xform *pp_xform_alloc(void);   /* render/xform_alloc.c */

void car_effect_pools_init(void)
{
    s16 i;

    for (i = 0; i < 50; i++)
        blast_effect_nodes[i].node = pp_xform_alloc();   /* an element of xform_pool */
    for (i = 0; i < race_car_slots(); i++) {
        car_effect_recs[i].handle = -1;
        car_particle_pools[i].handle_4 = -1;
        car_particle_pools[i].explosion_node = -1;
        car_particle_pools[i].handle_1 = -1;
        car_particle_pools[i].handle_2 = -1;
        car_particle_pools[i].handle_3 = -1;
    }
    blast_effects.next_slot = 0;
}
