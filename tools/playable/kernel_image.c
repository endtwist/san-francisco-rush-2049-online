/* tools/playable/kernel_image.c — the platform objects of the native build in the G-ram image, in the original's layouts.
 *
 * Included by run.c (GC_NATIVE). The native kernel (game/native/platform.c, hw.c) keeps its threads, message queues, event table
 * and video manager in host objects; the original keeps them in RDRAM, where the reference build (game/boot/boot_os.c and the libultra
 * ports at c6757b7a) maintains them as follows, and kernel_image_write puts the native state there the same way:
 *   OSThread (0x1B0 bytes): +0 next, +8 queue: 0 (the reference keeps waiters host-side), +4 priority, +0xC tlnext (the active list: every
 *     thread, the last created first, ending at __osThreadTail 0x8002C3D0), +0x10 state (1 stopped, 2 runnable, 4 running, 8 waiting),
 *     +0x12 flags 0, +0x14 id, +0x18 fp 0. The saved register context (+0x20..+0x1AF) has no native equivalent: gram_native_exclusions.tsv.
 *     __osActiveQueue 0x8002C3DC = the last created thread, __osRunningThread 0x8002C3E0 = the thread that holds the processor.
 *   OSMesgQueue (0x18 bytes): mtqueue, fullqueue = __osThreadTail (waiters are host-side in the reference too), validCount, first,
 *     msgCount, msg (the buffer's address), and the msgCount message words of the buffer.
 *   __osEventStateTab 0x80036710: per event the queue and the message osSetEventMesg gave it.
 *   __osViDevMgr 0x8002C330 (active 1, thread, cmd and event queue, the rest 0), the event messages 0x800366D0 (13) / 0x800366E8 (14),
 *     the two __OSViContext records 0x8002C400 / 0x8002C430 (0x30 bytes: state, retraceCount, framep, modep, control, msgq, msg, the x and
 *     y scale records 0), __osViCurr / __osViNext 0x8002C460 / 0x8002C464, viMgrMain's retrace countdown 0x80036700 (u16).
 *   the custom VI modes of bv_mode_build 0x8002EC00 / 0x8002EC50 (OSViMode), bsp_lock_init's flag 0x8002B030 (u8),
 *   osViClock 0x8002C368, __osAiNeedsAlign 0x8002C3C0 (u8), __osContPifRam 0x80037AA0 (64 bytes), the timer list sentinel
 *     __osBaseTimer 0x80037C30 (next, prev, interval u64, value u64, mq, msg).
 *   A pointer to a local of a thread (a message that names a record on the sender's stack) has no N64 address natively: it is written as
 *   0x80800000, and gram_mask.h's stackptr ranges compare such a word as equal to the reference's shadow-stack address.
 * The shipped data sections (kernel_image_rom_fill): the original's loads copy every byte of a data section into RDRAM; the native loads put a section's
 *   bytes into the roots and members that lie in it (game/native/data_section.c) and keep the rest nowhere (the code that reads them holds the values
 *   as C constants: strings, float literals, jump tables, padding of records). The image shows those bytes as the loads left them: every byte of a
 *   loaded data section that no root member, heap, loader run, resource object or frame block holds (nothing in the native state can write it) takes
 *   the shipped value; a byte the native state holds is exported from it, and a code range a load cleared is not filled.
 *   gViewportOffsetXExtra[3].word1, the mode in force: the page source writes the union's u32 (the low half of the host pointer .mode); the image
 *   writes the original's word, the address of the buffer (0x8002EC00 / 0x8002EC50), as the serializer's codec does (n64_ser.c CODEC_VI_MODE).
 *   outptr, inflate_rom's output pointer: natively a place of the byte run that stands for a code image's output (n64_code_image_place); the image
 *   writes the original's word, the image's address + the offset.
 *   The resources a slot holds (res_typed_image): the page source writes a resource's byte runs; its typed records (OBHD, TXHD, PLHD, the chunk table,
 *   the paths) have no byte run, so the image writes the resource as its loader serializes it.
 *   The Controller Pak library's state (boot_pfs.c statics): __osPfsPifRam 0x80037F60, __osMotorPifBuf 0x80037B30 (4 x 64), __osPfsLastChannel 0x8003C4C0,
 *   the inode cache 0x80037CB0 (128 u16) with its channel 0x8003C4D0 and bank byte 0x8003C4D4.
 *   A pointer member of a root or a heap record that names a platform object (kernel_image_ptr_fix): the page source writes 0, the image the object's
 *   reference address below.
 * The reference address of each native object is the table below (the object the original creates at that address, in the same order).
 * kernel_image_hook gives n64_map the same addresses while the image is composed (pointer members of the native state that name these
 * objects, OSSched.interrupt_queue for one), and only then: the game's own address map is untouched. */
#include "../tools/native/harness/n64_ser.h"
#include "native/kernel_view.h"
#include "native/service_queues.h"
#include "../../game/audio/musyx/musyx_os.h"
#include "boot_libultra.h"
#include "boot_vi.h"
#include "../../game/core/test/rdram_mirror.h"   /* the memory image of the test and export tools (gc_r* / gc_w*, dumps, fixtures) */
#include "native/data_section.h"
#include "native/heap.h"
#include "native/gbi.h"
#include "native/res_typed.h"

extern OSMesgQueue hw_dma_queue;
struct PfsInode;
uint8_t *boot_pfs_pif_block(void);
uint8_t *boot_pfs_motor_block(int32_t channel);
int32_t *boot_pfs_last_channel(void);
struct PfsInode *boot_pfs_icache_inode(void);
int32_t *boot_pfs_icache_channel(void);
uint8_t *boot_pfs_icache_bank(void);

#define K_THREAD_TAIL 0x8002C3D0u          /* __osThreadTail: an empty thread list */
#define K_ACTIVEQUEUE 0x8002C3DCu
#define K_RUNNING 0x8002C3E0u
#define K_EVENT_TAB 0x80036710u
#define K_VI_MGR 0x8002C330u
#define K_VI_CONTEXT 0x8002C400u
#define K_VI_CURR 0x8002C460u
#define K_VI_RETRACE_MSG 0x800366D0u
#define K_VI_COUNTER_MSG 0x800366E8u
#define K_VI_COUNTDOWN 0x80036700u
#define K_VI_CLOCK 0x8002C368u
#define K_AI_NEEDS_ALIGN 0x8002C3C0u
#define K_VI_THREAD 0x800354F0u
#define K_VI_QUEUE 0x800366A0u
#define K_PIF_RAM 0x80037AA0u              /* __osContPifRam (64 bytes) */
#define K_TIMER_LIST 0x8002C3F0u           /* __osTimerList: the timer list's head word */
#define K_BASE_TIMER 0x80037C30u           /* __osBaseTimer: the sentinel of the timer list (OSTimer, 0x20 bytes) */
#define K_SI_MESSAGE 0x80150F58u           /* the s16 the SI event's message points at */
#define K_VI_CUSTOM_MODE 0x8002EC00u       /* the two custom VI modes of bv_mode_build (boot_vi.c VI_CUSTOM_WORD, 0x50 bytes each) */
#define K_DECOMP_LOCK_MADE 0x8002B030u     /* bsp_lock_init's flag (u8) */
#define K_RDP_SIZE 0x80084A50u             /* the RDP output size of the graphics tasks */
#define K_GVO_MODE_WORD 0x8002B014u        /* gViewportOffsetXExtra[3].word1 (0x8002AFF8 + 3 * 8 + 4): the mode in force */
#define K_PFS_PIF 0x80037F60u              /* __osPfsPifRam (64 bytes) */
#define K_PFS_MOTOR 0x80037B30u            /* __osMotorPifBuf (4 x 64 bytes) */
#define K_PFS_LAST_CHANNEL 0x8003C4C0u     /* __osPfsLastChannel */
#define K_PFS_ICACHE 0x80037CB0u           /* the inode cache (256 bytes), its channel 0x8003C4D0 and bank byte 0x8003C4D4 */
#define K_PFS_ICACHE_CHANNEL 0x8003C4D0u
#define K_PFS_ICACHE_BANK 0x8003C4D4u
#define K_STACK_MARK 0x80800000u           /* a pointer to a host stack local: the reference's is a shadow-stack address (gram_mask.h stackptr) */

typedef struct { const void *obj; u32 n64; u32 buf; } KObj;
enum { K_MAX = 64 };
static KObj k_threads[K_MAX], k_queues[K_MAX];
static int k_nthreads, k_nqueues, k_composing;
static u32 k_unknown_queues, k_unknown_threads, k_unplaced;

static void k_thread(const void *t, u32 n64) { k_threads[k_nthreads++] = (KObj){ t, n64, 0 }; }
static void k_queue(const void *q, u32 n64, u32 buf) { k_queues[k_nqueues++] = (KObj){ q, n64, buf }; }

/* the native objects and the addresses the reference gives them (the order of creation in a boot: dma, pi, frame request / reply, the
 * scheduler's interrupt and command queues, the video manager's, ...; tools/refactor/gram_native_exclusions.tsv explains the PI manager) */
static void k_table(void)
{
    ViView v;
    k_nthreads = k_nqueues = 0;         /* made again for every image: a scheduler or a lock exists only once it is made */
    hw_vi_view(&v);
    k_thread(boot_spine_thread_object(BOOT_KT_IDLE), 0x80034BA0u);
    k_thread(boot_spine_thread_object(BOOT_KT_MAIN), 0x80034D50u);
    k_thread(v.thread, K_VI_THREAD);
    k_thread(sched.thread, 0x8002E998u);
    k_thread(boot_spine_thread_object(BOOT_KT_LOADER), 0x80034690u);
    k_thread(boot_spine_thread_object(BOOT_KT_SIM), 0x80034840u);
    k_thread(service_thread(SERVICE_THREAD_DMA), 0x80035260u);
    k_thread(service_thread(SERVICE_THREAD_AUDIO), 0x800350B0u);
    k_thread(service_thread(SERVICE_THREAD_AI), 0x80038040u);
    k_thread(service_thread(SERVICE_THREAD_SND_CMD), 0x80034F00u);
    k_thread(boot_spine_thread_object(BOOT_KT_GAME), 0x800344E0u);
    k_thread(service_thread(SERVICE_THREAD_PAK), 0x800349F0u);

    k_queue(boot_dma_queue(), 0x80035410u, 0x8002F140u);
    k_queue(boot_pi_queue(), 0x80035428u, 0x8002F160u);
    k_queue(service_queue(SERVICE_QUEUE_FRAME_REQUEST), 0x8002ECF8u, 0x8002ED10u);
    k_queue(service_queue(SERVICE_QUEUE_FRAME_REPLY), 0x8002ECC0u, 0x8002ECD8u);
    k_queue(sched.interrupt_queue, 0x8002E928u, 0x8002E940u);
    k_queue(sched.command_queue, 0x8002E960u, 0x8002E978u);
    k_queue(v.queue, K_VI_QUEUE, 0x800366B8u);
    k_queue(service_queue(SERVICE_QUEUE_LOADER_LOCK), 0x80035440u, 0x8002F180u);
    k_queue(boot_sim_queue(), 0x8017A498u, 0x8017A4B8u);
    k_queue(service_queue(SERVICE_QUEUE_SI_EVENT), 0x80035458u, 0x80150F18u);
    k_queue(host_lock_object(HOST_LOCK_SI), 0x801497D0u, 0x801527E4u);
    k_queue(host_lock_object(HOST_LOCK_HEAP), 0x80152770u, 0x801527A0u);
    k_queue(host_lock_object(HOST_LOCK_SND), 0x80142728u, 0x80142768u);
    k_queue(service_queue(SERVICE_QUEUE_AUDIO_REPLY), 0x80152750u, 0x8015276Cu);
    k_queue(service_queue(SERVICE_QUEUE_DMA), 0x80153E68u, 0x80153EF0u);
    k_queue(service_queue(SERVICE_QUEUE_AUDIO_CLIENT), 0x80152788u, 0x801527A8u);
    k_queue(boot_spine_decomp_lock_object(), 0x8002F190u, 0x8002F1A8u);
    k_queue(&hw_lock_queue, 0x80038368u, 0x80038380u);
    k_queue(service_queue(SERVICE_QUEUE_AI_EVENT), 0x800381F8u, 0x80038210u);
    k_queue(&hw_dma_queue, 0x800382B0u, 0x800382C8u);
    k_queue(service_queue(SERVICE_QUEUE_SND_CMD), 0x801427A8u, 0x80142B70u);
    k_queue(host_lock_object(HOST_LOCK_INPUT), 0x801497A8u, 0x80152730u);
    k_queue(pfs_rom_queue_object(0), 0x80037C98u, 0x80037C90u);
    k_queue(pfs_rom_queue_object(1), 0x80037B08u, 0x80037B20u);
    k_queue(host_lock_object(HOST_LOCK_TEXT), 0x801461D0u, 0x801461FCu);
    k_queue(service_queue(SERVICE_QUEUE_LOADER_REQUEST), 0x80156BB0u, 0x80156BD4u);
    k_queue(service_queue(SERVICE_QUEUE_RUMBLE), 0x80154378u, 0x8015439Cu);
}

static u32 k_find(const KObj *t, int n, const void *p)
{
    for (int i = 0; i < n; i++) if (t[i].obj && t[i].obj == p) return t[i].n64;
    return 0;
}

/* n64_map's hook while the image is composed: the reference address of a thread, a queue (or its buffer), a video manager message */
static u32 kernel_image_hook(const void *p)
{
    ViView v;
    u32 a;
    if (!k_composing || !p) return 0xFFFFFFFFu;
    if ((a = k_find(k_threads, k_nthreads, p)) || (a = k_find(k_queues, k_nqueues, p))) return a;
    for (int i = 0; i < k_nqueues; i++) {
        const OSMesgQueue *q = k_queues[i].obj;
        if (q && q->msg && (const OSMesg *)p >= q->msg && (const OSMesg *)p < q->msg + q->msgCount)
            return k_queues[i].buf + 4u * (u32)((const OSMesg *)p - q->msg);
    }
    hw_vi_view(&v);
    if (p == v.retrace_message) return K_VI_RETRACE_MSG;
    if (p == v.counter_message) return K_VI_COUNTER_MSG;
    if (p == (const void *)bl_timer_sentinel()) return K_BASE_TIMER;
    if (p == (const void *)&vi_mode_state.custom[0]) return K_VI_CUSTOM_MODE;
    if (p == (const void *)&vi_mode_state.custom[1]) return K_VI_CUSTOM_MODE + 0x50u;
    if (p == frame_task_rdp_size_object()) return K_RDP_SIZE;
    if (p == pad_si_event_message()) return K_SI_MESSAGE;
    if (kernel_on_stack(p)) return K_STACK_MARK;
    return 0xFFFFFFFFu;
}

static void kw32(u8 *img, u32 a, u32 v) { u8 *d = img + (a & 0x7FFFFFu); d[0] = (u8)(v >> 24); d[1] = (u8)(v >> 16); d[2] = (u8)(v >> 8); d[3] = (u8)v; }
static void kw16(u8 *img, u32 a, u16 v) { u8 *d = img + (a & 0x7FFFFFu); d[0] = (u8)(v >> 8); d[1] = (u8)v; }
static void kw8(u8 *img, u32 a, u8 v) { img[a & 0x7FFFFFu] = v; }

/* the N64 word of a pointer: 0 for NULL, the reference address of a platform object, else the native state's address of it */
static u32 kptr(const void *p)
{
    u32 a;
    if (!p) return 0;
    if ((a = kernel_image_hook(p)) != 0xFFFFFFFFu) return a;
    a = n64_map(p);
    if (!a) k_unplaced++;
    return a;
}
/* a message: a value below 2^32 is a number the sender cast (a kind, a token), anything else a pointer. In Wasm every pointer is
 * below 2^32: there a number is a value below the first address of the program's data (the global base web/build.sh links with, 64 KB,
 * game/native/index_union.h INDEX_WORDS) or at or above the end of the linear memory (the N64 addresses the game sends, 0x80000000 and
 * up, lie there), anything else a pointer. */
#ifdef __EMSCRIPTEN__
#include <emscripten/heap.h>
static u32 kmsg(OSMesg m)
{
    uintptr_t v = (uintptr_t)m;
    return v < 0x10000u || v >= emscripten_get_heap_size() ? (u32)v : kptr(m);
}
#else
static u32 kmsg(OSMesg m) { return (uintptr_t)m <= 0xFFFFFFFFu ? (u32)(uintptr_t)m : kptr(m); }
#endif

static int k_code_word(const void *p, u32 *word);
static void kernel_image_write(u8 *img)
{
    OSThread *th[K_MAX];
    OSMesgQueue *qs[128];
    const OSThread *boot = boot_os_power_on_thread();
    int nt, nq;
    u32 prev = K_THREAD_TAIL, unknown_threads = 0, unknown_queues = 0;
    ViView v;

    /* threads: the active list in creation order (each new thread is put in front) */
    nt = kernel_threads(th, K_MAX);
    for (int i = 0; i < nt; i++) {
        const OSThread *t = th[i];
        u32 a = k_find(k_threads, k_nthreads, t);
        if (t == boot) continue;
        if (!a) { unknown_threads++; continue; }
        kw32(img, a + 0x00, 0);
        kw32(img, a + 0x04, (u32)t->priority);
        kw32(img, a + 0x08, 0);
        kw32(img, a + 0x0C, prev);
        kw16(img, a + 0x10, t->state);
        kw16(img, a + 0x12, 0);
        kw32(img, a + 0x14, (u32)t->id);
        kw32(img, a + 0x18, 0);
        prev = a;
    }
    if (prev != K_THREAD_TAIL) kw32(img, K_ACTIVEQUEUE, prev);
    {
        u32 run = k_find(k_threads, k_nthreads, kernel_running());
        if (run) kw32(img, K_RUNNING, run);
    }
    /* message queues that have been made */
    nq = kernel_queues(qs, 128);
    for (int i = 0; i < nq; i++) {
        const OSMesgQueue *q = qs[i];
        u32 a = 0, buf = 0;
        for (int k = 0; k < k_nqueues; k++) if (k_queues[k].obj && k_queues[k].obj == q) { a = k_queues[k].n64; buf = k_queues[k].buf; }
        if (!a) {
            if (kernel_on_stack(q)) continue;   /* a queue that is a local of a thread (the power-on wait's): the reference's lies on its shadow stack (excluded) */
            unknown_queues++;
            continue;
        }
        kw32(img, a + 0x00, K_THREAD_TAIL);
        kw32(img, a + 0x04, K_THREAD_TAIL);
        kw32(img, a + 0x08, (u32)q->validCount);
        kw32(img, a + 0x0C, (u32)q->first);
        kw32(img, a + 0x10, (u32)q->msgCount);
        kw32(img, a + 0x14, buf);
        for (int32_t m = 0; m < q->msgCount; m++) kw32(img, buf + 4u * (u32)m, kmsg(q->msg[m]));
    }
    /* the event table */
    for (OSEvent e = 0; e < OS_NUM_EVENTS; e++) {
        OSMesgQueue *mq;
        OSMesg msg;
        kernel_event(e, &mq, &msg);
        if (!mq) continue;
        kw32(img, K_EVENT_TAB + 8u * e, kptr(mq));
        kw32(img, K_EVENT_TAB + 8u * e + 4, kmsg(msg));
    }
    /* the video manager */
    hw_vi_view(&v);
    if (v.started) {
        kw32(img, K_VI_MGR + 0x00, 1);
        kw32(img, K_VI_MGR + 0x04, K_VI_THREAD);
        kw32(img, K_VI_MGR + 0x08, K_VI_QUEUE);
        kw32(img, K_VI_MGR + 0x0C, K_VI_QUEUE);
        kw32(img, K_VI_MGR + 0x10, 0);
        kw32(img, K_VI_MGR + 0x14, 0);
        kw32(img, K_VI_MGR + 0x18, 0);
        kw16(img, K_VI_RETRACE_MSG, *(const u16 *)v.retrace_message);
        kw8(img, K_VI_RETRACE_MSG + 2, 0);
        kw32(img, K_VI_RETRACE_MSG + 4, 0);
        kw16(img, K_VI_COUNTER_MSG, *(const u16 *)v.counter_message);
        kw8(img, K_VI_COUNTER_MSG + 2, 0);
        kw32(img, K_VI_COUNTER_MSG + 4, 0);
        for (int k = 0; k < 2; k++) {
            u16 state, retrace_count;
            u32 framep, control, a = K_VI_CONTEXT + 0x30u * (u32)k;
            const OSViMode *modep;
            OSMesgQueue *msgq;
            OSMesg msg;
            hw_vi_context(v.context[k], &state, &retrace_count, &framep, &modep, &control, &msgq, &msg);
            kw16(img, a + 0x00, state);
            kw16(img, a + 0x02, retrace_count);
            kw32(img, a + 0x04, framep);
            kw32(img, a + 0x08, kptr(modep));
            kw32(img, a + 0x0C, control);
            kw32(img, a + 0x10, kptr(msgq));
            kw32(img, a + 0x14, kmsg(msg));
            for (u32 o = 0x18; o < 0x30; o += 4) kw32(img, a + o, 0);
        }
        kw32(img, K_VI_CURR, K_VI_CONTEXT + (v.curr == v.context[1] ? 0x30u : 0));
        kw32(img, K_VI_CURR + 4, K_VI_CONTEXT + (v.next == v.context[1] ? 0x30u : 0));
        kw16(img, K_VI_COUNTDOWN, v.retrace_countdown);
    }
    {   /* inflate_rom's output pointer (outptr): a place of a code image's output; the page source has no origin for it (header) */
        u32 w;
        for (unsigned i = 0; i < layout_nroots; i++)
            if (layout_roots[i].ptr == (void *)&outptr && k_code_word(outptr, &w)) kw32(img, layout_roots[i].n64_base, w);
    }
    if (gViewportOffsetXExtra[3].mode == &vi_mode_state.custom[0]) kw32(img, K_GVO_MODE_WORD, K_VI_CUSTOM_MODE);          /* the mode in force (header) */
    else if (gViewportOffsetXExtra[3].mode == &vi_mode_state.custom[1]) kw32(img, K_GVO_MODE_WORD, K_VI_CUSTOM_MODE + 0x50u);
    kw32(img, K_VI_CLOCK, (u32)video_clock);
    kw8(img, K_DECOMP_LOCK_MADE, (u8)boot_spine_decomp_lock_made());
    for (int k = 0; k < 2; k++) {               /* the custom VI modes: OSViMode, 20 words */
        const OSViMode *m = &vi_mode_state.custom[k];
        const u32 w[20] = { m->type, m->ctrl, m->width, m->burst, m->v_sync, m->h_sync, m->leap, m->h_start, m->x_scale, m->v_current,
                            m->field[0].origin, m->field[0].y_scale, m->field[0].v_start, m->field[0].v_burst, m->field[0].v_intr,
                            m->field[1].origin, m->field[1].y_scale, m->field[1].v_start, m->field[1].v_burst, m->field[1].v_intr };
        for (int i = 0; i < 20; i++) kw32(img, K_VI_CUSTOM_MODE + 0x50u * (u32)k + 4u * (u32)i, w[i]);
    }
    memcpy(img + (K_PIF_RAM & 0x7FFFFFu), bl_pif_block(), 64);
    kw32(img, K_TIMER_LIST, K_BASE_TIMER);   /* __osTimerList: the word that names the sentinel (the boot data section's value; the model holds no root) */
    {
        const OSTimer *t = bl_timer_sentinel();
        kw32(img, K_BASE_TIMER + 0x00, kptr(t->next));
        kw32(img, K_BASE_TIMER + 0x04, kptr(t->prev));
        kw32(img, K_BASE_TIMER + 0x08, (u32)(t->interval >> 32));
        kw32(img, K_BASE_TIMER + 0x0C, (u32)t->interval);
        kw32(img, K_BASE_TIMER + 0x10, (u32)(t->value >> 32));
        kw32(img, K_BASE_TIMER + 0x14, (u32)t->value);
        kw32(img, K_BASE_TIMER + 0x18, kptr(t->mq));
        kw32(img, K_BASE_TIMER + 0x1C, t->msg);
    }
    kw8(img, K_AI_NEEDS_ALIGN, (u8)audio_if_needs_align());
    {   /* the Controller Pak library's state (boot_pfs.c, statics natively): __osPfsPifRam, __osMotorPifBuf x 4, __osPfsLastChannel, the one-bank inode
         * cache (its 128 big-endian u16 pages, channel, bank byte), at the addresses of the reference (the diffcheck serializer's dc_pfs_ranges) */
        const u16 *page = (const u16 *)(const void *)boot_pfs_icache_inode();
        memcpy(img + (K_PFS_PIF & 0x7FFFFFu), boot_pfs_pif_block(), 64);
        for (int c = 0; c < 4; c++) memcpy(img + ((K_PFS_MOTOR + 64u * (u32)c) & 0x7FFFFFu), boot_pfs_motor_block(c), 64);
        kw32(img, K_PFS_LAST_CHANNEL, (u32)*boot_pfs_last_channel());
        for (u32 i = 0; i < 128; i++) kw16(img, K_PFS_ICACHE + 2u * i, page[i]);
        kw32(img, K_PFS_ICACHE_CHANNEL, (u32)*boot_pfs_icache_channel());
        kw8(img, K_PFS_ICACHE_BANK, *boot_pfs_icache_bank());
    }
    if (unknown_threads > k_unknown_threads) k_unknown_threads = unknown_threads;   /* the most of one image */
    if (unknown_queues > k_unknown_queues) k_unknown_queues = unknown_queues;
}

/* ---- the shipped data sections (header: kernel_image_rom_fill) */
enum { K_SECTIONS = 16, K_SECTION_MAX = 0x40000 };
static struct { u32 lo, n; } k_sect[K_SECTIONS];   /* every data section a load put in place (physical), once each */
static int k_nsect;
static u8 *k_rom, *k_rom_on;                       /* per byte of RDRAM: the value the last load left there; 1 where that load was a data section */
static u8 *k_held, *k_bg0, *k_bg1;
static void k_section_hook(u32 vram, const u8 *bytes, u32 n)
{
    u32 lo = vram & 0x1FFFFFFFu;
    if (lo >= GC_RDRAM_SIZE || !n) return;
    if (n > GC_RDRAM_SIZE - lo) n = GC_RDRAM_SIZE - lo;
    if (!k_rom) { k_rom = calloc(1, GC_RDRAM_SIZE); k_rom_on = calloc(1, GC_RDRAM_SIZE); k_held = malloc(K_SECTION_MAX); k_bg0 = malloc(K_SECTION_MAX); k_bg1 = malloc(K_SECTION_MAX); }
    if (bytes == NULL) { memset(k_rom + lo, 0, n); memset(k_rom_on + lo, 0, n); return; }   /* a code range: cleared, nothing to fill */
    memcpy(k_rom + lo, bytes, n);
    memset(k_rom_on + lo, 1, n);
    for (int i = 0; i < k_nsect; i++) if (k_sect[i].lo == lo && k_sect[i].n == n) return;
    if (k_nsect == K_SECTIONS || n > K_SECTION_MAX) { fprintf(stderr, "kernel_image: a data section past the table (0x%08X, 0x%X bytes)\n", lo, n); _exit(2); }
    k_sect[k_nsect].lo = lo; k_sect[k_nsect].n = n; k_nsect++;
}
/* the decoder's output places of the code images (n64_code_image_place): the original's word of a place is the image's address + its offset */
static struct { const GcResEntry *image; const u8 *places; u32 size; } k_code[8];
static int k_ncode;
static void k_code_image(const GcResEntry *image, void *places, u32 size)
{
    if (k_ncode < 8) { k_code[k_ncode].image = image; k_code[k_ncode].places = places; k_code[k_ncode].size = size; k_ncode++; }
}
static int k_code_word(const void *p, u32 *word)
{
    for (int i = 0; i < k_ncode; i++)
        if ((const u8 *)p >= k_code[i].places && (const u8 *)p < k_code[i].places + k_code[i].size) { *word = k_code[i].image->vram + (u32)((const u8 *)p - k_code[i].places); return 1; }
    return 0;
}
/* run.c, before boot_run: the hooks see the power-on loads too */
static void kernel_image_init(void) { section_hook = k_section_hook; code_image_hook = k_code_image; }

static void k_mark(u32 lo, u32 n, u32 a, u32 len)   /* held[a, a + len) within the section [lo, lo + n) */
{
    u32 b = a > lo ? a : lo, e = a + len < lo + n ? a + len : lo + n;
    if (b < e) memset(k_held + (b - lo), 1, e - b);
}
/* the bytes of [lo, lo + n) that something of the native state holds (what gfx_page_read takes from a typed origin, member by member) */
static void k_held_bytes(u32 lo, u32 n)
{
    const Heap *h;
    memset(k_held, 0, n);
    roots_init();
    for (unsigned i = 0; i < layout_nroots; i++) {            /* the root members (a record's padding is no member: the page source writes it as 0) */
        const LayoutRoot *r = &layout_roots[i];
        u32 base = r->n64_base & 0x1FFFFFFFu, end = roots_end(i) & 0x1FFFFFFFu;
        u32 w = r->sid >= 0 ? layout_structs[r->sid].n64_size : r->width;
        if (end <= lo || base >= lo + n || !r->n64_stride) continue;
        for (u32 e = base >= lo ? 0 : (lo - base) / r->n64_stride; e < roots_count_in_ram[i]; e++) {
            u32 eb = base + e * r->n64_stride;
            if (eb >= lo + n) break;
            if (eb + w <= lo) continue;
            if (r->sid < 0) { k_mark(lo, n, eb, r->width); continue; }
            const LayoutStruct *st = &layout_structs[r->sid];
            const LayoutMember *m = &layout_members[st->first];
            for (u32 j = 0; j < st->nmem; j++, m++) {
                if (m->kind == KIND_BYTES) { k_mark(lo, n, eb + m->n64_off, m->count); continue; }
                for (u32 k = 0; k < m->count; k++) k_mark(lo, n, eb + m->n64_off + k * m->es, m->width);
            }
        }
    }
    for (unsigned i = 0; (h = heap_nth(i)) != NULL; i++) k_mark(lo, n, h->origin & 0x1FFFFFFFu, heap_end_pos(h));   /* the arenas (and the records over them) */
    for (u32 k = 0; k < foreign_ndata; k++) {          /* the loaders' and thunks' byte runs */
        const ForeignRun *f = &foreign_runs[foreign_data_idx[k]];
        if (f->elem_n64 || !f->host_size) continue;
        k_mark(lo, n, f->n64 & 0x1FFFFFFFu, f->size < f->host_size ? f->size : f->host_size);
    }
    /* the resources' byte objects and the frame's output blocks write only the bytes they hold: over two backgrounds, a byte that comes out the same is held */
    memset(k_bg0, 0x00, n); memset(k_bg1, 0xFF, n);
    gfx_resource_bytes(lo, k_bg0, n); gfx_resource_bytes(lo, k_bg1, n);
    gfx_frame_bytes(lo, k_bg0, n); gfx_frame_bytes(lo, k_bg1, n);
    for (u32 b = 0; b < n; b++) if (k_bg0[b] == k_bg1[b]) k_held[b] = 1;
}
static u32 k_filled;            /* bytes the last image took from the sections (diagnostics) */
static void kernel_image_rom_fill(u8 *img)
{
    k_filled = 0;
    if (!k_rom) return;
    for (int i = 0; i < k_nsect; i++) {
        u32 lo = k_sect[i].lo, n = k_sect[i].n;
        k_held_bytes(lo, n);
        for (u32 b = 0; b < n; b++)
            if (k_rom_on[lo + b] && !k_held[b] && img[lo + b] != k_rom[lo + b]) { img[lo + b] = k_rom[lo + b]; k_filled++; }
    }
}

/* ---- pointer members that name a platform object (header: kernel_image_ptr_fix) */
static u32 k_ptr_fixed;
static void k_ptr_word(u8 *img, u32 at, const void *p)
{
    u32 a;
    if (p == NULL || p == PTR_NONE || is_token(p) || (at & 3u) || (at & 0x1FFFFFFFu) + 4 > GC_RDRAM_SIZE) return;
    {
        const u8 *d = img + (at & 0x7FFFFFu);
        if (d[0] | d[1] | d[2] | d[3]) return;           /* the page source placed it */
    }
    if ((a = kernel_image_hook(p)) == 0xFFFFFFFFu || a == 0) {
        static int dbg = -1;
        if (dbg < 0) dbg = getenv("KERNEL_IMAGE_DEBUG") != NULL;
        if (dbg) fprintf(stderr, "kernel_image: unplaced pointer at 0x%08X: %p (heap place %d)\n", at, p, heap_is_place(p));
        return;
    }
    kw32(img, at, a);
    k_ptr_fixed++;
}
static void k_ptr_record(u8 *img, s32 sid, const u8 *host, u32 n64)
{
    const LayoutStruct *st = &layout_structs[sid];
    const LayoutMember *m = &layout_members[st->first];
    for (u32 j = 0; j < st->nmem; j++, m++) {
        if (m->kind != KIND_PTR || (m->fn & (MEMBER_INDEX | MEMBER_VALUE))) continue;
        for (u32 k = 0; k < m->count; k++) {
            const void *p;
            memcpy(&p, host + m->native_off + (size_t)k * sizeof(void *), sizeof p);
            k_ptr_word(img, n64 + m->n64_off + k * m->es, p);
        }
    }
}
/* The page source writes a pointer member whose target has no original address in the typed state as 0: the platform objects (a message queue, the
 * scheduler's RDP size word, a thread) are such targets. Their words are the reference addresses of kernel_image_hook, as the serializer's pointer
 * members name them (taskrec[].rdp_size, .reply_queue). */
static void kernel_image_ptr_fix(u8 *img)
{
    const HeapRecordEntry *r;
    static u8 *has_ptr;                     /* per struct: 1 when a member is a pointer (the roots with none are passed over) */
    k_ptr_fixed = 0;
    if (!has_ptr) {
        has_ptr = calloc(layout_nstructs ? layout_nstructs : 1, 1);
        for (u32 i = 0; i < layout_nstructs; i++)
            for (u32 j = 0; j < layout_structs[i].nmem; j++)
                if (layout_members[layout_structs[i].first + j].kind == KIND_PTR) has_ptr[i] = 1;
    }
    for (unsigned i = 0; i < layout_nroots; i++) {
        const LayoutRoot *rt = &layout_roots[i];
        if (rt->sid >= 0 ? !has_ptr[rt->sid] : rt->kind != KIND_PTR) continue;
        for (u32 e = 0; e < roots_count_in_ram[i]; e++) {
            const u8 *elem = (const u8 *)rt->ptr + (size_t)e * rt->native_stride;
            u32 at = rt->n64_base + e * rt->n64_stride;
            if (rt->sid >= 0) k_ptr_record(img, rt->sid, elem, at);
            else if (rt->kind == KIND_PTR) { const void *p; memcpy(&p, elem, sizeof p); k_ptr_word(img, at, p); }
        }
    }
    for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) {
        if (!r->active || !has_ptr[r->sid]) continue;
        for (u32 k = 0; k < (r->count ? r->count : 1u); k++)
            k_ptr_record(img, r->sid, (const u8 *)r->host + (size_t)k * layout_structs[r->sid].native_size, r->heap->origin + r->pos + k * (r->stride ? r->stride : layout_structs[r->sid].n64_size));
    }
}

/* compose the image of a field: the native state as the game reads it (the residue, the members and objects, the byte-holding foreign runs:
 * what n64_mem_read answers for every byte), the frame's display lists and vertices (gfx_frame_bytes), then the platform objects.
 * Peek mode: composing makes no pointer alias. */
static int k_exact = -1;                    /* $KERNEL_IMAGE_EXACT=1: compose through n64_mem_read (the check of the export path) */
static void kernel_image_compose(u8 *img)
{
    static int hooked;
    if (k_exact < 0) k_exact = getenv("KERNEL_IMAGE_EXACT") && *getenv("KERNEL_IMAGE_EXACT") == '1';
    if (!hooked) { n64_foreign_hook_add(kernel_image_hook); hooked = 1; }
    k_table();
    k_composing = 1;
    map_peek(1);
    if (!gc_rdram) {                        /* the game runs unattached (no residue image): the production page source composes every byte */
        gfx_page_read(0, img, GC_RDRAM_SIZE);   /* one read of the whole memory: the page source composes any range (each origin is visited once, not per page) */
    } else {
        if (k_exact) {                      /* the game's own read of every byte (slow): what the fast path below must equal */
            for (u32 pa = 0; pa < GC_RDRAM_SIZE; pa += 4096) n64_mem_read(0x80000000u | pa, img + pa, 4096);
        } else {                            /* the residue, every member and object over it, then the byte-holding foreign runs */
            memcpy(img, gc_rdram, GC_RDRAM_SIZE);
            n64_export(img);
            n64_export_foreign(img);
        }
        for (u32 pa = 0; pa < GC_RDRAM_SIZE; pa += 4096) gfx_frame_bytes(pa, img + pa, 4096);
    }
    if (getenv("KERNEL_IMAGE_DEBUG_ADDR")) {    /* what holds an address: the foreign runs and heap records over it */
        u32 a = (u32)strtoul(getenv("KERNEL_IMAGE_DEBUG_ADDR"), NULL, 16) & 0x1FFFFFFFu;
        const HeapRecordEntry *r;
        for (u32 k = 0; k < foreign_nruns; k++) {
            const ForeignRun *f = &foreign_runs[k];
            if ((f->n64 & 0x1FFFFFFFu) <= a && a < (f->n64 & 0x1FFFFFFFu) + f->size)
                fprintf(stderr, "kernel_image: 0x%08X: foreign run 0x%08X size 0x%X host_size 0x%X elem %u/%u local %d map %d what %s\n", a, f->n64, f->size, f->host_size, f->elem_n64, f->elem_host, f->local, f->map, f->what ? f->what : "?");
        }
        for (unsigned i = 0; (r = heap_record_nth(i)) != NULL; i++) {
            u32 lo = (r->heap->origin + r->pos) & 0x1FFFFFFFu, n = r->count > 1 ? r->count * r->stride : (r->bytes ? r->bytes : layout_structs[r->sid].n64_size);
            if (lo <= a && a < lo + n) fprintf(stderr, "kernel_image: 0x%08X: heap record %s at 0x%08X count %u stride %u bytes %u active %d host %p\n", a, layout_structs[r->sid].name, lo, r->count, r->stride, r->bytes, r->active, r->host);
        }
        fprintf(stderr, "kernel_image: 0x%08X: page %02x%02x%02x%02x\n", a, img[a], img[a + 1], img[a + 2], img[a + 3]);
    }
    res_typed_image(img, GC_RDRAM_SIZE);    /* the resources' typed records (the page source writes their byte runs only) */
    kernel_image_rom_fill(img);
    kernel_image_ptr_fix(img);
    kernel_image_write(img);
    k_unplaced += n64_map_peek_misses();
    map_peek(0);
    k_composing = 0;
}
