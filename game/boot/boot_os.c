/*
 * boot_os -- power on, and the host side of the machine's devices.
 *
 * The N64's CPU and RCP are native platform code: the threads, message queues, events, the clock and the hardware time are
 * game/native/platform.c, the video interface and its manager, the RSP task interface, the PI manager and its DMA, the interrupt
 * and COMPARE registers and osInitialize are game/native/hw.c. Every thread the game creates (osCreateThread) has a host
 * pthread that runs its function; exactly one runs at a time (a baton), and the baton moves only where libultra's
 * __osDispatchThread would run: a blocking osRecvMesg / osSendMesg, osStartThread / osSetThreadPri / osYieldThread / osStopThread /
 * osDestroyThread, a message that wakes a higher-priority thread, or a hardware event for a waiting higher-priority thread.
 * Priorities and FIFO order among equals are libultra's, so the game runs deterministically with the N64's scheduling.
 *
 * What this file keeps: the PIF (the SI transfer of the controller block: the joybus commands and the accessories of boot_pak.c),
 * and boot_run, which hands the BootConfig hooks of
 * the host program (tools/playable, tools/sbs, the app) to the devices and starts the power-on thread.
 * Hardware time: the CPU is infinitely fast, so time passes only when every thread is waiting or one busy-waits (boot_os_spin).
 * COUNT starts at BOOT_COUNT0 (boot.h), as after the PIF boot, which decides whether osContInit waits for its 500 ms power-on deadline.
 *
 * ROM: 0x8000E4B0  __osSiRawStartDma
 */
#define _XOPEN_SOURCE 700
#include "boot.h"
#include "native/layout.h"
#include "native/hw.h"
#include "native/kernel_view.h"
#include <stdio.h>
#include <string.h>

BootStats boot_stats;

/* ---- threads ---------------------------------------------------------------- */
static OSThread g_boot_thread;         /* the power-on context: priority -1, the code the IPL3 jumps to */
const OSThread *boot_os_power_on_thread(void) { return &g_boot_thread; }   /* native/kernel_view.h */

/* ---- the kernel API the hand ports and the host tools use ------------------ */
const char *boot_os_current_name(void) { return kernel_thread_name(kernel_thread_current()); }
void boot_os_dump(FILE *f) { kernel_dump(f); }
u32 boot_os_field(void) { return video_count(); }
int boot_os_thread_count(void) { return kernel_thread_count() - 1; }      /* not the power-on context */
void boot_os_spin(void) { hw_tick(); }
int boot_os_spin_in_field(void) { return hw_tick_in_field(); }
void boot_os_idle(void) { hw_idle(); }
/* tools/sbs: the scheduling priority of thread t (NULL: the running one) */
void boot_os_set_host_pri(OSThread *t, s32 pri) { osSetThreadPri(t, pri); }

/* tools/sbs (side by side with the emulator) replaces the play time of a buffer with the emulator's own AI timing model; NULL in
 * every other run */
u64 (*boot_os_ai_len_hook)(u32 len, u64 now, u64 dflt);
static u64 ai_len_hook(u32 len, u64 now, u64 dflt) { return boot_os_ai_len_hook ? boot_os_ai_len_hook(len, now, dflt) : dflt; }

/* ---- SI: the PIF (controllers) ------------------------------------------ */
/* ROM: 0x8000E4B0 __osSiRawStartDma (dir, buf): 64 bytes of the caller's block <-> PIF RAM; the SI interrupt follows (hardware event).
 * OS_WRITE (1): the command block goes to the PIF. OS_READ (0): the PIF runs the joybus commands and the block with the responses
 * comes back. Never busy -> 0.
 * Joybus (the PIF's own protocol, per channel, from byte 0): 0x00 skip channel, 0xFF padding, 0xFE end, else tx = b & 0x3F,
 * rx = next & 0x3F, tx command bytes, rx response bytes. Commands: 0x00 / 0xFF status -> {0x05, 0x00, pak}: a standard controller,
 * pak 0x02 = no Controller Pak (as every captured menu dump: dumps/m64ctl a1/c1, status words 00050200), 0x01 = an accessory
 * inserted (boot_pak_status); 0x01 read -> {buttons hi, lo, stick x, y}; 0x02 / 0x03 accessory read / write -> the accessory in
 * that controller (boot_pak.c: Controller Pak or Rumble Pak). No device (or no accessory for 0x02 / 0x03): rx byte |= 0x80.
 * The control byte (63) is cleared once the PIF ran the block. */
static const BootConfig *g_cfg;
static u8 g_pif[64];

static void pif_run(void)
{
    int ch = 0;
    for (int i = 0; i < 63 && ch < 6;) {
        u8 b = g_pif[i];
        if (b == 0xFE) break;
        if (b == 0xFF) { i++; continue; }
        if (b == 0x00) { ch++; i++; continue; }
        int tx = b & 0x3F, rx = g_pif[i + 1] & 0x3F;
        if (i + 2 + tx + rx > 63) break;
        u8 *cmd = &g_pif[i + 2], *res = &g_pif[i + 2 + tx];
        u16 btn = 0; s8 x = 0, y = 0; int present = ch < 4;
        if (g_cfg && g_cfg->hooks.pad && ch < 4) g_cfg->hooks.pad(g_cfg->hooks.user, ch, &btn, &x, &y, &present);
        if (!present || ch >= 4) {
            g_pif[i + 1] |= 0x80;
        } else if ((cmd[0] == 0x00 || cmd[0] == 0xFF) && rx >= 3) {
            res[0] = 0x05; res[1] = 0x00; res[2] = boot_pak_status(ch);
        } else if (cmd[0] == 0x01 && rx >= 4) {
            res[0] = (u8)(btn >> 8); res[1] = (u8)btn; res[2] = (u8)x; res[3] = (u8)y;
        } else if ((cmd[0] == 0x02 || cmd[0] == 0x03) && boot_pak_joybus(ch, cmd, tx, res, rx)) {
            /* answered by the accessory */
        } else {
            g_pif[i + 1] |= 0x80;   /* a command the controller does not answer */
        }
        i += 2 + tx + rx;
        ch++;
    }
    g_pif[63] = 0;
}

/* the online version's seat pads (NEW, boot.h): ports past the console's four have no joybus channel; the host's pad hook gives them */
int boot_os_seat_pad(int port, u16 *buttons, s8 *x, s8 *y)
{
    int present = 0;

    *buttons = 0;
    *x = 0;
    *y = 0;
    if (port >= 4 && g_cfg && g_cfg->hooks.pad) g_cfg->hooks.pad(g_cfg->hooks.user, port, buttons, x, y, &present);
    return present;
}

/* the PIF alone, for tools/gate/pak_selftest.c: run one 64-byte joybus block in place, as an OS_READ of __osSiRawStartDma does
 * after its write */
void boot_os_pif_exec(u8 *ram64)
{
    memcpy(g_pif, ram64, 64);
    pif_run();
    memcpy(ram64, g_pif, 64);
}

/* the per-function harness: a read of PIF RAM leaves the block as it is (the recording's switch event at the SI wait holds what the PIF wrote into
 * it); NULL in the game */
int (*boot_os_si_read_hook)(u8 *block);

s32 __osSiRawStartDma(s32 direction, void *buffer)
{
    u8 *block = (u8 *)buffer;
    if (direction == OS_WRITE) {
        memcpy(g_pif, block, 64);
    } else if (!boot_os_si_read_hook || !boot_os_si_read_hook(block)) {
        pif_run();
        memcpy(block, g_pif, 64);
        boot_stats.si_reads++;
    }
    hw_si_started();
    return 0;
}

/* ---- the host's hooks, handed to the devices ----------------------------------- */
/* the timer list of libultra's timer code (boot_libultra.c): __osTimerServicesInit makes it an empty circular list */
void bl_timers_reset(void);             /* boot_libultra.c */
void bl_timer_interrupt(void);          /* boot_libultra.c: __osTimerInterrupt */

static void present_hook(void *user, u32 framebuffer, const OSViMode *mode)
{
    (void)user;
    if (g_cfg && g_cfg->hooks.present) g_cfg->hooks.present(g_cfg->hooks.user, framebuffer, mode);
}
static void sp_task_hook(void *user, const OSScTask *task, u32 type)
{
    (void)user;
    if (g_cfg && g_cfg->hooks.sp_task) g_cfg->hooks.sp_task(g_cfg->hooks.user, task, type);
}
/* the cartridge: the resources folder (boot_res.c); the destination is a host buffer */
static int cart_read_hook(u32 rom, void *dst, u32 len) { return boot_res_pi_read(rom, dst, len); }
static int cart_read_word_hook(u32 rom, u32 *word)
{
    u8 bytes[4];
    if (boot_res_pi_read(rom, bytes, 4) != 0) return -1;
    *word = (u32)bytes[0] << 24 | (u32)bytes[1] << 16 | (u32)bytes[2] << 8 | bytes[3];
    return 0;
}
static void stat_hook(HwStat what)
{
    switch (what) {
    case HW_STAT_GFX_TASK: boot_stats.gfx_tasks++; break;
    case HW_STAT_AUDIO_TASK: boot_stats.audio_tasks++; break;
    case HW_STAT_SWAP: boot_stats.swaps++; break;
    case HW_STAT_PI_DMA: boot_stats.pi_dmas++; break;
    }
}
static int retrace_hook(void *user, u32 field)
{
    (void)user;
    boot_stats.ai_events = hw_ai_events();
    return g_cfg && g_cfg->hooks.retrace && g_cfg->hooks.retrace(g_cfg->hooks.user, field);
}
static void audio_hook(void *user, const void *buffer, u32 length)
{
    (void)user;
    if (g_cfg && g_cfg->hooks.audio) g_cfg->hooks.audio(g_cfg->hooks.user, buffer, length);
}

/* ---- power on --------------------------------------------------------------- */
/* the code the IPL3 jumps to (bsp_entry: clear .bss, boot_main) runs as the thread of priority -1 */
void bsp_entry(void);
static void power_on_entry(void *arg)
{
    (void)arg;
    bsp_entry();
    /* a thread function that returns: libultra's __osCleanupThread -> osDestroyThread(NULL) */
    fprintf(stderr, "[boot] %s: entry returned (thread destroyed)\n", kernel_thread_name(&g_boot_thread));
}

void boot_os_config_set(const BootConfig *cfg)
{
    g_cfg = cfg;
}

int boot_run(const BootConfig *cfg)
{
    static const HwDevices devices = { present_hook, sp_task_hook, cart_read_hook, cart_read_word_hook, bl_timer_interrupt, bl_timers_reset,
                                          stat_hook, NULL };
    static const HwHost host = { retrace_hook, audio_hook, NULL };

    g_cfg = cfg;
    boot_res_thread_name = boot_os_current_name;     /* names the thread in the cartridge log */
    if (boot_res_open(cfg->resources) != 0) return -1;
    pp_spin_hook = boot_os_spin;          /* ports' busy-waits hand on hardware time (pp_spin) */
    boot_install();
    if (boot_res_power_on() != 0) return -1;
    boot_pak_power_on();                             /* accessories inserted before power-on are no "change" */
    hw_devices_set(&devices);
    hw_host_set(&host);
    audio_if_len_hook = ai_len_hook;
    clock_set_origin(BOOT_COUNT0);
    /* the CPU starts (the IPL3 jumps there); the power-on context is a thread of priority -1 that never runs again once
     * the boot code starts the idle thread (osStartThread preempts it); this caller waits for the machine to halt */
    osCreateThread(&g_boot_thread, 0, power_on_entry, NULL, NULL, -1);
    osStartThread(&g_boot_thread);
    return kernel_run() == 0 ? 0 : -1;
}
