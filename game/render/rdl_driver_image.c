/*
 * rdl_driver_image — object identity from the track draw driver, read from a memory image (tools).
 *
 * 1. Track scene object map. The track scene is drawn by scene_node_model_draw
 *    (scene_node_model_draw). Its front half (trk_node_lod_select in
 *    game/track) reads, per scene node, the model record
 *      [TRK_MODEL_TABS + (id>>10)*8] + (id & 0x3FF)*0x58
 *    and emits the level display list at record +0x20 + 16*level. So the
 *    driver knows, for every stream it can call, which record and level it
 *    is. rdl_driver_track_objmap() walks exactly that data (same constants,
 *    as game/track/scene_node_model_draw.c) and returns stream -> (record, level).
 *    No memory pattern scan is involved. The record name at +0x00 is the OBJS
 *    object name.
 *
 * This file is the image form of the walk (tools: a memory image of a recorded session is the source). The app reads the same
 * tables from its typed native state (rdl_live_track_objmap, rdl_driver_native.c) when it records a frame and passes the result
 * as RdlParams.objmap; production does not compile this file.
 *
 * Nothing here is ROM-derived data: addresses are the game's own globals
 * (shared with game/track), contents are read from the frame's memory pages.
 *
 * ROM: none (C helper)
 */
#include "rdl.h"

/* the scene node table and model tables of the track scene (the constants the node walk of scene_node_model_draw uses) */
#define TRK_NODES        0x8012E700u
#define TRK_NODE_STRIDE  0x44u
#define TRK_MODEL_TABS   0x801161F4u


/* in a tool the interpreter takes the draw-driver map from the image of its memory when the caller gave none (rdl_interp.c) */
__attribute__((constructor)) static void install_image_objmap(void) { rdl_image_objmap = rdl_driver_track_objmap; }

uint32_t rdl_driver_track_objmap(RdlMemory *mem, RdlObjMapEntry *out, uint32_t cap)
{
    uint32_t n = 0;
    /* live nodes end at the first all-zero record (game/track test_render
     * node_count; the ROM walks parent/child links from the scene roots) */
    for (uint32_t i = 0; i < 2048; i++) {
        uint32_t node = TRK_NODES + i * TRK_NODE_STRIDE;
        int zero = 1;
        for (uint32_t k = 0; k < TRK_NODE_STRIDE; k += 4) if (rdl_mem_r32(mem, node + k)) { zero = 0; break; }
        if (zero) break;
        uint16_t id = rdl_mem_r16(mem, node + 0x14);
        uint32_t tab = rdl_mem_r32(mem, TRK_MODEL_TABS + (uint32_t)(id >> 10) * 8);
        if ((tab >> 24) != 0x80) continue;
        uint32_t model = tab + (uint32_t)(id & 0x3FF) * 0x58;
        int16_t nl = (int16_t)rdl_mem_r16(mem, model + 0x16);
        if (nl <= 0 || nl > 8) continue;
        for (int16_t lv = 0; lv < nl; lv++) {
            uint32_t dl = rdl_mem_r32(mem, model + 0x20 + 16u * (uint32_t)lv);
            if ((dl >> 24) != 0x80) continue;
            int dup = 0;
            for (uint32_t k = 0; k < n; k++) if (out[k].stream == dl) { dup = 1; break; }
            if (dup) continue;
            if (n >= cap) return n;
            out[n].stream = dl;
            out[n].record = model;
            out[n].lod = lv;
            out[n].source = RDL_OBJSRC_DRIVER;
            out[n].name[0] = 0;          /* the interpreter reads the name at `record` in the image */
            n++;
        }
    }
    return n;
}

/* ---- emission-time identity --------------------------------------------- */

uint32_t rdl_emit_objmap(RdlMemory *mem, const uint8_t *dl, uint32_t dl_bytes,
                         RdlObjMapEntry *out, uint32_t cap, uint32_t *ambiguous)
{
    /* level-stream inverse over every scene node's record, without the
     * first-record-wins dedup of rdl_driver_track_objmap (ambiguity check) */
    enum { INV_CAP = 16384 };
    static RdlObjMapEntry inv[INV_CAP];
    static uint8_t amb[INV_CAP];
    uint32_t ninv = 0, n = 0, namb = 0;
    for (uint32_t i = 0; i < 2048; i++) {
        uint32_t node = TRK_NODES + i * TRK_NODE_STRIDE;
        int zero = 1;
        for (uint32_t k = 0; k < TRK_NODE_STRIDE; k += 4) if (rdl_mem_r32(mem, node + k)) { zero = 0; break; }
        if (zero) break;
        uint16_t id = rdl_mem_r16(mem, node + 0x14);
        uint32_t tab = rdl_mem_r32(mem, TRK_MODEL_TABS + (uint32_t)(id >> 10) * 8);
        if ((tab >> 24) != 0x80) continue;
        uint32_t model = tab + (uint32_t)(id & 0x3FF) * 0x58;
        int16_t nl = (int16_t)rdl_mem_r16(mem, model + 0x16);
        if (nl <= 0 || nl > 8) continue;
        for (int16_t lv = 0; lv < nl; lv++) {
            uint32_t s = rdl_mem_r32(mem, model + 0x20 + 16u * (uint32_t)lv);
            if ((s >> 24) != 0x80) continue;
            uint32_t k = 0;
            for (; k < ninv; k++) if (inv[k].stream == s) break;
            if (k < ninv) { if (inv[k].record != model) amb[k] = 1; continue; }
            if (ninv >= INV_CAP) continue;
            inv[ninv] = (RdlObjMapEntry){ s, model, lv, RDL_OBJSRC_EMIT, "" };
            amb[ninv++] = 0;
        }
    }
    for (uint32_t a = 0; a + 8 <= dl_bytes; a += 8) {
        if (dl[a] != 0xDE) continue;                        /* G_DL */
        uint32_t s = ((uint32_t)dl[a + 4] << 24) | ((uint32_t)dl[a + 5] << 16) | ((uint32_t)dl[a + 6] << 8) | dl[a + 7];
        uint32_t k = 0;
        for (; k < ninv; k++) if (inv[k].stream == s) break;
        if (k == ninv) continue;                            /* texture program etc. */
        int dup = 0;
        for (uint32_t j = 0; j < n; j++) if (out[j].stream == s) { dup = 1; break; }
        if (dup) continue;
        if (amb[k]) namb++;
        if (n < cap) out[n++] = inv[k];
    }
    if (ambiguous) *ambiguous = namb;
    return n;
}

