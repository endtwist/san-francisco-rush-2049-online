/*
 * dma_list_next — starts the next request of the current DMA list.
 *
 * The list descriptor is the model's pi_list: the active flag, the request count, the index of the
 * next request and the request array (entries of size, source word and RAM address),
 * and dma_list_done, the list's completion queue. If requests remain, it advances the index and starts
 * a PI read (the loaders' cartridge read, then the completion message) for that
 * entry, completing into the DMA thread's queue, and returns 1. The request record the completion message
 * names is pi_io_message, filled as osPiStartDma fills it: a read of high priority, the DMA thread's queue, the
 * destination and source words and the size of the request, no cartridge handle. When the list is exhausted it returns 0 without
 * starting anything.
 *
 * The source word of a request is the device address of the read. The PI reads the cartridge at the low 28 bits of any device address (it ORs
 * in the cartridge segment), so the word is the cartridge word of those bits (a SampleSource, nl_samplebank.h): one inside the sample bank is a
 * bank offset, which the cartridge read serves at the bank's cartridge base plus that offset. Any other word (a sample whose directory word never
 * received the bank's base: 0x100, the codebook of sample 0) names no byte of the bank: no device answers the read and the destination is
 * zero-filled.
 *
 * NEW (the online version): the sample reads are the view's (what the listener hears decides which samples stream in), so the read's host
 * allocation goes to the view zone (view_alloc_enter).
 *
 * ROM: 0x8008ABE4 (144 bytes)
 */
#include <string.h>
#include "native/types.h"
#include "native/layout.h"
#include "native/service_queues.h"
#include "native/loaders/nl_samplebank.h"
#include "native/view_pass.h"

#define PI_MESSAGE_READ 0x0Bu   /* the request record's type for a cartridge read (libultra OS_MESG_TYPE_DMAREAD) */
#define PI_PRIORITY_HIGH 1u      /* its priority (OS_MESG_PRI_HIGH) */

int boot_res_pi_read_n64(u32 rom, void *dst, u32 len);   /* game/boot/boot_res.c: the cartridge read of the loaders into the game's memory block */
s32 pp_dma_list_next(void);

s32 pp_dma_list_next(void)
{
    const PiRequest *request;
    NlSampleSource source;
    u32 index;

    if (pi_list.next < pi_list.count) {
        index = pi_list.next;
        pi_list.next = (u16)(index + 1);
        request = &pi_list.requests[index];
        pi_io_message.type = PI_MESSAGE_READ;
        pi_io_message.pri = PI_PRIORITY_HIGH;
        pi_io_message.ret_queue = service_queue(SERVICE_QUEUE_DMA);
        pi_io_message.dram_addr = request->dst;
        pi_io_message.dev_addr = request->src;
        pi_io_message.size = request->length;
        pi_io_message.pi_handle = 0;
        source = nl_sample_source_from_word(&nl_sample_bank, SAMPLE_WORD_CART_TAG | (request->src & SAMPLE_WORD_CART_OFFSET));
        if (source.kind != SRC_BANK) {
            memset(request->dst, 0, request->length);
        } else {
            u32 cart = nl_sample_bank.rom_base + source.offset;
            int rc;

            view_alloc_enter();   /* the read's bounce buffer: view side, the samples follow the listener (native/view_pass.h) */
            rc = boot_res_pi_read_n64(cart, request->dst, request->length);
            view_alloc_leave();
            if (rc != 0)
                gc_fatal("dma_list_next: cartridge range 0x%06X..0x%06X (%u bytes) is not served", cart, cart + request->length, request->length);
        }
        osSendMesg(pi_io_message.ret_queue, &pi_io_message, OS_MESG_NOBLOCK);
        return 1;
    }
    return 0;
}
