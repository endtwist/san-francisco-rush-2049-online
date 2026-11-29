/*
 * xform_alloc — allocates a transform record from the pool.
 *
 * Takes the next transform record from xform_pool. The count xform_count is incremented first and used as the index, and the high-water mark
 * xform_peak follows it. The record's position is zeroed and the identity matrix c_identity is copied into it (through mat3_copy). Returns the
 * record. The index is bound-checked: the pool has 150 records (its bytes run up to the next variable, airborne); a 2P race reaches more
 * than the 1P sessions' 130.
 *
 * ROM: 0x800A7D6C (132 bytes)
 */
#include "native/types.h"
#include "native/array_idx.h"

/* the identity matrix the transform starts with (the ROM's c_identity: 1 0 0 / 0 1 0 / 0 0 1) */
static const f32 identity_matrix[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };

Xform *pp_xform_alloc(void)
{
    Xform *e;
    xform_count = xform_count + 1;
    if (xform_peak < xform_count)               /* the high-water mark follows the count */
        xform_peak = xform_count;
    e = xform_pool + ARRAY_IDX(xform_count, (s32)(sizeof xform_pool / sizeof xform_pool[0]));   /* 150 in the original; more with 16 cars (heap_types.spec seats) */
    e->pos_x = 0.0f;
    e->pos_y = 0.0f;
    e->pos_z = 0.0f;
    memcpy(e->m, identity_matrix, sizeof identity_matrix);
    return e;
}
