/*
 * tex_tlut_load — appends the palette load commands for a palette record.
 *
 * Appends the commands that load a palette to the display list whose write pointer is at `gfxp`, unless the same palette table is already loaded.
 * The record gives the table (colors) and the entry range (first to last). The loaded table is remembered in palette_cache and is reloaded anyway
 * while dl_patch is non-zero. Six commands are written: G_SETTIMG of the table, tile sync, G_SETTILE at TMEM address 256 + first, load sync,
 * G_LOADTLUT of last - first + 1 entries, pipe sync.
 *
 * The display list is written as GfxCmd words (gfx.h) through the write pointer; the palette record is the loader's NlPalette (nl_objs.h) and
 * the table's address goes into the command as the address word the renderer reads; the remembered table is palette_cache.last_palette_table.
 *
 * ROM: 0x80099B30 (204 bytes)
 */
#include "native/types.h"
#include "native/loaders/nl_objs.h"
#include "native/gbi.h"

void tex_tlut_load(GfxCmd **gfxp, const NlPalette *palette)
{
    GfxCmd *gfx = *gfxp;
    u32 table = gfx_address_of(palette->colors);

    if ((u32)palette_cache.last_palette_table != table || dl_patch != NULL) {
        palette_cache.last_palette_table = (s32)table;
        /* G_SETTIMG: the palette table */
        gfx_emit(&gfx, (253u << 24) | (0u << 21) | (2u << 19) | ((1 - 1) & 4095u), table);
        /* G_RDPTILESYNC */
        gfx_emit(&gfx, 232u << 24, 0);
        /* G_SETTILE at the palette's TMEM address 256 + first */
        gfx_emit(&gfx, (245u << 24) | (0u << 21) | (0u << 19) | (0u << 9) | ((u32)(256 + palette->first) & 511u), 7u << 24);
        /* G_RDPLOADSYNC */
        gfx_emit(&gfx, 230u << 24, 0);
        /* G_LOADTLUT of last - first + 1 entries */
        gfx_emit(&gfx, 240u << 24, (7u << 24) | (((u32)(palette->last - palette->first + 1 - 1) & 1023u) << 14));
        /* G_RDPPIPESYNC */
        gfx_emit(&gfx, 231u << 24, 0);
        *gfxp = gfx;
    }
}
