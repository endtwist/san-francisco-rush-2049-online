/*
 * boot_spine — the game's own boot spine: the threads, the queues between them, the decompressor lock, the pad read and the
 * resource endpoints.
 *
 * Hand-ported from the ROM, native C on the typed platform objects of game/native/platform.h: the entry (boot_main, the idle thread id 1
 * priority 2); the VI mode index from osTvType; the idle thread (own priority 0, the main thread id 6 priority 4, then the hardware clock);
 * the main thread (queues, scheduler, game code image, loader thread id 8 priority 3, simulation thread id 5 priority 7, game_late_init, the
 * game thread id 7 priority 5, then waits for message 0xABE and runs the frame_event_dispatch loop); the game thread (game_loop forever); the
 * loader thread; the simulation thread with its pad read; the decompressor lock; LZSS and inflate under the lock; game_loop; the resource
 * request; viTickStart. It also holds the two host resource endpoints the decompressors end in (inflate_rom and the LZSS decoder): their output
 * bytes come from the resources folder (boot_res.c) while the decoder's globals (output pointer, input window, toggles, the source word) and the
 * heap calls are the ROM's.
 *
 * Native: a thread is a static OSThread started by osCreateThread with its entry function; a queue is a static OSMesgQueue with
 * its own message slots (the accessors of boot.h hand them to the units that wait on them). No thread, queue or scheduler client
 * has an N64 address. Dropped because the platform has no counterpart and nothing reads the result: osInitialize and the 16-word
 * cartridge header read of boot_main (no native hardware to initialise), osCreatePiManager (the PI DMA is a loader call), the
 * interrupt mask around viTickStart (the platform switches threads only inside
 * its own calls), the clearing of the game .bss after the code image (the native state starts from the cleared power-on image)
 * and the dead stack slot game_loop stored for an overlay's uninitialised read. The entry's .bss clear is kept (roots_clear_range):
 * it runs again on an NMI reset, over live state. The FCSR write of the main, game and simulation threads (ROM: 0x800049F0 __setfpcsr,
 * 0x01000E00) is fpu_set_fcsr(FCSR_GAME) at the same place: the flush-to-zero mode of the host thread (platform.h).
 *
 * ROM: 0x80000400  bsp_entry
 * ROM: 0x800020F0  bsp_boot_main
 * ROM: 0x800021A4  idle_thread_entry
 * ROM: 0x80002238  main_thread_entry
 * ROM: 0x800024FC  game_thread_entry
 * ROM: 0x80002540  bsp_lock_init
 * ROM: 0x80001DFC  bsp_vi_mode_index
 * ROM: 0x800FD464  bsp_game_loop
 * ROM: 0x800AC75C  loader_thread_entry
 * ROM: 0x800E7808  sim_thread_entry
 * ROM: 0x80097798  bsp_resource_request
 * ROM: 0x800E73D8  bsp_pad_read
 * ROM: 0x80001350  bsp_vi_tick_start
 */
#include "boot.h"
#include <string.h>
#include "boot_platform.h"
#include "native/service_queues.h"
#include "native/kernel_view.h"
#include <stdbool.h>
#include "native/layout.h"
#include "native/array_idx.h"
#include "native/mutex_ids.h"
#include "native/data_section.h"
#include "race/race_seats.h"
#include "native/view_pass.h"

void pp_res_models_mirror_apply(s32 index);
void pp_pak_insert_poll(void);
void pp_ui_dl_begin(void);
GfxCmd *pp_ui_dl_end(void);
void PhysicsObjectList_Update(void);
void pp_view_records_update(void);
void process_inputs(void);
void pp_frame_submit_and_poll_inputs(void);
void pp_playgame_state_change(void);
void pp_RaceStateMachine_Update(void);
void pp_pad_process(void);
void pad_init(void);
void pp_gfx_frame_begin(void);
void frame_event_dispatch(void);
void pp_game_late_init(void);
void UpdateActiveObjects(void);
void pp_controller_missing_ticker(void);
void race_state_update(void);
void race_sim_step(void);
void fe_screen_dispatch(void);
void pp_res_slot_type_init(s32 arg0);
void pp_race_clock_preset(s32 t);
void ui_frame_draw(s32 arg0);
void pp_heap_free_locked(void *payload);
u32 pp_heap_block_size(const void *payload);
void *pp_heap_alloc(Heap *heap, u32 size);
void *pp_heap_alloc_top(Heap *heap, u32 size);
HandleSlot *heap_handle_alloc(Heap *heap, u32 size);
s32 pp_res_slot_find(s32 arg0, s8 arg1);
void pp_res_load(s32 index);
Blit *pp_NewMultiBlit(s16 ulx, s16 uly, const BlitDescriptor *mblit, s16 nblits);
void RemoveBlit(Blit *blit);
void bs_create_scheduler(OSSched *sc, void *stack, s32 pri, u32 mode, u32 fields);
/* ROM: 0x80097798 bsp_resource_request
 * The resource request: a slot of the resource table loaded (reload: load again), async: through the loader thread; kind != 0: a handle
 * allocation; arena: the heap the buffer comes from (NULL: the default heap). The slot index. */
s32 bsp_resource_request(u32 id, u32 reload, u32 async, u32 kind, Heap *arena);

/* thread ids and priorities of the ROM's osCreateThread calls */
#define IDLE_THREAD_ID 1
#define IDLE_THREAD_PRI 2
#define MAIN_THREAD_ID 6
#define MAIN_THREAD_PRI 4
#define LOADER_THREAD_ID 8
#define LOADER_THREAD_PRI 3
#define SIM_THREAD_ID 5
#define SIM_THREAD_PRI 7
#define GAME_THREAD_ID 7
#define GAME_THREAD_PRI 5

/* queue sizes */
#define FRAME_QUEUE_SLOTS 60
#define SMALL_QUEUE_SLOTS 8

/* the frame queue's message that ends the main thread's wait: the first frame has been set up */
#define MSG_FIRST_FRAME 0xABE
/* the sync word game_late_init's caller leaves for the first frame (the threads compare it) */
#define SYNC_MAGIC_START 0xABF
/* the SI event message pad_init registers: a query finished */
#define SI_MSG_QUERY_DONE 5
/* the query is repeated every 30th pad read */
#define PAD_REQUERY_PERIOD 30

/* the game code image: cartridge offset of its compressed stream (its data sections are the game's initial data; the image loader, boot_res.c,
 * loads it at its link address) */
#define GAME_CODE_ROM 0x00B0CB10u
/* the decoder's work area, taken from the heap while a code image or resource is decoded */
#define INFLATE_WORK_BYTES 0x2EE0

/* ---- the platform objects of the spine ------------------------------------ */
static OSThread idle_thread, main_thread, loader_thread, sim_thread, game_thread;

/* the frame request, frame reply, loader lock, loader request and SI event queues are the platform handles of service_queues.h (the units that
 * post to them reach them there too) */
static OSMesgQueue dma_queue, pi_queue, sim_queue, decomp_lock;
static OSMesg dma_slots[SMALL_QUEUE_SLOTS];
static OSMesg pi_slots[SMALL_QUEUE_SLOTS];
static OSMesg sim_slots[SMALL_QUEUE_SLOTS];
static OSMesg decomp_lock_slots[1];

/* the scheduler clients of the main and simulation threads */
static OSScClient frame_client, sim_client;
/* the decompressor lock exists once the first take (or the first init) made it */
static bool decomp_lock_ready;

OSThread *boot_sim_thread(void) { return &sim_thread; }
/* the spine's platform objects for a serializer (native/kernel_view.h) */
OSThread *boot_spine_thread_object(int which)
{
    OSThread *const t[BOOT_KT_COUNT] = { &idle_thread, &main_thread, &loader_thread, &sim_thread, &game_thread };
    return which >= 0 && which < BOOT_KT_COUNT ? t[which] : NULL;
}
OSMesgQueue *boot_spine_decomp_lock_object(void) { return &decomp_lock; }
int boot_spine_decomp_lock_made(void) { return decomp_lock_ready; }
void boot_spine_decomp_lock_restore(int made, int32_t valid, OSMesg token)
{
    decomp_lock_ready = made != 0;
    if (!made) return;
    osCreateMesgQueue(&decomp_lock, decomp_lock_slots, 1);
    decomp_lock_slots[0] = token;
    decomp_lock.validCount = valid;
}
OSMesgQueue *boot_frame_queue(void) { return service_queue(SERVICE_QUEUE_FRAME_REQUEST); }
OSMesgQueue *boot_event_queue(void) { return service_queue(SERVICE_QUEUE_FRAME_REPLY); }
OSMesgQueue *boot_dma_queue(void) { return &dma_queue; }
OSMesgQueue *boot_pi_queue(void) { return &pi_queue; }
OSMesgQueue *boot_loader_ready_queue(void) { return service_queue(SERVICE_QUEUE_LOADER_LOCK); }
OSMesgQueue *boot_loader_request_queue(void) { return service_queue(SERVICE_QUEUE_LOADER_REQUEST); }
OSMesgQueue *boot_sim_queue(void) { return &sim_queue; }
/* pad_init creates it (osCreateMesgQueue with its own slots); the object lives here */
OSMesgQueue *boot_si_message_queue(void) { return service_queue(SERVICE_QUEUE_SI_EVENT); }

static void idle_thread_entry(void *arg);
static void main_thread_entry(void *arg);
static void game_thread_entry(void *arg);
static void loader_thread_entry(void *arg);
static void sim_thread_entry(void *arg);

/* ---- the machine's first code ---------------------------------------------- */
/* ROM: 0x800020F0 boot_main: the idle thread, which gets boot_main's argument */
static void boot_main(void *arg)
{
    osCreateThread(&idle_thread, IDLE_THREAD_ID, idle_thread_entry, arg, NULL, IDLE_THREAD_PRI);
    osStartThread(&idle_thread);
}

/* ROM: 0x80000400 entry: hands over to boot_main (osStartThread of the idle thread does not return while the machine runs) */
#define BSS_START 0x8002E8E0u              /* the boot segment's .bss the entry clears (ROM: 0x80000400..0x80000420), up to the game code image */
#define BSS_END 0x80086A50u                                 /* the original's .bss end (the game code image's link address) */
void bs_sched_bss_clear(void);       /* boot_sched.c */
void pfs_rom_bss_clear(void);        /* boot_pfs_rom.c */
void boot_pfs_bss_clear(void);       /* boot_pfs.c */
void bl_bss_clear(void);             /* boot_libultra.c */
void hw_lock_bss_clear(void);        /* audio/musyx/hw_lock_init.c */
void hw_dma_bss_clear(void);         /* audio/musyx/hw_dma_init.c */
void frame_dl_bss_clear(void);       /* frontend/gfx_frame_begin.c */
void frame_task_bss_clear(void);     /* track/frame_task_submit.c */
void hw_vi_bss_clear(void);      /* native/hw.c */
/* the spine's own platform objects in the cleared range: the five threads (original's 0x80034BA0 idle, 0x80034D50 main, 0x80034690 loader, 0x80034840 simulation,
 * original's 0x800344E0 game), the two DMA completion queues and their slots (0x80035410 / 0x80035428, 0x8002F140 / 0x8002F160), the decompressor lock (0x8002F190,
 * slot original's 0x8002F1A8). Its made flag (0x8002B030) is .data, which the entry does not clear (the IPL3's copy of the boot segment sets it on a reset) */
static void spine_bss_clear(void)
{
    OSThread *const threads[] = { &idle_thread, &main_thread, &loader_thread, &sim_thread, &game_thread };
    for (unsigned i = 0; i < sizeof threads / sizeof threads[0]; i++) kernel_thread_zero(threads[i]);
    service_queue_zero(&dma_queue);
    service_queue_zero(&pi_queue);
    service_queue_zero(&decomp_lock);
    memset(dma_slots, 0, sizeof dma_slots);
    memset(pi_slots, 0, sizeof pi_slots);
    memset(decomp_lock_slots, 0, sizeof decomp_lock_slots);
}
void bsp_entry(void)
{
    /* a cold start or an NMI reset: the state of that range starts at zero, as the ROM's clear leaves it. The model's roots there, then every platform
     * object whose record the original keeps there, through the kernel's reset of the record (kernel_thread_zero / service_queue_zero); boot makes them again */
    roots_clear_range(BSS_START, BSS_END);
    spine_bss_clear();
    bs_sched_bss_clear();
    service_queues_bss_clear();
    hw_vi_bss_clear();
    pfs_rom_bss_clear();
    boot_pfs_bss_clear();
    bl_bss_clear();
    hw_lock_bss_clear();
    hw_dma_bss_clear();
    frame_dl_bss_clear();
    frame_task_bss_clear();
    boot_main(NULL);
}

/* ROM: 0x800021A4 idle thread: drops to priority 0, starts the main thread and becomes the hardware clock */
static void idle_thread_entry(void *arg)
{
    osSetThreadPri(NULL, 0);
    osCreateThread(&main_thread, MAIN_THREAD_ID, main_thread_entry, arg, NULL, MAIN_THREAD_PRI);   /* the main thread gets the idle thread's argument */
    osStartThread(&main_thread);
    boot_os_idle();                            /* ROM: 0x80002218: b . */
}

/* ROM: 0x80001DFC: VI mode index for osTvType: NTSC 1 -> 0, PAL 0 -> 14, MPAL -> 28 */
u32 bsp_vi_mode_index(void)
{
    u32 tv = osTvType;
    return tv == 1 ? 0 : tv == 0 ? 14 : 28;
}

/* ---- the host resource endpoints ---------------------------------------------- */
/* ROM: 0x80006814 inflate_rom (rom, dst, alloc): DEFLATE stream at cartridge address `rom` -> dst; returns the byte
 * count. Decoder globals as the ROM leaves them: the output pointer (dst at entry, dst + n at exit), the source word (rom), the
 * input window and its end (the 4 KB window inflate_window[0]) and the toggle (1); alloc != 0: the 0x2EE0-byte work area comes
 * from the heap (heap_alloc_top of the default heap) and goes back (heap_free_locked), the same allocator calls in the same
 * order. Not reproduced (host decoder): the compressed bytes in the window and the decoder's tables in the work area (scratch
 * the game never reads back). */
static s32 inflate_rom_to(u32 rom, void *dst, u32 alloc)
{
    void *work = NULL;
    const GcResEntry *image = boot_res_code_image(rom);   /* a code image goes to its link address: dst is not used */
    long n;

    outptr = image != NULL ? n64_code_image_place(image, 0) : dst;
    src = rom;
    inptr = inflate_window[0].bytes;
    inend = inflate_window[0].bytes;
    toggle = 1;
    if (alloc)
        work = pp_heap_alloc_top(NULL, INFLATE_WORK_BYTES);
    n = image != NULL ? boot_res_load_code(image) : boot_res_load_by_rom_n64(rom, dst, 0);
    if (n < 0)
        gc_fatal("boot: inflate_rom 0x%06X: no data/code_%06X.bin and no resource with that ROM offset in the resources folder", rom, rom);
    outptr = image != NULL ? n64_code_image_place(image, (u32)n) : (u8 *)dst + n;
    if (alloc)
        pp_heap_free_locked(work);
    return (s32)n;
}

/* ROM: 0x80004AFC (rom, dst): the LZSS decoder. The ROM double-buffers the compressed stream through two 4 KB windows (the refill waits for
 * the pending PI DMA, starts the next one from gLzssSrc into the other window, advances gLzssSrc by 0x1000 and toggles
 * gLzssToggle). The output bytes come from the resources folder; the globals are left as the ROM leaves them: with C compressed
 * bytes read (MANIFEST column 7) there were R = ceil(C / 0x1000) refills, so gLzssSrc = rom + 0x1000 * (R + 1) and
 * gLzssToggle = 1 ^ (R & 1). Returns the bytes written. */
static s32 lzss_decode_to(u32 rom, void *dst)
{
    long n, consumed;
    u32 refills;

    gLzssToggle = 1;
    n = boot_res_load_by_rom_n64(rom, dst, 0);
    if (n < 0)
        gc_fatal("boot: LZSS 0x%06X: no resource with that ROM offset in the resources folder", rom);
    consumed = boot_res_consumed(rom);
    if (consumed <= 0)
        gc_fatal("boot: LZSS 0x%06X: the resources folder has no compressed size for it (MANIFEST.txt from an older "
                 "make_resources.py: rerun tools/playable/make_resources.py)", rom);
    refills = (u32)((consumed + 0xFFF) / 0x1000);
    gLzssSrc = rom + 0x1000u * (refills + 1);
    gLzssToggle = (s32)(1u ^ (refills & 1u));
    return (s32)n;
}

/* ---- the decompressor lock ----------------------------------------------------- */
/* ROM: 0x80002540: create the lock (one token) */
static void bsp_lock_init(void)
{
    decomp_lock_ready = true;
    osCreateMesgQueue(&decomp_lock, decomp_lock_slots, 1);
    osSendMesg(&decomp_lock, NULL, OS_MESG_NOBLOCK);
}

/* ROM: 0x80002598 (block): take the token; 1 taken, 0 busy (non-blocking) */
static s32 bsp_lock_take(s32 block)
{
    if (!decomp_lock_ready)
        bsp_lock_init();
    if (block != 0) {
        osRecvMesg(&decomp_lock, NULL, OS_MESG_BLOCK);
        return 1;
    }
    if (osRecvMesg(&decomp_lock, NULL, OS_MESG_NOBLOCK) == -1)
        return 0;
    return 1;
}

/* ROM: 0x8000262C: give it back */
static void bsp_lock_give(void)
{
    osSendMesg(&decomp_lock, NULL, OS_MESG_NOBLOCK);
}

/* ROM: 0x80002660 lzss_decompress(rom, dst): under the lock; 0 when the lock could not be taken */
s32 bsp_lzss(u32 rom, void *dst)
{
    s32 bytes;

    if (bsp_lock_take(1) == 0)
        return 0;
    bytes = lzss_decode_to(rom, dst);
    bsp_lock_give();
    return bytes;
}

/* ROM: 0x800026C0 inflate_decompress(rom, dst, alloc): under the lock */
s32 bsp_inflate(u32 rom, void *dst, u32 alloc)
{
    s32 bytes;

    if (bsp_lock_take(1) == 0)
        return 0;
    bytes = inflate_rom_to(rom, dst, alloc);
    bsp_lock_give();
    return bytes;
}

/* ---- the main thread (ROM: 0x80002238) ----------------------------------------------- */
static void main_thread_entry(void *arg)
{
    OSMesg message;

    fpu_set_fcsr(FCSR_GAME);            /* ROM: 0x80002250 __setfpcsr(0x01000E00) */
    osCreateMesgQueue(&dma_queue, dma_slots, SMALL_QUEUE_SLOTS);
    osCreateMesgQueue(&pi_queue, pi_slots, SMALL_QUEUE_SLOTS);
    service_queue_create(SERVICE_QUEUE_FRAME_REQUEST);
    service_queue_create(SERVICE_QUEUE_FRAME_REPLY);
    bs_create_scheduler(&sched, 0, 12, bsp_vi_mode_index(), 1);
    inflate_rom_to(GAME_CODE_ROM, NULL, 0);
    osScAddClient(&sched, &frame_client, service_queue(SERVICE_QUEUE_FRAME_REQUEST));
    osCreateThread(&loader_thread, LOADER_THREAD_ID, loader_thread_entry, NULL, NULL, LOADER_THREAD_PRI);
    service_queue_create(SERVICE_QUEUE_LOADER_LOCK);
    osSendMesg(service_queue(SERVICE_QUEUE_LOADER_LOCK), NULL, OS_MESG_BLOCK);
    osStartThread(&loader_thread);
    osCreateThread(&sim_thread, SIM_THREAD_ID, sim_thread_entry, NULL, NULL, SIM_THREAD_PRI);
    osStartThread(&sim_thread);
    pp_game_late_init();
    pp_ui_dl_begin();
    osCreateThread(&game_thread, GAME_THREAD_ID, game_thread_entry, arg, NULL, GAME_THREAD_PRI);   /* the game thread gets the main thread's argument */
    gSyncMagic = SYNC_MAGIC_START;
    osStartThread(&game_thread);
    do {
        osRecvMesg(service_queue(SERVICE_QUEUE_FRAME_REQUEST), &message, OS_MESG_BLOCK);
    } while (*(s16 *)message != MSG_FIRST_FRAME);
    gGameStateFlag = 0;
    (void)pp_ui_dl_end();
    for (;;)
        frame_event_dispatch();
}

/* game thread (ROM: 0x800024FC) */
static void game_thread_entry(void *arg)
{
    (void)arg;
    fpu_set_fcsr(FCSR_GAME);            /* ROM: 0x8000250C __setfpcsr(0x01000E00) */
    for (;;)
        bsp_game_loop();
}

/* ---- game_loop (ROM: 0x800FD464) ------------------------------------------------------- */
/* One pass of the game thread: front end / attract, input, the play-state machine and, in race states, the object / physics /
 * effects / pad updates. frame_loop_state.frames_reset_done is the first-run flag, game_frames the frame counter, gstate the game state bits,
 * gstate_next the previous state, taskcount the gfx tasks in flight (busy-wait), last_input the frame count at the last menu sound
 * start, game_state_flags the menu loop's blit, frame_dl_start <- gfxp (the per-pass display list latch). */
void (*boot_game_loop_hook)(void);   /* HOST (boot.h): NULL in the game */

s32 bsp_game_loop(void)
{
    u32 state;
    u32 elapsed;
    f32 elapsed_f;
    f32 seconds;
    s32 result = 0;

    if (boot_game_loop_hook != NULL)
        boot_game_loop_hook();
    if (frame_loop_state.frames_reset_done == 0) {
        game_frames = 0;
        frame_loop_state.frames_reset_done = 1;
    }
    if (gstate == (u32)gstate_next) {
        pp_frame_submit_and_poll_inputs();
    } else {
        /* wait until no gfx task is in flight (lh / bnel spin: interrupts run) */
        while (taskcount != 0)
            boot_os_spin();
        gfx2p = NULL;
        pp_gfx_frame_begin();
        frame_dl_start = gfxp;
        process_inputs();
    }
    /* seconds since the menu sound started: (retrace count - start) as an unsigned count (cvt.s.w + 2^32 if negative) * tick_len */
    elapsed = sched.retrace_count - (u32)last_input;
    elapsed_f = (f32)(s32)elapsed;
    if ((s32)elapsed < 0)
        elapsed_f = elapsed_f + 4294967296.0f;
    seconds = elapsed_f * tick_len;
    if (300.0f < seconds && (gstate & 0x4000000Fu) == 0) {
        if (game_state_flags == NULL)
            game_state_flags = pp_NewMultiBlit(0, 0, &menu_loop_blit, 1);
    } else if (game_state_flags != NULL) {
        RemoveBlit(game_state_flags);
        game_state_flags = NULL;
    }
    pp_playgame_state_change();
    state = gstate;
    if (state & 0x7C03FFFEu) {
        fe_screen_dispatch();
        state = gstate;
    }
    if ((state & (1u << 21)) || (state & (1u << 22))) {   /* sll 10 / sll 9: bits 21, 22 */
        pp_RaceStateMachine_Update();
        if (walk_disable != 0) {
            UpdateActiveObjects();
            PhysicsObjectList_Update();
            view_pass_enter();   /* the view records and the frame's drawing: what this machine shows (native/view_pass.h) */
            pp_view_records_update();
            ui_frame_draw(0);
            view_pass_leave();
            return 1;   /* the ROM returns 1 here without the frame-counter increment */
        }
    }
    state = gstate;
    if (state & 0x03FC0000u) {
        race_state_update();
        state = gstate;
    }
    if (state == (u32)gstate_next) {
        pp_controller_missing_ticker();
        UpdateActiveObjects();
        PhysicsObjectList_Update();
        view_pass_enter();
        pp_view_records_update();
        ui_frame_draw(0);
        view_pass_leave();
        result = 1;
    }
    game_frames = game_frames + 1;
    return result;
}

/* ---- the loader thread (ROM: 0x800AC75C; id 8, pri 3) ---------------------------------- */
/* Waits for a load request, runs the resource loader on the slot index in loader_slot, then signals that it is idle (the
 * requester waits for that token). */
static void loader_thread_entry(void *arg)
{
    (void)arg;
    service_queue_create(SERVICE_QUEUE_LOADER_REQUEST);
    osSetThreadPri(&loader_thread, LOADER_THREAD_PRI);
    for (;;) {
        osRecvMesg(service_queue(SERVICE_QUEUE_LOADER_REQUEST), NULL, OS_MESG_BLOCK);
        pp_res_load(loader_slot);
        osSendMesg(service_queue(SERVICE_QUEUE_LOADER_LOCK), NULL, OS_MESG_BLOCK);
    }
}

/* ---- pad read (ROM: 0x800E73D8; sim thread, once per retrace) --------------------------- */
/* Under the pad lock (the Controller Pak lock, created on first use): every 30th call re-query the controllers (status goes
 * to the controller status words, then the pak insert poll); start a read on the SI queue; on success fetch the pads and fill
 * the per-controller records (connected, the button bits in the order of the remap table (19 entries), stick x and y, the four
 * trailing bytes cleared), then pp_pad_process. 1 if read. */
#define PAD_BUTTON_BITS 19
#define CONT_PORTS 4

/* the status of the last query into the model's two status members of each port (type; status and error bits) */
static void controller_status_store(const OSContStatus *status)
{
    int port;

    for (port = 0; port < CONT_PORTS; port++) {
        cont_status[port].type = status[port].type;
        cont_status[port].status = status[port].status;
        cont_status[port].errnum = status[port].errnum;
    }
}

/* NEW (the online version's 16 seats, race/race_seats.h): the pad records of ports 4..15 from the host's seat pads, filled as the console's
 * ports are (connected, the remapped button bits, the sticks, the trailing bytes cleared). A port the host gives no pad is disconnected. */
static void seat_pads_read(void)
{
    int port;

    for (port = CONT_PORTS; port < RACE_SEATS; port++) {
        PadState *record = &pads[port];
        u16 buttons;
        s8 x, y;
        int bit;

        record->connected = (u8)(boot_os_seat_pad(port, &buttons, &x, &y) != 0);
        if (pad_calib[port].x == 0) {   /* a seat pad connected from its first read: the stick range a disconnected pad starts with (pad_process) */
            pad_calib[port].x = 70;
            pad_calib[port].y = 70;
        }
        if (record->connected == 0) {
            buttons = 0;
            x = 0;
            y = 0;
        }
        record->buttons = 0;
        for (bit = 0; bit < PAD_BUTTON_BITS; bit++)
            if (remap[bit].hw_button_mask & buttons)
                record->buttons |= 1u << bit;
        record->sx = (u8)x;
        record->sy = y;
        record->unused_a = 0;
        record->unused_b = 0;
        record->throttle = 0;
        record->brake = 0;
    }
}

s32 bsp_pad_read(void)
{
    OSMesg message = NULL;
    OSContPad pad[MAXCONTROLLERS] = { { 0 } };
    OSContStatus status[MAXCONTROLLERS] = { { 0 } };
    u8 requery;
    int port;

    if (siq_created == 0) {
        siq_created = 1;
        mutex_create(MUTEX_PAK);   /* the Controller Pak lock of host.c, made on its first use */
    }
    mutex_take(MUTEX_PAK);
    osRecvMesg(service_queue(SERVICE_QUEUE_SI_EVENT), &message, OS_MESG_NOBLOCK);
    requery = (u8)(requery_cnt + 1);
    requery_cnt = requery;
    if (requery == PAD_REQUERY_PERIOD) {
        osContStartQuery(service_queue(SERVICE_QUEUE_SI_EVENT));
        requery_cnt = 0;
        do {
            osRecvMesg(service_queue(SERVICE_QUEUE_SI_EVENT), &message, OS_MESG_BLOCK);
        } while (*(s16 *)message != SI_MSG_QUERY_DONE);
        osContGetQuery(status);
        controller_status_store(status);
        pp_pak_insert_poll();
    }
    if (osContStartReadData(service_queue(SERVICE_QUEUE_SI_EVENT)) != 0) {
        mutex_give(MUTEX_PAK);
        return 0;
    }
    osRecvMesg(service_queue(SERVICE_QUEUE_SI_EVENT), &message, OS_MESG_BLOCK);
    osContGetReadData(pad);
    mutex_give(MUTEX_PAK);
    for (port = 0; port < CONT_PORTS; port++) {
        PadState *record = &pads[port];
        OSContPad *state = &pad[port];
        bool connected = !(cont_status[port].errnum & CONT_NO_RESPONSE_ERROR) && !(state->errnum & CONT_NO_RESPONSE_ERROR);
        int bit;

        if (connected) {
            if (record->connected == 0)
                record->connected = 1;
        } else if (record->connected != 0) {
            record->connected = 0;
        }
        if (record->connected == 0) {
            state->stick_y = 0;
            state->button = 0;
            state->stick_x = state->stick_y;
        }
        record->buttons = 0;
        for (bit = 0; bit < PAD_BUTTON_BITS; bit++)
            if (remap[bit].hw_button_mask & state->button)
                record->buttons |= 1u << bit;
        record->sx = (u8)state->stick_x;
        record->sy = state->stick_y;
        record->unused_a = 0;
        record->unused_b = 0;
        record->throttle = 0;
        record->brake = 0;
    }
    seat_pads_read();
    pp_pad_process();
    return 1;
}

/* ---- the sim thread (ROM: 0x800E7808; id 5, pri 7) ----------------------------------------- */
/* A scheduler client (queue of 8 slots): per retrace message it drains the queue, reads the pads and, when `running` is set,
 * runs one race simulation step. The original's steps in order: the FPU control word (fpu_set_fcsr, see the file header), the
 * queue (osCreateMesgQueue, 8 slots), pad_init, running = 0, race_clock_preset (0), osScAddClient on the scheduler (the client record is on the
 * original thread's stack, here a static), then the loop: a blocking osRecvMesg, non-blocking ones until the queue is empty (-1), pad_read
 * (0 -> wait again), running == 0 -> wait again, race_sim_step. main_thread_entry creates (id 5, priority 7) and starts it, as the original's
 * main thread does (osCreateThread with this entry); it is the only caller of bsp_pad_read and of
 * race_sim_step, so every pad read and every race step of the game runs on it. A thread entry is started by osCreateThread and never returns:
 * no recording has a call of it (the recorder logs calls of the registry), and the harness cannot run a function that does not return. */
static void sim_thread_entry(void *arg)
{
    OSMesg message;

    (void)arg;
    fpu_set_fcsr(FCSR_GAME);            /* ROM: 0x800E7834 __setfpcsr(0x01000E00) */
    osCreateMesgQueue(&sim_queue, sim_slots, SMALL_QUEUE_SLOTS);
    pad_init();
    running = 0;
    pp_race_clock_preset(0);
    osScAddClient(&sched, &sim_client, &sim_queue);
    for (;;) {
        osRecvMesg(&sim_queue, &message, OS_MESG_BLOCK);
        while (osRecvMesg(&sim_queue, &message, OS_MESG_NOBLOCK) != -1) { }
        if (bsp_pad_read() == 0)
            continue;
        if (running == 0)
            continue;
        race_sim_step();
    }
}

/* ---- resource request (ROM: 0x80097798) ------------------------------------------------- */
/* (id, reload, async, kind, arena) -> slot index. reload == 0: an already-loaded slot for (id, kind) is reused (a slot whose
 * loaded_3 byte is set goes through the models mirror). Otherwise the first free slot of the 64 (its data word is 0) gets a buffer
 * of the resource's size (the table entry of the id, rounded up to 32) from the arena (kind != 0: a handle allocation, else a
 * plain one), the slot's type tables are initialised, then the loader runs: async -> wait for the loader thread to be idle, post
 * the slot to it; else the loader runs here. ["audio_frame_sync" in the musyx batch: the resource loader's front end.] */
#define RES_SLOT_COUNT 64
#define RES_TYPE_COUNT 184
#define RES_SIZE_ALIGN 0x1Fu

s32 bsp_resource_request(u32 id, u32 reload, u32 async, u32 kind, Heap *arena)
{
    s32 slot = -1;
    s32 i;

    if (reload == 0) {
        s32 found = pp_res_slot_find((s32)id, (s8)kind);
        if (found >= 0) {
            if (res_slots[array_idx(found, RES_SLOT_COUNT)].has_object_tables != 0)
                pp_res_models_mirror_apply(found);
            return found;
        }
    }
    for (i = 0; i != RES_SLOT_COUNT; i++) {
        ResSlot *entry = &res_slots[i];
        u32 size;

        if (entry->data != NULL)
            continue;
        entry->f0 = 0;
        entry->loaded = 0;
        entry->active = 0;
        entry->mode = 0;
        entry->type = (u8)id;
        entry->sub = (s8)(u8)kind;
        size = (res_size_table[array_idx(id, RES_TYPE_COUNT)].size + RES_SIZE_ALIGN) & ~RES_SIZE_ALIGN;
        entry->data = (kind & 0xFF) != 0 ? (void *)heap_handle_alloc(arena, size) : pp_heap_alloc(arena, size);   /* the slot (a handle) or the payload */
        entry->block_size = pp_heap_block_size(entry->data);
        pp_res_slot_type_init(i);
        slot = i;
        break;
    }
    if (slot < 0)
        gc_fatal("boot: resource_request(%u): all 64 slots busy (the ROM returns an undefined v0 here)", id);
    if (async) {
        osRecvMesg(service_queue(SERVICE_QUEUE_LOADER_LOCK), NULL, OS_MESG_BLOCK);
        loader_slot = slot;
        osSendMesg(service_queue(SERVICE_QUEUE_LOADER_REQUEST), NULL, OS_MESG_BLOCK);
    } else {
        pp_res_load(slot);
    }
    return slot;
}

/* ROM: 0x80001350 viTickStart: restart the frame-time measure: last tick = the retrace count, delta = elapsed = 2 fields of seconds */
void bsp_vi_tick_start(void)
{
    f32 delta = 2.0f * tick_len;

    gViLastTick = (s32)sched.retrace_count;
    tick_dt = delta;
    timer_sec = delta;
}
