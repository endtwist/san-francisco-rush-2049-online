/*
 * boot — what the host provides for the game's own boot, and how the pieces fit.
 *
 * The game boots from its own decompiled boot spine. The host provides only hardware: the
 * power-on copy (the boot segment's data sections from the resources folder and the boot
 * info word osTvType, boot_res.c), the CPU's thread switch (libultra's
 * __osDispatchThread: every N64 thread runs on its own host thread, one at a time,
 * boot_os.c), VI retrace, SP/DP task completion, SI controller reads and PI DMA from the
 * resources folder (boot_os.c, boot_res.c), and the endpoints where a gfx or audio RSP
 * task goes to a hook and osViSwapBuffer goes to the present hook. Everything else (the
 * boot, idle and main threads, the scheduler, the loader, sim and game threads, the game loop
 * and what it calls) is game code, called directly. The spine is boot_spine.c, the scheduler
 * boot_sched.c; boot_adapters.c installs the remaining hand tables.
 *
 * ROM: none (C helper)
 */
#ifndef GC_BOOT_H
#define GC_BOOT_H
#include "pp_rt.h"

/* ---- host hardware hooks (all optional) ---------------------------------- */
struct OSScTask;
struct OSViMode;
struct OSThread;
typedef struct {
    /* once per VI retrace (60 Hz field), after the VI manager ran; return
     * nonzero to stop the machine (boot_run returns) */
    int  (*retrace)(void *user, u32 field);
    /* controller state for port `ch` at SI read time: buttons, stick. Ports 0..3 are the console's controllers (the PIF read); ports 4..15
     * are the online version's seat pads (NEW: a remote player's pad the host hands over per field, read after the PIF read, boot_spine.c),
     * present only when the host says so */
    void (*pad)(void *user, int ch, u16 *buttons, s8 *x, s8 *y, int *present);
    /* RSP task started (osSpTaskStartGo): type 1 gfx, 2 audio; the task is the scheduler's record (its embedded OSTask has the
     * type, flags, ucode and data pointers) */
    void (*sp_task)(void *user, const struct OSScTask *task, u32 type);
    /* VI shows a new framebuffer (the swap took effect at this retrace); mode is the VI mode in force */
    void (*present)(void *user, u32 framebuffer, const struct OSViMode *mode);
    /* AI: osAiSetNextBuffer(buffer, length): the buffer is the host memory of the samples */
    void (*audio)(void *user, const void *buffer, u32 length);
    void *user;
} BootHooks;

typedef struct {
    const char *resources;       /* the single resources folder (data/MANIFEST.txt v2) */
    BootHooks hooks;
    int verbose;                 /* 1: thread switches / events to stderr */
} BootConfig;

/* Power on and run until a hook asks to stop (or every thread is dead).
 * Returns 0 on a clean stop, -1 on a resource error. */
int  boot_run(const BootConfig *cfg);
/* the boot start-up of the runtime and the opt-in screens (also done by boot_run) */
void boot_install(void);
/* the ONLINE screens (boot_online.c; NEW, not original behaviour): off unless
 * boot_online_set(1) is called before boot_run; boot_install() runs boot_online_install() */
extern int boot_online_on;
void boot_online_set(int on);
void boot_online_install(void);
/* the remastered menus (boot_online.c; NEW, not original behaviour): labels on their pills' faces, the main menu's player-count coin
 * round. Off (the ROM's screens) unless the host's high-quality look is on (gcb_set_view_detail, gcb_view_build_settings_set) */
extern u8 boot_menu_remaster;
void boot_menu_remaster_set(int on);

/* ---- the boot spine (boot_spine.c: native C on the typed platform objects of game/native/platform.h) ---------------------------
 * The machine's first code (ROM: 0x80000400) starts the idle thread; every thread is started by a function pointer on a static OSThread,
 * every queue is a static OSMesgQueue with its own message slots. The queues other units wait on are reached through the accessors below
 * (one object each; the ROM kept them at fixed addresses of its .bss). */
void bsp_entry(void);                           /* ROM: 0x80000400: start the machine; the idle thread never returns */
u32  bsp_vi_mode_index(void);                   /* ROM: 0x80001DFC: VI mode index of osTvType (NTSC 0, PAL 14, MPAL 28) */
s32  bsp_game_loop(void);                       /* ROM: 0x800FD464: one pass of the game thread */
s32  bsp_pad_read(void);                        /* ROM: 0x800E73D8: read the controllers once per retrace; 1 when read */
void bsp_vi_tick_start(void);                   /* ROM: 0x80001350 viTickStart: restart the frame time measure */
s32  bsp_inflate(u32 rom, void *dst, u32 alloc);   /* ROM: 0x800026C0: DEFLATE stream at cartridge address rom into dst, under the decompressor lock; bytes written (0: lock busy) */
s32  bsp_lzss(u32 rom, void *dst);                 /* ROM: 0x80002660: the game's LZSS stream at cartridge address rom into dst, under the lock */
struct OSThread *boot_sim_thread(void);              /* the sim thread (ROM: 0x80034840, id 5): the game thread stops it around a read of the car state */
OSMesgQueue *boot_frame_queue(void);           /* the main thread's queue: the scheduler's retrace messages and the frame events (60 slots; ROM: 0x8002ECF8) */
OSMesgQueue *boot_event_queue(void);           /* the second event queue of frame_event_dispatch (8 slots; ROM: 0x8002ECC0) */
OSMesgQueue *boot_dma_queue(void);             /* resource DMA completion (8 slots; ROM: 0x80035410) */
OSMesgQueue *boot_pi_queue(void);              /* the inflate input window DMA completion (8 slots; ROM: 0x80035428) */
OSMesgQueue *boot_loader_ready_queue(void);    /* one token while the loader thread is idle (ROM: 0x80035440) */
OSMesgQueue *boot_loader_request_queue(void);  /* a load request for the loader thread: the slot index is in loader_slot (ROM: 0x80156BB0) */
OSMesgQueue *boot_sim_queue(void);             /* the simulation thread's scheduler client queue (8 slots; ROM: 0x8017A498) */
OSMesgQueue *boot_si_message_queue(void);      /* the controller (SI) message queue pad_init creates and pad_read, the pak and rumble code wait on (ROM: 0x80035458) */
/* libultra's osTvType (a root of the native state): 0 PAL, 1 NTSC, 2 MPAL; the boot info word the power-on sets */

/* ---- kernel API used by the hand ports ------------------------------------ */
/* busy-wait in game code (e.g. game_loop's spin on __osScTaskCount): on the
 * N64 the spinning thread keeps the CPU and hardware time passes; here the
 * next hardware event is delivered (it may preempt the caller). */
void boot_os_spin(void);
/* the idle thread's `b .` loop: the host hardware clock (never returns) */
void boot_os_idle(void) __attribute__((noreturn));
u32  boot_os_field(void);            /* VI retraces since power-on */
/* COUNT at power-on of the game (ROM: 0x80000400): the PIF boot and the IPL3 (checksum, 1 MB copy) have run
 * by then. Emulator (tools/sbs m64sbs, SBS_CALLS): osInitialize at COUNT 6405067 in its VI 0, VI fields
 * of 811092 counts there; in the host's 781250-count fields that is 6405067 * 781250 / 811092. Field k
 * of the host starts at COUNT = BOOT_COUNT0 + k * 781250. It decides when osContInit's 500 ms power-on
 * wait (osGetTime < 0x0165A0BC) ends: field 22 instead of 30. */
#define BOOT_COUNT0 6169409ull
/* thread t's (NULL: the running one) scheduling priority */
void boot_os_set_host_pri(struct OSThread *t, s32 pri);
/* the next hardware event if it is not the VI retrace (0: nothing done) */
int  boot_os_spin_in_field(void);
/* side-by-side only (tools/sbs): COUNT ticks a buffer of len bytes that starts
 * playing at COUNT now plays (dflt = the host's hardware model); NULL otherwise */
extern u64 (*boot_os_ai_len_hook)(u32 len, u64 now, u64 dflt);
int  boot_os_thread_count(void);
const char *boot_os_current_name(void);
#include <stdio.h>
void boot_os_dump(FILE *f);         /* every thread: state, the queue it waits on */

/* stats for the runner */
typedef struct { u32 gfx_tasks, audio_tasks, swaps, si_reads, pi_dmas, res_loads, inflates, ai_events; } BootStats;
extern BootStats boot_stats;

/* ---- controller accessories (boot_pak.c: the hardware; boot_pfs.c: the game's
 * libultra Controller Pak / Rumble Pak code) ------------------------ */
enum { BOOT_PAK_NONE = 0, BOOT_PAK_MEM = 1, BOOT_PAK_RUMBLE = 2 };
/* put an accessory into controller `port` (0..3), at any time (hot-plug). MEM:
 * `path` is the 32 KB image file (created blank and formatted when missing;
 * NULL = memory only: the port's previous pak again, else a blank one). 0 ok, -1 the file could not be used
 * (the pak still works, in memory). */
int  boot_pak_insert(int port, int kind, const char *path);
int  boot_pak_kind(int port);
int  boot_pak_motor(int port);                 /* Rumble Pak motor: 1 on */
extern void (*boot_pak_motor_hook)(int port, int on);   /* motor changes (SI time, boot thread) */
const u8 *boot_pak_image(int port);            /* the 32 KB SRAM of a Controller Pak, else NULL */
void boot_pak_counts(int port, unsigned long *reads, unsigned long *writes);   /* joybus block commands */
void boot_pak_format(u8 *img32k);              /* a blank formatted pak */
void boot_pak_format_serial(u8 *img32k, u32 serial);   /* ... with this serial number */
u8   boot_pak_crc(const u8 *data32);           /* the accessory data CRC */
void boot_os_pif_exec(u8 *ram64);             /* boot_os.c: one joybus block through the PIF model (tests) */
void boot_os_config_set(const BootConfig *cfg);   /* boot_os.c: the host hooks (the PIF's pad hook) without boot_run: the per-function harness */
extern int (*boot_os_si_read_hook)(u8 *block);   /* boot_os.c: the harness's PIF read (NULL in the game) */
/* PIF side (boot_os.c) */
void boot_pak_power_on(void);
u8   boot_pak_status(int port);
int  boot_pak_joybus(int port, const u8 *cmd, int tx, u8 *res, int rx);

/* the host's per-frame hook (NULL in the game): called at every entry to game_loop (ROM: 0x800FD464), before its first statement. The app's
 * and the runner's options (unlock all, exit game) and the side-by-side frame count use it; the original has no such call. */
extern void (*boot_game_loop_hook)(void);
/* the host's EXIT GAME hook (NULL in the game): called after the main menu's EXIT GAME item called the empty function (ROM: 0x800EE7AC) */
extern void (*boot_exit_game_hook)(void);
/* the host's start-at-the-title option (0 in the game; NEW, not original behaviour): the start-up screen (front-end state 2, the
 * MIDWAY legal screen) requests the title at once on its first visit (boot_frontend.c fe_startup_screen). The web build's default. */
extern int boot_startup_skip;
void boot_startup_skip_set(int on);
/* the host's request for the MAIN MENU (0 in the game; NEW, not original behaviour; the online screens' open request, boot_online.c): while
 * it is set the title leaves as its START does (no profile choice), the after-title screen takes its START path and the attract mode
 * leaves as START does (to the MAIN MENU). Whoever set it clears it. */
extern int boot_menu_request;
/* the host's code-image hook (NULL in the game): called when boot_res_load_code has loaded a code image (boot_res_overlay says which overlay
 * is resident), before the game's code runs on it */
extern void (*boot_res_code_loaded_hook)(void);

/* ---- resources (boot_res.c) ----------------------------------------------- */
int  boot_res_open(const char *dir);         /* 0 ok */
int  boot_res_power_on(void);                /* IPL3: boot-segment data sections, boot info */
extern u32 boot_res_mem_size;                /* the RAM size the IPL3 reports (osMemSize): 8 MB with the Expansion Pak (the default), 4 MB without; the runner sets it */
/* code image / resource loaders (decoded bytes from the resources folder) */
const GcResEntry *boot_res_code_image(u32 rom);   /* the code image at cartridge offset rom, NULL: none */
long boot_res_load_code(const GcResEntry *image); /* the image's data sections into the state they initialise, code cleared; image size */
long boot_res_load_by_rom(u32 rom, void *dst, u32 maxlen); /* resource whose table rom == rom, decoded into the host buffer dst (NULL: its size only) */
int  boot_res_pi_read(u32 rom, void *dst, u32 len);        /* raw cartridge bytes (raw resources) into the host buffer dst */
/* the same two into the game's memory block that a typed pointer names */
long boot_res_load_by_rom_n64(u32 rom, void *dst, u32 maxlen);
int  boot_res_pi_read_n64(u32 rom, void *dst, u32 len);
/* which overlay image is resident in the overlay region: 0 none, 1 ovl_a (front end), 2 ovl_b (battle HUD) */
extern int boot_res_overlay;
long boot_res_consumed(u32 rom);   /* LZSS: compressed bytes the ROM decoder reads (MANIFEST) */
extern const char *(*boot_res_thread_name)(void);   /* cartridge-log thread names (boot_run sets it) */
extern u32 boot_res_overlay_rom;
/* the online version's seat pads (NEW): port 4..15's state from the host's pad hook (0: no pad there) */
int boot_os_seat_pad(int port, u16 *buttons, s8 *x, s8 *y);
#endif
