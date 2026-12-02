/*
 * res_load — reads a resource slot's data from the cartridge.
 *
 * The slot's resource type indexes the load-method table: 0 copies the data with a PI DMA, 1 uses
 * lzss_decompress, anything else uses inflate_decompress. The destination is the slot's data word,
 * or the word it points to when the slot's sub-type is non-zero. Afterwards the slot is marked
 * loaded and res_slot_fixup(slot, 1) parses and relocates the loaded data.
 *
 * The cartridge is not a native object: the data of resource `type` comes from the resource store (the extracted files). A raw
 * resource is copied (res_block_fill, res.h); an LZSS or DEFLATE one goes through the decompressor entry points of the boot code
 * (bsp_lzss, bsp_inflate: the lock, the decoder's working variables as the ROM leaves them, the heap work area of the DEFLATE decoder). The MusyX data
 * (res_is_bytes) then gets its native form: the decoded file as a byte buffer that is the home of the block's bytes (res_bytes_attach).
 *
 * ROM: 0x80097164 (344 bytes)
 */
#include "native/types.h"
#include "native/array_bounds.h"
#include "native/res.h"
#include "native/font.h"
#include "native/res_typed.h"
#include "native/layout.h"
#include "native/heap.h"
#include "native/n64_stage.h"
#include "native/view_pass.h"

void pp_res_load(s32 index);
void pp_res_slot_fixup(s32 slot, s32 first);
s32 bsp_lzss(u32 rom, void *dst);                  /* game/boot/boot_spine.c: the LZSS decoder of the boot code */
s32 bsp_inflate(u32 rom, void *dst, u32 alloc);    /* game/boot/boot_spine.c: the DEFLATE decoder of the boot code */

static void res_load(s32 index);

/* NEW (online): a load asked for inside a view pass (the HUD's first text in a font: pp_text_font_set) makes the resource the simulation
 * keeps (its slot, its loader objects) on the simulation's side, not in the view's memory: every machine then holds it at the same place,
 * in the state a snapshot carries (native/view_pass.h view_pass_sim_scope_enter) */
void pp_res_load(s32 index)
{
    view_pass_sim_scope_enter();
    res_load(index);
    view_pass_sim_scope_leave();
}

static void res_load(s32 index)
{
    ResSlot *slot = &ARRAY_AT(res_slots, index);
    u32 type = slot->type;
    s32 method = ARRAY_AT(res_type_load_method, type);
    (void)ARRAY_AT(res_rom_addr, type);                  /* the bound check of the source table the ROM indexes here */
    void *block = slot->sub != 0 ? ((HandleSlot *)slot->data)->payload : slot->data;   /* the block (through the handle when the slot has a sub-type) */
    {
        res_typed_drop((int)index);                                                  /* the slot loads new bytes: its loader objects go, and those of any resource that stood on the block */
        res_typed_forget(block, heap_block_size_of(block));
    }
    {
        if (method == 0) {
            (void)res_block_fill((int)type, method, (unsigned char *)block, heap_block_size_of(block));
        } else {
            if (type >= 6 && type <= 8 && res_bank_hook != NULL)
                res_bank_hook(block, (u32)res_decoded_size((int)type, method));   /* the MusyX banks: byte data of the sound code; the recorded session's members over their words leave the model */
            if (method == 1)
                (void)bsp_lzss((u32)ARRAY_AT(res_rom_addr, type), block);
            else
                (void)bsp_inflate((u32)ARRAY_AT(res_rom_addr, type), block, 1);
        }
        /* the block holds new bytes: the records and views over them end (and the free hooks run: a font's metrics, the road tables are made again) */
        heap_payload_release(block, heap_block_size_of(block));
        if (res_is_bytes((int)type))
            (void)res_bytes_attach((int)index, (int)type, method, block, heap_block_size_of(block));   /* the MusyX data: the decoded file is the block's bytes */
    }
    slot->f0 = 1;
    pp_res_slot_fixup(index, 1);
}
