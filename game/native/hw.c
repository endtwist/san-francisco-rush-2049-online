/*
 * hw.c -- the devices of the machine as native platform code (see hw.h): the video interface with its manager thread
 * (viMgrMain), the RSP / RDP task interface, the PI manager and its DMA, the interrupt and COMPARE registers and osInitialize.
 *
 * ROM: 0x80006A30  osCreateViManager
 * ROM: 0x80006BB0  viMgrMain
 * ROM: 0x80006D40  osViSetMode
 * ROM: 0x80006DA0  osViBlack
 * ROM: 0x80006ED0  osViSetEvent (the context write, installed as the platform's osViSetEvent)
 * ROM: 0x800071D0  osSetIntMask
 * ROM: 0x80007590  osViSwapBuffer
 * ROM: 0x80007730  osSpTaskYielded
 * ROM: 0x80007790  osViGetCurrentFramebuffer
 * ROM: 0x800077D0  osViGetNextFramebuffer
 * ROM: 0x80007810  osWritebackDCacheAll
 * ROM: 0x8000794C  osSpTaskLoad
 * ROM: 0x80007AB4  osSpTaskStartGo
 * ROM: 0x80007B00  osDpSetNextBuffer
 * ROM: 0x80007B80  osSpTaskYield
 * ROM: 0x80007D20  osViSetSpecialFeatures
 * ROM: 0x80007E80  osInitialize
 * ROM: 0x800081D0  osPiReadIo
 * ROM: 0x80008210  osCreatePiManager
 * ROM: 0x80008630  osPiStartDma
 * ROM: 0x8000C4B0  __osDisableInt
 * ROM: 0x8000C520  __osRestoreInt
 * ROM: 0x8000C540  __osViInit (the context part)
 * ROM: 0x8000C670  __osViSwapContext (the context part)
 * ROM: 0x8000FB90  __osSetCompare
 *
 * The state the ROM kept in its data (the two VI contexts, the VI and PI manager records, the queues and their slot buffers, the
 * event messages) is private to this file: no other code reads it. The registers the ROM programs (the VI registers, the SP and DP
 * registers) are the host's: the present hook sees the frame buffer and the mode, the sp_task hook the started task.
 */
#include "native/types.h"
#include "native/hw.h"
#include "native/kernel_view.h"
#include "native/gbi.h"

#include <stdint.h>
#include <string.h>

static HwDevices s_dev;

static void stat(HwStat what)
{
    if (s_dev.stat) s_dev.stat(what);
}

/* an audio task's command list goes to the host mixer (audio_task_hand_off, from osSpTaskStartGo), which counts it here */
static void audio_task_stat(void) { stat(HW_STAT_AUDIO_TASK); }

void (*hw_gfx_task_submitted)(const OSScTask *task);

void hw_devices_set(const HwDevices *d)
{
    if (d) s_dev = *d; else memset(&s_dev, 0, sizeof s_dev);
    audio_set_stat_hook(s_dev.stat ? audio_task_stat : NULL);
}

/* ======================================================================== the video interface */
#define VI_STATE_MODE_UPDATE 0x01u          /* osViSetMode */
#define VI_STATE_SPECIAL_UPDATE 0x08u       /* osViSetSpecialFeatures */
#define VI_STATE_BUFFER_UPDATE 0x10u        /* osViSwapBuffer */
#define VI_STATE_BLACK 0x20u                /* osViBlack; also the state of osViInit's first context */
#define VI_NO_FRAMEBUFFER 0x80000000u       /* the origin of a context that shows nothing yet */
#define VI_RETRACE_MESSAGE 13               /* OS_MESG_TYPE_VRETRACE: the video manager's message for the VI event */
#define VI_COUNTER_MESSAGE 14               /* OS_MESG_TYPE_COUNTER: ... and for the COUNT == COMPARE event */

/* libultra's __OSViContext: what the video manager shows now (current) and what the program has set for the next swap (next) */
typedef struct ViContext {
    uint16_t state;
    uint16_t retrace_count;                 /* retraces between the messages sent to msgq */
    uint32_t framep;                        /* display address of the frame buffer */
    const OSViMode *modep;
    uint32_t control;                       /* VI_CONTROL: the mode's ctrl, then the special feature bits */
    OSMesgQueue *msgq;                      /* osViSetEvent */
    OSMesg msg;
} ViContext;

static ViContext s_vi_context[2];
static ViContext *s_vi_curr = &s_vi_context[0];
static ViContext *s_vi_next = &s_vi_context[1];
static uint16_t s_vi_retrace_countdown;
static int s_vi_manager_started;
static OSThread s_vi_thread;
static OSMesgQueue s_vi_queue;
static OSMesg s_vi_slots[5];
static const uint16_t s_vi_event_message = VI_RETRACE_MESSAGE;
static const uint16_t s_counter_event_message = VI_COUNTER_MESSAGE;

/* the entry's .bss clear on a reset (boot/boot_spine.c bsp_entry): the video manager's thread (original's 0x800354F0), its queue and slots (0x800366A0 / 0x800366B8)
 * and the retrace countdown (original's 0x80036700) to zero. Its active flag (__osViDevMgr, 0x8002C330) and the two contexts (0x8002C400) are .data, which the
 * entry does not clear (the IPL3's copy of the boot segment sets them on a reset). */
void hw_vi_bss_clear(void)
{
    kernel_thread_zero(&s_vi_thread);
    service_queue_zero(&s_vi_queue);
    memset(s_vi_slots, 0, sizeof s_vi_slots);
    s_vi_retrace_countdown = 0;
}

/* __osViSwapContext: the registers it programs from the pending context (frame buffer origin, mode) are the present hook; then
 * the pending context becomes the current one and the old current one is the pending one with the new contents */
static void vi_swap_context(void)
{
    ViContext *next = s_vi_next;
    ViContext *curr = s_vi_curr;
    if (s_dev.present && next->framep) s_dev.present(s_dev.user, next->framep, next->modep);
    s_vi_curr = next;
    s_vi_next = curr;
    *curr = *next;
    stat(HW_STAT_SWAP);
}

/* __osViInit: both contexts cleared, the pending one showing nothing in black with the mode of the TV standard (0 PAL, 2 MPAL,
 * else NTSC LAN1); the VI register writes and the wait for the current line below 11 are the hardware's */
static void vi_init(void)
{
    const OSViMode *mode;
    memset(s_vi_context, 0, sizeof s_vi_context);
    s_vi_curr = &s_vi_context[0];
    s_vi_next = &s_vi_context[1];
    s_vi_next->retrace_count = 1;
    s_vi_curr->retrace_count = 1;
    s_vi_next->framep = VI_NO_FRAMEBUFFER;
    s_vi_curr->framep = VI_NO_FRAMEBUFFER;
    mode = osTvType == 0 ? &vi_default_modes[0] : osTvType == 2 ? &vi_default_modes[1] : &vi_default_modes[2];
    s_vi_next->modep = mode;
    s_vi_next->state = VI_STATE_BLACK;
    s_vi_next->control = mode->ctrl;
    vi_swap_context();
}

/* viMgrMain (thread body): every VI event swaps the pending context in and, every retrace_count of them, sends the program's
 * retrace message; the COUNTER event runs the timer list */
static void vi_manager_main(void *arg)
{
    (void)arg;
    s_vi_retrace_countdown = s_vi_curr->retrace_count;
    if (s_vi_retrace_countdown == 0) s_vi_retrace_countdown = 1;
    for (;;) {
        const uint16_t *message = NULL;

        osRecvMesg(&s_vi_queue, (OSMesg *)&message, OS_MESG_BLOCK);
        if (*message == VI_RETRACE_MESSAGE) {
            vi_swap_context();
            s_vi_retrace_countdown = (uint16_t)(s_vi_retrace_countdown - 1);
            if (s_vi_retrace_countdown == 0) {
                const ViContext *shown = s_vi_curr;
                if (shown->msgq != NULL) osSendMesg(shown->msgq, shown->msg, OS_MESG_NOBLOCK);
                s_vi_retrace_countdown = shown->retrace_count;
            }
        } else if (*message == VI_COUNTER_MESSAGE) {
            if (s_dev.timer_interrupt) s_dev.timer_interrupt();
        }
    }
}

/* osViSetEvent: the pending context's retrace message queue, message and retrace count (the platform's osViSetEvent calls this
 * once the video manager exists) */
static void vi_set_event(OSMesgQueue *mq, OSMesg msg, uint32_t retrace_count)
{
    s_vi_next->msgq = mq;
    s_vi_next->msg = msg;
    s_vi_next->retrace_count = (uint16_t)retrace_count;
}

/* osCreateViManager: the manager thread (priority `pri`, started at once: the caller runs at `pri` while it does) on its queue, the
 * VI and COUNTER events routed to it, the contexts initialised */
void osCreateViManager(OSPri pri)
{
    OSPri old_priority = -1;
    OSPri my_priority;

    if (s_vi_manager_started) return;
    if (s_dev.timers_init) s_dev.timers_init();
    osCreateMesgQueue(&s_vi_queue, s_vi_slots, 5);
    osSetEventMesg(OS_EVENT_VI, &s_vi_queue, (OSMesg)(uintptr_t)&s_vi_event_message);
    osSetEventMesg(OS_EVENT_COUNTER, &s_vi_queue, (OSMesg)(uintptr_t)&s_counter_event_message);
    my_priority = osGetThreadPri(NULL);
    if (my_priority < pri) {
        old_priority = my_priority;
        osSetThreadPri(NULL, pri);
    }
    s_vi_manager_started = 1;
    video_set_event_hook = vi_set_event;
    osCreateThread(&s_vi_thread, 0, vi_manager_main, NULL, NULL, pri);
    vi_init();
    osStartThread(&s_vi_thread);
    if (old_priority != -1) osSetThreadPri(NULL, old_priority);
}

/* the video manager for a serializer (kernel_view.h) */
void hw_vi_view(ViView *v)
{
    v->started = s_vi_manager_started;
    v->context[0] = &s_vi_context[0];
    v->context[1] = &s_vi_context[1];
    v->curr = s_vi_curr;
    v->next = s_vi_next;
    v->retrace_countdown = s_vi_retrace_countdown;
    v->thread = &s_vi_thread;
    v->queue = &s_vi_queue;
    v->retrace_message = &s_vi_event_message;
    v->counter_message = &s_counter_event_message;
}

void hw_vi_context(const void *context, uint16_t *state, uint16_t *retrace_count, uint32_t *framep, const struct OSViMode **modep, uint32_t *control,
                       OSMesgQueue **msgq, OSMesg *msg)
{
    const ViContext *c = (const ViContext *)context;
    *state = c->state;
    *retrace_count = c->retrace_count;
    *framep = c->framep;
    *modep = c->modep;
    *control = c->control;
    *msgq = c->msgq;
    *msg = c->msg;
}

/* the differential harness (kernel_view.h): context k as a recorded state holds it, and which context is current */
void hw_vi_context_restore(int k, uint16_t state, uint16_t retrace_count, uint32_t framep, const OSViMode *modep, uint32_t control)
{
    ViContext *c = &s_vi_context[k & 1];
    c->state = state;
    c->retrace_count = retrace_count;
    c->framep = framep;
    c->modep = modep;
    c->control = control;
}

void hw_vi_current_restore(int curr)
{
    s_vi_curr = &s_vi_context[curr & 1];
    s_vi_next = &s_vi_context[(curr & 1) ^ 1];
}

/* osViSetMode: the pending context gets the mode and its control word */
void osViSetMode(const OSViMode *mode)
{
    s_vi_next->modep = mode;
    s_vi_next->state = VI_STATE_MODE_UPDATE;
    s_vi_next->control = s_vi_next->modep->ctrl;
}

/* osViBlack: the pending context shows black (or not) from the next swap */
void osViBlack(uint8_t active)
{
    if (active) s_vi_next->state = (uint16_t)(s_vi_next->state | VI_STATE_BLACK);
    else s_vi_next->state = (uint16_t)(s_vi_next->state & ~VI_STATE_BLACK);
}

/* osViSwapBuffer: the pending context shows this frame buffer from the next swap */
void osViSwapBuffer(uint32_t framebuffer)
{
    s_vi_next->framep = framebuffer;
    s_vi_next->state = (uint16_t)(s_vi_next->state | VI_STATE_BUFFER_UPDATE);
}

uint32_t osViGetCurrentFramebuffer(void) { return s_vi_curr->framep; }
uint32_t osViGetNextFramebuffer(void) { return s_vi_next->framep; }

/* osViSetSpecialFeatures: the pending context's control bits per request (1 / 2 gamma on / off 8, 4 / 8 gamma dither 4, 0x10 / 0x20
 * divot 0x10, 0x40 dither filter on: |0x10000 and ~0x300, 0x80 off: ~0x10000 and the mode's ctrl & 0x300), then the update bit.
 * The interrupt mask save and restore around it is processor state. */
void osViSetSpecialFeatures(uint32_t func)
{
    uint32_t control = s_vi_next->control;

    if (func & 1) control |= 8;
    if (func & 2) control &= ~8u;
    if (func & 4) control |= 4;
    if (func & 8) control &= ~4u;
    if (func & 0x10) control |= 0x10;
    if (func & 0x20) control &= ~0x10u;
    if (func & 0x40) {
        control |= 0x10000u;
        control &= ~0x300u;
    }
    if (func & 0x80) {
        control &= 0xFFFEFFFFu;
        control |= s_vi_next->modep->ctrl & 0x300u;
    }
    s_vi_next->control = control;
    s_vi_next->state = (uint16_t)(s_vi_next->state | VI_STATE_SPECIAL_UPDATE);
}

/* ======================================================================== the RSP and the RDP */
/* osSpTaskLoad (_VirtualToPhysicalTask) copies the task's OSTask into the RSP's own record, its address words made physical as
 * osVirtualToPhysical makes them (KSEG0 / KSEG1 masked to the physical address; any other address would need a TLB entry, and the game maps
 * none: 0xFFFFFFFF), a zero word left zero. A yielded task resumes from its yield buffer: its data is the yield buffer, the task's yielded flag
 * is cleared, and a loadable microcode is the word the yield saved at the end of the buffer. The record then goes to DMEM and the boot microcode to
 * IMEM, which is the host RSP's part (osSpTaskStartGo). The host RSP never yields a task (tasks complete atomically, osSpTaskYielded answers 0), so
 * the yield buffer keeps its .bss zero and the saved microcode word reads 0. */
#define OS_TASK_YIELDED 0x1u
#define OS_TASK_LOADABLE 0x4u
static RspTask s_rsp_task;

RspTask *hw_rsp_task(void)
{
    return &s_rsp_task;
}

static uint32_t task_physical(uint32_t address)
{
    if (address == 0)
        return 0;
    if (address >> 30 == 2)         /* KSEG0 or KSEG1, the unmapped segments */
        return address & 0x1FFFFFFFu;
    return 0xFFFFFFFFu;
}

void osSpTaskLoad(OSScTask *task)
{
    RspTask *t = &s_rsp_task;

    t->type = task->task_type;
    t->flags = task->task_flags;
    t->ucode_boot = task->ucode_boot;
    t->ucode_boot_size = task->ucode_boot_size;
    t->ucode = task_physical(task->ucode);
    t->ucode_size = task->ucode_size;
    t->ucode_data = task_physical(task->ucode_data);
    t->ucode_data_size = task->ucode_data_size;
    t->dram_stack = task_physical(task->dram_stack);
    t->dram_stack_size = task->dram_stack_size;
    t->output_buff = task_physical(task->rdp_buffer);
    t->output_buff_size = task_physical(gfx_address_of(task->rdp_size));
    t->data_ptr = task_physical(task->data_ptr);
    t->data_size = task->data_size;
    t->yield_data_ptr = task_physical(task->yield_data_ptr);
    t->yield_data_size = task->yield_data_size;
    if (t->flags & OS_TASK_YIELDED) {
        t->ucode_data = t->yield_data_ptr;
        t->ucode_data_size = t->yield_data_size;
        task->task_flags &= ~OS_TASK_YIELDED;
        if (t->flags & OS_TASK_LOADABLE)
            t->ucode = 0;           /* the yield buffer's last word: never written (see above) */
    }
}

/* osSpTaskStartGo: a graphics task goes to the host (the sp_task hook); an audio task is the host mixer's: the RSP part of the hardware layer
 * (hw_task_rsp_run) hands it the task's command list (the mixer's sink counts it). The completion event follows at the next hardware step (a
 * graphics task's RDP part right after). */
void hw_task_rsp_run(const OSScTask *task);     /* game/audio/musyx/hw_task_submit.c */
void osSpTaskStartGo(OSScTask *task)
{
    uint32_t type = task->task_type;

    if (type == 2) {
        hw_task_rsp_run(task);
    } else {
        if (type == 1) stat(HW_STAT_GFX_TASK);
        if (s_dev.sp_task) s_dev.sp_task(s_dev.user, task, type);
    }
    hw_sp_started(type);
}

/* osSpTaskYielded: the SP status YIELDED bit is never set (tasks complete atomically), and TASKDONE is clear: no flag change */
int32_t osSpTaskYielded(OSScTask *task)
{
    (void)task;
    return 0;
}

void osSpTaskYield(void)
{
}

/* osDpSetNextBuffer: the DPC registers; the DP is never busy */
int32_t osDpSetNextBuffer(uint32_t buffer, uint64_t size)
{
    (void)buffer;
    (void)size;
    return 0;
}

/* ======================================================================== the PI */
#define PI_ACCESS_TOKEN_MESSAGE 0
#define PI_EVENT_MESSAGE ((OSMesg)(uintptr_t)0x22222222u)
#define CART_PHYSICAL_BASE 0x10000000u
#define CART_PHYSICAL_END 0x10C00000u       /* the cartridge is 12 MB */

static int s_pi_manager_started;
static int s_pi_access_queue_made;
static OSMesgQueue *s_pi_cmd_queue;
static OSMesgQueue s_pi_event_queue;
static OSMesg s_pi_event_slots[1];
static OSMesgQueue s_pi_access_queue;
static OSMesg s_pi_access_slots[1];

/* osCreatePiManager: the command queue, the event queue of the PI interrupt and the access queue (made once, holding its one
 * token). DMA requests are served synchronously by osPiStartDma, so the manager thread (__osDevMgrMain) never has work. */
void osCreatePiManager(OSPri pri, OSMesgQueue *cmd_queue, OSMesg *cmd_buffer, int32_t cmd_count)
{
    (void)pri;
    if (s_pi_manager_started) return;
    osCreateMesgQueue(cmd_queue, cmd_buffer, cmd_count);
    osCreateMesgQueue(&s_pi_event_queue, s_pi_event_slots, 1);
    if (!s_pi_access_queue_made) {
        s_pi_access_queue_made = 1;
        osCreateMesgQueue(&s_pi_access_queue, s_pi_access_slots, 1);
        osSendMesg(&s_pi_access_queue, (OSMesg)(uintptr_t)PI_ACCESS_TOKEN_MESSAGE, OS_MESG_NOBLOCK);
    }
    osSetEventMesg(OS_EVENT_PI, &s_pi_event_queue, PI_EVENT_MESSAGE);
    s_pi_manager_started = 1;
    s_pi_cmd_queue = cmd_queue;
}

/* the PI manager for a serializer (kernel_view.h) */
void hw_pi_view(PiView *v)
{
    v->started = s_pi_manager_started;
    v->access_queue_made = s_pi_access_queue_made;
    v->cmd_queue = s_pi_cmd_queue;
    v->event_queue = &s_pi_event_queue;
    v->access_queue = &s_pi_access_queue;
}

/* the differential harness (kernel_view.h): the manager and the access queue as a recorded state has them (__osPiDevMgr.active and
 * __osPiAccessQueueEnabled); an access queue the state holds as made is made here, holding its token, as osCreatePiManager makes it */
void hw_pi_restore(int started, int access_queue_made)
{
    s_pi_manager_started = started;
    if (access_queue_made && !s_pi_access_queue_made) {
        osCreateMesgQueue(&s_pi_access_queue, s_pi_access_slots, 1);
        osSendMesg(&s_pi_access_queue, (OSMesg)(uintptr_t)PI_ACCESS_TOKEN_MESSAGE, OS_MESG_NOBLOCK);
    }
    s_pi_access_queue_made = access_queue_made;
}

/* whether the PI manager runs (the differential harness: dc_pi.h) */
int hw_pi_started(void) { return s_pi_manager_started; }

/* osPiStartDma: the request record as libultra fills it, the transfer from the cartridge at once, the completion message to mq.
 * The PI manager's DMA routine writes PI_CART_ADDR = (handle base 0xB0000000 | devAddr) & 0x1FFFFFFF: the cartridge offset is
 * devAddr & 0x0FFFFFFF for a plain offset and for the KSEG1 address MusyX's sample streaming builds; the message keeps the
 * caller's devAddr. */
int32_t osPiStartDma(OSIoMesg *mb, int32_t pri, int32_t direction, uint32_t dev_addr, void *dram, uint32_t nbytes, OSMesgQueue *mq)
{
    if (!s_pi_manager_started) return -1;
    mb->hdr.type = direction == OS_READ ? 0xB : 0xC;
    mb->hdr.pri = (uint8_t)pri;
    mb->hdr.retQueue = mq;
    mb->dramAddr = dram;
    mb->devAddr = dev_addr;
    mb->size = nbytes;
    mb->piHandle = NULL;
    if (direction == OS_READ) {
        const uint32_t rom = dev_addr & 0x0FFFFFFFu;
        int rc;

        stat(HW_STAT_PI_DMA);
        rc = s_dev.cart_read ? s_dev.cart_read(rom, dram, nbytes) : -1;
        if (rc != 0)
            gc_fatal("boot: PI DMA cartridge 0x%06X..0x%06X (devAddr 0x%08X, %u bytes): %s", rom, rom + nbytes, dev_addr, nbytes,
                     rc == -3 ? "the range is code (text / ucode), which the resources folder does not ship"
                              : "no resources-manifest entry serves this range");
    }
    osSendMesg(mq, mb, OS_MESG_NOBLOCK);
    return 0;
}

/* osPiReadIo -> __osPiRawReadIo: *data = the word at (osRomBase | devAddr | 0xA0000000), returns 0. Inside the cartridge the word
 * comes from the resources folder; past its end the PI bus returns open-bus data, the low 16 bits of the address in both halves
 * (the game reads 16 words past the end at boot into a local it never reads). */
int32_t osPiReadIo(uint32_t dev_addr, uint32_t *data)
{
    const uint32_t physical = (osRomBase | dev_addr | 0xA0000000u) & 0x1FFFFFFFu;   /* osRomBase: the cartridge domain 1 base the boot information gives */
    uint32_t word;

    if (physical >= CART_PHYSICAL_BASE && physical < CART_PHYSICAL_END) {
        const uint32_t rom = physical - CART_PHYSICAL_BASE;

        if (!s_dev.cart_read_word || s_dev.cart_read_word(rom, &word) != 0)
            gc_fatal("boot: osPiReadIo cartridge 0x%06X..0x%06X: no resources-manifest entry serves it", rom, rom + 4);
    } else {
        word = (physical & 0xFFFFu) | (physical & 0xFFFFu) << 16;
    }
    *data = word;
    return 0;
}

/* ======================================================================== the processor */
uint64_t os_clock_rate = 62500000ull;

/* osInitialize (what the program can observe of it): osClockRate = osClockRate * 3 / 4, osViClock by the TV standard (PAL 0:
 * 0x02F5B2D2, MPAL 2: 0x02E6025C, else NTSC 0x02E6D354). The coprocessor, TLB and SP register set-up, the exception vectors, the
 * PIF handshake and the clock-rate probe are hardware that nothing on the host executes or reads. */
void osInitialize(void)
{
    os_clock_rate = os_clock_rate * 3u / 4u;
    video_clock = (int32_t)(osTvType == 0 ? 0x02F5B2D2u : osTvType == 2 ? 0x02E6025Cu : 0x02E6D354u);
}

/* __osDisableInt / __osRestoreInt / osSetIntMask: Status.IE and the interrupt mask. Hardware events are only delivered when a
 * thread waits or spins (never inside a disable / restore pair), so they have no further effect; the previous IE bit is 1 in
 * thread context. */
uint32_t __osDisableInt(void) { return 1; }
void __osRestoreInt(uint32_t mask) { (void)mask; }
uint32_t osSetIntMask(uint32_t mask) { (void)mask; return 0; }

/* __osSetCompare: mtc0 Compare (writing it also clears a pending timer interrupt) */
void __osSetCompare(uint32_t value)
{
    hw_set_compare(value);
}

/* cache operations vanish */
void osWritebackDCacheAll(void)
{
}
void osInvalDCache(void *p, s32 length) { (void)p; (void)length; }
void osInvalICache(void *p, s32 length) { (void)p; (void)length; }
void osWritebackDCache(void *p, s32 length) { (void)p; (void)length; }
