/*
 * rdl_driver_native -- the object identity of the track scene from the native state.
 *
 * The track scene is drawn by scene_node_model_draw: per scene node (models[]) it picks the model list entry
 * model_tabs[id >> 10].ptr[id & 1023] and emits the display list of one of its levels (NlModel.level[k].dl). The renderer names
 * the objects it draws by those display lists, so the frame recording makes the map "stream -> (model record, level)" here, from the
 * typed state on the game thread, and hands it to the interpreter (RdlParams.objmap). A node table ends at the first all-zero node.
 * The addresses in an entry are the address words the display lists carry (gfx_address_of the native objects, gbi.h).
 *
 * ROM: none (C helper)
 */
#include "rdl_live.h"
#include "native/types.h"
#include "native/layout.h"
#include "native/loaders/nl_objs.h"
#include "native/gbi.h"

#define MODEL_LEVELS 4          /* levels of one model record (NlModel.level) */
#define MAX_LEVELS 8            /* a model with more levels than this is not drawn */

static int float_is_zero_bits(f32 value)
{
    u32 bits;

    memcpy(&bits, &value, sizeof bits);
    return bits == 0;
}

/* a node whose every word is zero (the end of the live nodes) */
static int node_is_blank(const ModelRec *node)
{
    return node->flags == 0 && node->lights == 0 && node->obj == NULL && float_is_zero_bits(node->scaleA) && float_is_zero_bits(node->scaleB) &&
           node->id == 0 && node->child == 0 && node->sibling == 0 && node->mode == 0 && node->light == NULL && node->tex[0] == NULL &&
           node->tex[1] == NULL && node->tex[2] == NULL && node->tex[3] == NULL && node->rect == NULL && node->clip == NULL && node->pal == NULL &&
           node->v3C == 0 && node->texture1 == 0;
}

/* The record's name, up to 15 characters: the 12 bytes of NlModel.name run on into the four bytes of the word after them (big-endian
 * characters) for a name of 13 to 15 characters; a NUL or a byte that is not a printable character ends it. */
static void model_name(const NlModel *model, char out[16])
{
    char full[16];
    int k;

    memcpy(full, model->name, 12);
    full[12] = (char)(model->fmt >> 24);
    full[13] = (char)(model->fmt >> 16);
    full[14] = (char)(model->fmt >> 8);
    full[15] = 0;
    memset(out, 0, 16);
    for (k = 0; k < 15 && full[k] >= 0x20 && full[k] < 0x7F; k++)
        out[k] = full[k];
}

/* Add the levels of `model` unless a level's stream is mapped already (addresses are the words the display lists carry). */
static uint32_t add_model_levels(RdlObjMapEntry *out, uint32_t count, uint32_t cap, const NlModel *model)
{
    s32 levels = model->nlevels;
    s32 level;

    if (levels <= 0 || levels > MAX_LEVELS)
        return count;
    for (level = 0; level < levels && level < MODEL_LEVELS; level++) {
        u32 stream;
        u32 k;
        int duplicate = 0;

        if (model->level[level].dl == NULL)
            continue;
        stream = gfx_address_of(model->level[level].dl);
        for (k = 0; k < count; k++) {
            if (out[k].stream == stream) {
                duplicate = 1;
                break;
            }
        }
        if (duplicate)
            continue;
        if (count >= cap)
            return count;
        out[count].stream = stream;
        out[count].record = gfx_address_of(model);
        out[count].lod = level;
        out[count].source = RDL_OBJSRC_DRIVER;
        model_name(model, out[count].name);
        count++;
    }
    return count;
}

uint32_t rdl_live_track_objmap(RdlObjMapEntry *out, uint32_t cap)
{
    uint32_t count = 0;
    uint32_t i;

    for (i = 0; i < sizeof models / sizeof models[0]; i++) {
        const ModelRec *node = &models[i];
        const model_tabs_t *list;

        if (node_is_blank(node))
            break;
        list = &model_tabs[node->id >> 10];
        if (list->ptr == NULL || (s32)(node->id & 1023) >= list->count)
            continue;
        count = add_model_levels(out, count, cap, &list->ptr[node->id & 1023]);
    }
    return count;
}
