/*
 * platform.h -- the platform (libultra) layer of the native build: native-pointer prototypes and the platform objects.
 *
 * tools/native/callee_interfaces.tsv lists every callee that took an N64 address and what it becomes; the `platform` rows are here,
 * implemented in game/native/platform.c. The objects these functions take (OSThread, OSMesgQueue, OSPfs, OSContStatus,
 * OSPfsState, OSIoMesg) are platform state: declared with their libultra members, outside the sim-state model (not hashed, not
 * serialized). Game code passes `&object`, never an address word.
 *
 *   threads        osCreateThread / osStartThread / osStopThread / osDestroyThread / osYieldThread / osGetThreadId / osGetThreadPri /
 *                  osSetThreadPri: a deterministic scheduler with libultra's rules (highest priority runs, FIFO among equals, a
 *                  started or re-prioritised thread of higher priority preempts the caller, a message that wakes a thread of higher
 *                  priority hands it the processor, blocking calls switch). One host thread per OSThread but exactly one runs at a
 *                  time (a baton under one mutex): the hand-off order never depends on the host. The host program's own thread is the
 *                  implicit thread of priority 0 until kernel_run, which takes it out of the scheduling. A thread starts from a
 *                  function pointer, never from an address.
 *   message queues osCreateMesgQueue / osSendMesg / osJamMesg / osRecvMesg / osSetEventMesg / osViSetEvent: the semantics of
 *                  game/core/os_shim.c (the reference of platform_test) plus real blocking: a blocking call that would block
 *                  parks the thread when another thread can run, and returns -1 (the os_shim answer) when none can.
 *   hardware time  hw_tick / hw_idle: the processor is infinitely fast, time passes only when every thread waits or one
 *                  busy-waits. The next event is delivered in this order: an RSP task's completion (a graphics task's RDP part right
 *                  after), the SI read, then the earliest of the end of the AI buffer (osAiSetNextBuffer's two-entry FIFO), the
 *                  COUNT == COMPARE timer and the VI retrace; COUNT is the origin plus the fields * 781250. The devices that act on
 *                  these events (video manager, RSP task interface, PI) are game/native/hw.h.
 *   controllers    (cont.c, which the production library does not link: the Controller Pak lane defines these names itself) osContInit (host controller table: cont_attach), osMotorInit / __osMotorAccess (a host rumble sink with the
 *                  exact call sequence: rumble_set_sink / rumble_log)
 *   Controller Pak osPfsInitPak / osPfsFileState / osPfsFreeBlocks / osPfsDeleteFile / osPfsReadWriteFile / osPfsAllocateFile /
 *                  osPfsRepairId on a host pak image (32 KB, the libultra page layout: ID page, inode table + backup, directory,
 *                  data pages); pak_attach / pak_image_save / pak_image_load move the image to and from a host file
 *   audio / clock  osAiSetFrequency (the AI registers are host variables), osGetCount / osGetTime on the retrace count
 *   inline         osInvalDCache, osInvalICache, osWritebackDCache (cache ops vanish)
 *   vanishes       osVirtualToPhysical, osPiStartDma (native code has no physical or cartridge addresses: a read of a resource is a
 *                  loader call, game/native/res.h), the MMIO notes of the AI code
 *
 * game/core/core.h declares the same names with the same OSMesgQueue / OSIoMesg layout (the host layer of the emulated runtime,
 * which layout.h pulls in through pp_rt.h): either header may come first, the types are defined once (PLATFORM_TYPES). A program
 * links platform.c or game/core/os_shim.c, never both: the runner (tools/playable/run) links the first, the oracle tests the second.
 */
#ifndef NATIVE_PLATFORM_H
#define NATIVE_PLATFORM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef void *OSMesg;
typedef int32_t OSPri;
typedef int32_t OSId;
typedef uint32_t OSEvent;
typedef uint64_t OSTime;

struct OSThread; struct OSMesgQueue;

/* ---- threads */
#define OS_STATE_STOPPED  1
#define OS_STATE_RUNNABLE 2
#define OS_STATE_RUNNING  4
#define OS_STATE_WAITING  8
#define OS_FLAG_EXITED    0x0100        /* the entry function returned (the thread may be started again) */

typedef struct OSThread {
    struct OSThread *next;              /* wait queue / run order link */
    OSPri priority;
    struct OSMesgQueue *queue;          /* the queue the thread waits on (also while stopped), else NULL */
    uint16_t state;                     /* OS_STATE_* */
    uint16_t flags;
    OSId id;
    void (*entry)(void *);
    void *arg;
    void *host;                         /* the scheduler's record of the thread (platform-private) */
    uint64_t seq;                       /* order of becoming runnable: FIFO among equal priorities */
    int32_t wake;                       /* result of a blocking call that was woken without its message (-1: deadlock break) */
    int32_t slot;                       /* the order the threads were first created in (the host program's own thread: -1) */
} OSThread;

void osCreateThread(OSThread *t, int32_t id, void (*entry)(void *), void *arg, void *stack_top, int32_t pri);
void kernel_thread_zero(OSThread *t);       /* a reset's .bss clear: the record to zero, the kernel forgets it (platform.c) */
void service_queue_zero(struct OSMesgQueue *mq);    /* the same for a queue */
void osStartThread(OSThread *t);
void osStopThread(OSThread *t);                 /* NULL: the calling thread */
void osDestroyThread(OSThread *t);
void osYieldThread(void);
int32_t osGetThreadId(OSThread *t);             /* NULL: the calling thread */
int32_t osGetThreadPri(OSThread *t);
void osSetThreadPri(OSThread *t, int32_t pri);
OSThread *kernel_thread_current(void);             /* the running thread (the implicit host thread before any start) */

/* The FPU control/status word of the calling thread (the R4300 FCSR, libultra __setfpcsr / ctc1 $31). Only FS (bit 24, flush denormal
 * results to zero) has a host counterpart: it sets the host flush-to-zero mode of the calling host thread (arm64 FPCR.FZ; x86 MXCSR FTZ and
 * DAZ). Every game thread starts with the FCSR osCreateThread gives it, FCSR_THREAD_START (FS and the Invalid trap enable): thread_main
 * sets it before the entry runs, and the three thread bodies that write the FCSR in the ROM (main, game and simulation thread) call this at
 * the same place with FCSR_GAME. The rounding mode (bits 0..1) is 0 at every site, the host default (round to nearest). The trap
 * enables (bits 7..11) are not implemented: a correct run never traps (an FP exception on the console ends in the exception handler with
 * no recovery, the game hangs), so nothing the game does depends on them. A host without a flush-to-zero control (wasm) keeps denormals
 * (tools/native/design_decisions.tsv, __setfpcsr). */
#define FCSR_THREAD_START 0x01000800u     /* FPCSR_FS | FPCSR_EV, the word osCreateThread stores (ROM: 0x8000700C..0x80007010) */
#define FCSR_GAME 0x01000E00u             /* FS | EV | EZ | EO (ROM: the __setfpcsr calls at 0x80002250, 0x8000250C, 0x800E7834) */
void fpu_set_fcsr(uint32_t fcsr);

/* the host's view of the switches: a program that keeps per-thread state outside the OSThread (the emulated runtime's frame
 * pointers) saves and restores it here. All three run with the scheduler locked: they must not call the os* functions. */
typedef struct KernelHooks {
    void (*thread_start)(OSThread *t);  /* on the new host thread, before the entry function */
    void (*thread_save)(OSThread *t);   /* the processor leaves t */
    void (*thread_load)(OSThread *t);   /* the processor is back at t */
} KernelHooks;
void kernel_set_hooks(const KernelHooks *h);
void kernel_preempt(void);                  /* the running thread yields to a runnable thread of higher priority, if any */
int kernel_run(void);                       /* the host thread leaves the scheduling and waits until kernel_halt (fiber mode: or the first
                                               kernel_host_yield); -1: no thread to run */
void kernel_halt(void) __attribute__((noreturn));   /* the calling thread keeps the processor for good; kernel_run returns */
int kernel_halted(void);                    /* 1 once kernel_halt ran */
/* The host boundary of fiber mode (platform.c built with PLATFORM_FIBERS=1; game/native/fiber.h). kernel_host_yield, called by a game
 * thread (the host's retrace hook), hands the processor to the host: kernel_run, or the kernel_host_resume that resumed the machine,
 * returns. kernel_host_resume, called by the host, hands it back to the thread that yielded and returns when the machine yields
 * again (0) or halts (1); -1: nothing yielded. The threaded build has no boundary: yield does nothing, resume answers -1. */
void kernel_host_yield(void);
int kernel_host_resume(void);
int kernel_host_waiting(void);              /* 1 while a game thread waits in kernel_host_yield */
/* every fiber stack, [base, high), and the part of it the suspended fiber still uses, [low, high) (low == high: the thread is not running
 * and the whole stack is dead): what a snapshot of the suspended machine needs of the stacks (fiber mode; the threaded build answers 0).
 * Returns the count, which may exceed max. */
typedef struct KernelStackRange { const void *base, *low, *high; } KernelStackRange;
int kernel_fiber_stacks(KernelStackRange *out, int max);
const char *kernel_fiber_stack_owner(const void *p, const void **base, size_t *bytes);   /* debugging: the thread whose fiber stack holds p */
/* the host's own context record (fiber mode: where the host's stack pointer is saved while the machine runs): host state, not machine
 * state, so a snapshot leaves it out (the threaded build: an empty region) */
void kernel_host_region(const void **p, size_t *n);
int kernel_thread_count(void);                     /* the threads created so far */
void kernel_dump(FILE *f);                  /* every thread: state, the queue it waits on */
void kernel_seq_compact(void);              /* each priority's runnable order renumbered 1..k: the same order, no count of switches (online match) */
const char *kernel_thread_name(const OSThread *t); /* "T<id>(pri <priority>)", "boot" for NULL */

/* ---- message queues */
#define OS_MESG_NOBLOCK 0
#define OS_MESG_BLOCK   1

#ifndef GAMECORE_CORE_H                 /* core.h defines the same two types (PLATFORM_TYPES tells it not to) */
#define PLATFORM_TYPES
typedef struct OSMesgQueue {
    struct OSThread *mtqueue;           /* threads blocked in osRecvMesg */
    struct OSThread *fullqueue;         /* threads blocked in osSendMesg / osJamMesg */
    int32_t validCount;                 /* messages queued */
    int32_t first;                      /* index of the oldest */
    int32_t msgCount;                   /* capacity */
    OSMesg *msg;                        /* caller-owned buffer */
} OSMesgQueue;
typedef struct OSIoMesgHdr { uint16_t type; uint8_t pri; uint8_t status; OSMesgQueue *retQueue; } OSIoMesgHdr;
typedef struct OSIoMesg {
    OSIoMesgHdr hdr;
    void *dramAddr;
    uint32_t devAddr;
    uint32_t size;
    void *piHandle;
} OSIoMesg;
#endif

#define MQ_GET_COUNT(mq) ((mq)->validCount)
#define MQ_IS_EMPTY(mq)  (MQ_GET_COUNT(mq) == 0)
#define MQ_IS_FULL(mq)   (MQ_GET_COUNT(mq) >= (mq)->msgCount)

void osCreateMesgQueue(OSMesgQueue *mq, OSMesg *msg, int32_t count);
int32_t osSendMesg(OSMesgQueue *mq, OSMesg msg, int32_t flag);
int32_t osJamMesg(OSMesgQueue *mq, OSMesg msg, int32_t flag);
int32_t osRecvMesg(OSMesgQueue *mq, OSMesg *msg, int32_t flag);

/* events (libultra os.h numbering) and the VI retrace */
#define OS_EVENT_SW1 0
#define OS_EVENT_SW2 1
#define OS_EVENT_CART 2
#define OS_EVENT_COUNTER 3
#define OS_EVENT_SP 4
#define OS_EVENT_SI 5
#define OS_EVENT_AI 6
#define OS_EVENT_VI 7
#define OS_EVENT_PI 8
#define OS_EVENT_DP 9
#define OS_EVENT_CPU_BREAK 10
#define OS_EVENT_SP_BREAK 11
#define OS_EVENT_FAULT 12
#define OS_EVENT_THREADSTATUS 13
#define OS_EVENT_PRENMI 14
#define OS_NUM_EVENTS 15
#define VI_HZ 60u
#define COUNT_HZ 46875000u

void osSetEventMesg(OSEvent e, OSMesgQueue *mq, OSMesg m);
void osViSetEvent(OSMesgQueue *mq, OSMesg m, uint32_t retraceCount);
extern void (*video_set_event_hook)(OSMesgQueue *mq, OSMesg m, uint32_t retraceCount);   /* the video manager (hw.c) takes the retrace message of its context instead */
void kernel_post_event(OSEvent e);                 /* deliver event e to the queue registered with osSetEventMesg (a waiting thread becomes runnable, none runs) */
void video_retrace(void);                      /* the host shell calls this once per 60 Hz field */
void video_event(OSMesgQueue **mq, OSMesg *msg, uint32_t *retrace_count);   /* what osViSetEvent stored */
uint32_t video_count(void);
uint32_t osGetCount(void);                      /* COUNT: the origin plus retraces * 781250, deterministic */
OSTime osGetTime(void);                         /* the same as 64 bits */
void clock_set_origin(uint64_t origin);     /* COUNT at the start of field 0 (default 0) */

/* ---- the hardware time of a machine that runs game threads: the processor is infinitely fast, time passes in hw_tick */
typedef struct HwHost {
    int (*retrace)(void *user, uint32_t field);                 /* after every VI retrace event; nonzero stops the machine */
    void (*audio)(void *user, const void *buf, uint32_t len);   /* osAiSetNextBuffer */
    void *user;
} HwHost;
void hw_host_set(const HwHost *h);
extern uint64_t (*audio_if_len_hook)(uint32_t len, uint64_t now, uint64_t dflt);   /* tools/sbs: the COUNT ticks a buffer plays (dflt: the model); NULL otherwise */
void hw_tick(void);                         /* deliver the next hardware event; afterwards a woken higher-priority thread runs */
int hw_tick_in_field(void);                 /* the same, unless the next event is the VI retrace (0: nothing done) */
void hw_idle(void) __attribute__((noreturn));   /* the idle thread's loop */
void hw_sp_started(uint32_t task_type);     /* an RSP task started: its completion is the next event (a graphics task's RDP part follows) */
void hw_si_started(void);                   /* an SI transfer started */
void hw_set_compare(uint32_t value);        /* COP0 Compare */
uint32_t hw_ai_events(void);                /* AI buffer ends delivered so far */
int32_t osAiSetNextBuffer(void *buf, uint32_t size);   /* -1 when the two-entry FIFO is full */
int32_t audio_if_device_busy(void);               /* __osAiDeviceBusy */
int32_t audio_if_needs_align(void);               /* the flag the last osAiSetNextBuffer left (hdwrBugFlag) */

/* ---- audio interface */
extern int32_t video_clock;                    /* osViClock (default NTSC 48681812) */
extern uint32_t audio_if_dacrate, audio_if_bitrate; /* the AI_DACRATE / AI_BITRATE registers */
int32_t osAiSetFrequency(uint32_t frequency);

/* ---- audio task hand-off (audio_task_submit, hw_task_submit)
 * The RSP microcode task does not exist natively: a frame's command list is handed to the host mixer as an AudioTask, a pointer to
 * the first of `blocks` AudioBlocks (AUDIO_BLOCK_BYTES each) and their number. audio_task_hand_off calls the sink once per
 * non-empty task (a zero count posts nothing, as hw_task_submit does) and keeps the last AUDIO_LOG tasks in a log. */
#define AUDIO_BLOCK_BYTES 2576
#define AUDIO_LOG 64
typedef struct AudioBlock AudioBlock;
typedef struct AudioTask { const AudioBlock *commands; uint32_t blocks; } AudioTask;
typedef void (*AudioSink)(const AudioTask *task, void *ud);
void audio_set_sink(AudioSink fn, void *ud);
void audio_task_view_regions(void (*region)(void *user, const void *p, size_t n), void *user);   /* the host's hooks (rollback) */
int32_t audio_task_hand_off(const AudioTask *task);   /* 1 if the task was posted to the mixer, 0 if it was empty */
int audio_task_log(AudioTask *out, int max);        /* tasks posted since the last clear, oldest first */
unsigned audio_task_total(void);                    /* tasks posted since the last clear (the log keeps AUDIO_LOG of them) */
void audio_task_clear(void);
/* the statistics hook: called once for every task audio_task_hand_off posts (hw_devices_set points it at the device statistics) */
void audio_set_stat_hook(void (*fn)(void));

/* ---- cache operations vanish */
#ifndef GAMECORE_CORE_H                 /* core.h declares them extern (os_shim.c): a TU that has both takes those */
static inline void osInvalDCache(void *p, int32_t n) { (void)p; (void)n; }
static inline void osInvalICache(void *p, int32_t n) { (void)p; (void)n; }
static inline void osWritebackDCache(void *p, int32_t n) { (void)p; (void)n; }
#endif

/* ---- controllers, rumble, Controller Pak */
#define MAXCONTROLLERS 4
#define CONT_TYPE_NORMAL 0x0005
#define CONT_CARD_ON 0x01
#define CONT_CARD_PULL 0x02
#define CONT_NO_RESPONSE_ERROR 0x8
#define CONT_ABSOLUTE 0x0001

#define PFS_ERR_NOPACK 1
#define PFS_ERR_NEW_PACK 2
#define PFS_ERR_INCONSISTENT 3
#define PFS_ERR_CONTRFAIL 4
#define PFS_ERR_INVALID 5
#define PFS_ERR_BAD_DATA 6
#define PFS_DATA_FULL 7
#define PFS_DIR_FULL 8
#define PFS_ERR_EXIST 9
#define PFS_ERR_ID_FATAL 10
#define PFS_ERR_DEVICE 11

#define PFS_READ 0
#define PFS_WRITE 1
#define PFS_CREATE 2
#define PFS_INITIALIZED 0x1
#define PFS_CORRUPTED 0x2
#define PFS_ID_BROKEN 0x4
#define PFS_MOTOR_INITIALIZED 0x8
#define PFS_GBPAK_INITIALIZED 0x10
#define PFS_ONE_PAGE 1
#define PFS_PAGE_SIZE 256
#define PFS_PAGES 128                   /* 32 KB pak */
#define PFS_FIRST_DATA_PAGE 5
#define PFS_MAX_FILES 16
#define MOTOR_START 1
#define MOTOR_STOP 0

typedef struct OSContStatus {
    uint16_t type;
    uint8_t status;
    uint8_t errnum;
} OSContStatus;

typedef struct OSPfs {
    int32_t status;
    OSMesgQueue *queue;
    int32_t channel;
    uint8_t id[32];
    uint8_t label[32];
    int32_t version;
    int32_t dir_size;
    int32_t inode_table;
    int32_t minode_table;
    int32_t dir_table;
    int32_t inode_start_page;
    uint8_t banks;
    uint8_t activebank;
} OSPfs;

typedef struct OSPfsState {
    uint32_t file_size;                 /* bytes: pages * 256 */
    uint32_t game_code;
    uint16_t company_code;
    char ext_name[4];
    char game_name[16];
} OSPfsState;

/* host side: which controllers are plugged in and with what (default: none) */
void cont_attach(int channel, int present, int pak, int rumble);
int32_t osContInit(OSMesgQueue *mq, uint8_t *bitpattern, OSContStatus *status);

/* rumble: the sink sees every __osMotorAccess call in order; the log keeps the first RUMBLE_LOG of them (the total keeps counting) */
#define RUMBLE_LOG 256
typedef struct RumbleEvent { int32_t channel; int32_t flag; } RumbleEvent;
typedef void (*RumbleSink)(int channel, int on, void *ud);
void rumble_set_sink(RumbleSink fn, void *ud);
int rumble_log(RumbleEvent *out, int max);   /* events logged since the last clear, oldest first (up to RUMBLE_LOG) */
void rumble_clear(void);
int32_t osMotorInit(OSMesgQueue *mq, OSPfs *pfs, int32_t channel);
int32_t __osMotorAccess(OSPfs *pfs, int32_t flag);

/* pak: attach a blank formatted-on-demand pak image to a channel (or none), move it to / from a host file */
int pak_attach(int channel, int present);       /* present 0 removes it; a new pak is zeroed (osPfsInitPak formats it) */
int pak_image_save(int channel, const char *path);    /* 0 ok, -1 error */
int pak_image_load(int channel, const char *path);    /* attaches the file's 32 KB as the channel's pak; 0 ok, -1 error */
const uint8_t *pak_image(int channel);          /* the 32 KB image or NULL (tests compare it) */
int32_t osPfsInitPak(OSMesgQueue *mq, OSPfs *pfs, int32_t channel);
int32_t osPfsFileState(OSPfs *pfs, int32_t file_no, OSPfsState *state);
int32_t osPfsFreeBlocks(OSPfs *pfs, int32_t *bytes_not_used);
int32_t osPfsDeleteFile(OSPfs *pfs, uint16_t company_code, uint32_t game_code, uint8_t *game_name, uint8_t *ext_name);
int32_t osPfsReadWriteFile(OSPfs *pfs, int32_t file_no, uint8_t flag, int32_t offset, int32_t nbytes, uint8_t *buffer);
int32_t osPfsAllocateFile(OSPfs *pfs, uint16_t company_code, uint32_t game_code, uint8_t *game_name, uint8_t *ext_name,
                          int32_t nbytes, int32_t *file_no);
int32_t osPfsRepairId(OSPfs *pfs);

#endif
