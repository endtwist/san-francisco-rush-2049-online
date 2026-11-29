/* tools/sbs/sbs_runner.h — the side-by-side (sbs) hooks of the playable runner.
 * Included by tools/playable/run.c; everything is inert unless a --sbs-* flag is given, so the
 * runner's default behaviour is unchanged. Read-only with respect to the game: the hooks read the
 * mirror and change only what the pads return (from the sbs input log instead of the script).
 *
 *   --sbs-out DIR        write DIR/frames.txt ("n field state frame_counter") and DIR/hash.bin
 *                        (SbsRec per sbs frame, tools/sbs/sbs_common.h) at every game_loop entry
 *   --sbs-input FILE     pads come from the sbs input log (by sbs frame), not from --script
 *   --sbs-input-vi FILE  pads come from the emulator's input_vi.txt: the value its SI reads returned
 *                        at the same VI field (preferred with --sbs-sync: the sim thread reads per
 *                        retrace, so this is exactly what the emulator's game saw)
 *   --sbs-mask FILE      expected-different words (tools/sbs/expected.txt), zeroed before hashing
 *   --sbs-trace A,B,..   append the words at those addresses to every frames.txt line
 *   --sbs-frames N       stop at the first retrace after sbs frame N
 *   --sbs-dump LIST      full 8 MB mirror (big-endian) at those sbs frames -> DIR/d_<n>.bin
 *   --sbs-watch LO HI FROM TO   write watch on [LO,HI) during sbs frames FROM..TO -> DIR/watch.txt:
 *       the mirror pages holding the range are made read-only (mprotect); the write fault
 *       handler logs "W frame=<n> port=<running ported function addr name> pc=<host pc>
 *       off=<pc - image base> addr=<guest addr> old=<word>", unprotects, and the page is
 *       re-protected at the next port entry / retrace (a later store by the SAME port before
 *       that is not seen again; the "A" line then gives the value after).
 *   --sbs-sync FILE      timing alignment: FILE = the emulator's sync.txt ("target vi n": every call of
 *                        game_loop, of its direct callees (the frame phases: frame_submit_and_poll_inputs,
 *                        process_inputs, fe_screen_dispatch, ... Input_ProcessGameplayPad) and of the
 *                        VI-tick time functions viTickStart / viScheduleTick / viDeadlineAdd, in order). At the k-th such port entry, while the host's VI
 *                        field < the emulator's VI count at its k-th call, boot_os_spin() lets hardware
 *                        time pass (the other threads run
 *                        their retraces, exactly as when the N64 CPU is still busy before the
 *                        jal). This is the one hook that changes the run: it makes the host's
 *                        infinitely fast CPU as slow as the emulator's, frame by frame, so that
 *                        VI-driven work (sim thread pad reads / race steps, VI tick counter,
 *                        timers) lines up. If the host is already LATER than the emulator at an
 *                        entry (it cannot go back), a "LATE k ..." line goes to frames.txt; if the call sequences differ,
 *                        "SYNCLOST k ..." and no further syncing.
 * sbs frame n = the n-th entry of game_loop 0x800FD464 (boot_game_loop_hook). */
#ifndef SBS_RUNNER_H
#define SBS_RUNNER_H
#include "../sbs/sbs_common.h"
#include "native/platform.h"   /* the kernel's own thread handles: OSThread, osYieldThread */
#include <sys/mman.h>
#include <signal.h>
#include <dlfcn.h>
#ifndef __EMSCRIPTEN__
#include <execinfo.h>
#endif
#include <unistd.h>
#include "../../game/core/test/rdram_mirror.h"   /* the memory image of the test and export tools (gc_r* / gc_w*, dumps, fixtures) */
#if __has_include("runtime/pp_mem.h")
#include "runtime/pp_mem.h"   /* the address accessors (a tree before game/runtime/pp_mem.h has them in pp_rt.h) */
#endif

static int sbs_on, sbs_in_on, sbs_in_vi;
static const char *sbs_dir, *sbs_dump_list;
static FILE *sbs_frames_f, *sbs_hash_f, *sbs_watch_f;
static uint8_t *sbs_mask;
static uint32_t sbs_n;                /* game_loop entries so far */
static long sbs_stop = -1;
static int sbs_stop_now;
static uint32_t sbs_w_lo, sbs_w_hi, sbs_w_from, sbs_w_to, sbs_w_active, sbs_w_pending, sbs_w_last_addr;
static uintptr_t sbs_w_pg_lo, sbs_w_pg_hi;
static void sbs_protect(int on);
typedef struct { uint32_t target, vi, thr, aux; } SbsSync;   /* aux: 0x8000BE70 entries: COUNT to the next VI */
static SbsSync *sbs_sync; static uint32_t sbs_nsync, sbs_ksync, sbs_sync_lost, sbs_kload;
static void sbs_sync_load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "run: cannot open %s\n", path); exit(2); }
    char l[256]; unsigned t, v, nn, th, ax; uint32_t cap = 0;
    while (fgets(l, sizeof l, f)) {
        th = 0; ax = 0;
        if (sscanf(l, "%x %u %u %x %u", &t, &v, &nn, &th, &ax) < 2) continue;
        if (sbs_nsync == cap) { cap = cap ? cap * 2 : 4096; sbs_sync = realloc(sbs_sync, cap * sizeof *sbs_sync); }
        sbs_sync[sbs_nsync++] = (SbsSync){ t, v, th, ax };
    }
    fclose(f);
}
/* race_sim_step order (D4): the emulator's sequence holds the sim thread's
 * race_sim_step calls between the game thread's points; sbs_simidx[s] = index of the s-th, and the
 * runner keeps the same interleaving (sbs_sim_gate / the game-side check in sbs_sync_point) */
/* ordered thread steps: stream 0 = the sim thread's race_sim_step, 1 = the audio thread's per-frame
 * MusyX work 0x8008ABE4 (thread 0x80035260): each keeps its emulator interleaving with the game thread */
/* Stream 1 (audio) is OFF by default (SBS_SYNC_AUDIO=1 turns it on): delaying an audio frame livelocks
 * the runner, because the ported streamer busy-waits (dma_wait_complete) for DMA work the delayed frame
 * would issue, without letting hardware time pass (/D7) */
/* stream 2 = the sim thread's osContGetReadData 0x80009854 (its pad read's SI completed;  D10),
 * on unless SBS_SYNC_PAD=0 */

#define SBS_NSTREAM 3
static const uint32_t sbs_st_target[SBS_NSTREAM] = { 0x800E6AF8u, 0x8008ABE4u, 0x80009854u };
static const uint32_t sbs_st_thread[SBS_NSTREAM] = { 0x80034840u, 0x80035260u, 0x80034840u };
static int sbs_st_on(int q)
{
    if (q == 0) return 1;
    if (q == 2) { const char *e = getenv("SBS_SYNC_PAD"); return !e || e[0] != '0'; }
    const char *e = getenv("SBS_SYNC_AUDIO"); return e && e[0] == '1';
}
static uint32_t *sbs_stidx[SBS_NSTREAM], sbs_stn[SBS_NSTREAM], sbs_stdone[SBS_NSTREAM];
static uint32_t sbs_sim_order_waits, sbs_sim_order_gaveup, sbs_kdone;
static OSThread *sbs_gate_thr; static u32 sbs_gate_need; static s32 sbs_gate_pri;   /* the stream thread waiting at priority 1 */
static void sbs_sim_index(void)
{
    for (int q = 0; q < SBS_NSTREAM; q++) {
        sbs_stidx[q] = malloc(sizeof(uint32_t) * (sbs_nsync + 1));
        if (!sbs_st_on(q)) continue;
        for (uint32_t i = 0; i < sbs_nsync; i++) if (sbs_sync[i].target == sbs_st_target[q]) sbs_stidx[q][sbs_stn[q]++] = i;
    }
}
/* number of emulator stream-q entries before sequence index k */
static uint32_t sbs_st_before(int q, uint32_t k)
{
    uint32_t lo = 0, hi = sbs_stn[q];
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (sbs_stidx[q][m] < k) lo = m + 1; else hi = m; }
    return lo;
}
/* the emulator's AI buffer starts (osAiSetNextBuffer of the AI thread, "8000BE70" in sync.txt; sbs_ai_len) */
static uint32_t *sbs_ai_idx, sbs_ai_n, sbs_ai_b;
static int sbs_st_behind(uint32_t k)
{
    /* the AI buffer starts the emulator made before sequence point k must have been made here too
     *: the emulator's game thread reaches a point somewhere inside its VI field, the host's at
     * the field start; AI interrupts (in-field events) before the point then still have to pass here.
     * SBS_SYNC_AI=0: off */
    static int ai_on = -1;
    if (ai_on < 0) { const char *e = getenv("SBS_SYNC_AI"); ai_on = !e || e[0] != '0'; }
    if (ai_on && sbs_ai_n) {
        uint32_t lo = 0, hi = sbs_ai_n;
        while (lo < hi) { uint32_t m = (lo + hi) / 2; if (sbs_ai_idx[m] < k) lo = m + 1; else hi = m; }
        if (sbs_ai_b < lo) return 1;
    }
    for (int q = 0; q < SBS_NSTREAM; q++) {
        if (q == 2) {   /* pad reads are matched by field (see sbs_sync_point): only this field's read counts */
            uint32_t s2 = sbs_stdone[q], f = boot_os_field();
            while (s2 < sbs_stn[q] && sbs_sync[sbs_stidx[q][s2]].vi < f) s2++;
            if (s2 < sbs_st_before(q, k) && sbs_sync[sbs_stidx[q][s2]].vi == f) return 1;
            continue;
        }
        if (sbs_stdone[q] < sbs_st_before(q, k)) return 1;
    }
    return 0;
}
static uint32_t sbs_sync_skips, sbs_sync_misses;
static int sbs_is_sync(uint32_t a)
{
    if (pp_ld_u32(0x8002C3E0u) != 0x800344E0u) return 0;   /* game thread only (emulator: the same filter) */
    static const uint32_t ph[] = { 0x800FD464u, 0x80001350u, 0x800014F0u, 0x8000153Cu, 0x800C9AE0u /* frame_submit_and_poll_inputs */, 0x800EDDC0u /* gfx_frame_begin */, 0x800C997Cu /* process_inputs */,
    0x800CA3B4u /* playgame_state_change */, 0x800FD238u /* fe_screen_dispatch */, 0x800DB81Cu /* RaceStateMachine_Update */,
    0x800FBF88u /* countdown */, 0x800FBC30u /* controller_missing_ticker */, 0x800F733Cu /* UpdateActiveObjects */,
    0x800B0868u /* PhysicsObjectList_Update */, 0x800B811Cu /* view_records_update */, 0x800A04C4u /* Input_ProcessGameplayPad */,
    0x80097798u /* resource_request */, 0x800BB9B0u /* race_load_venue */ };
    for (unsigned i = 0; i < sizeof ph / sizeof ph[0]; i++) if (a == ph[i]) return 1;
    /* game-thread osRecvMesg / osSendMesg (also in the emulator's sync.txt) as sync points made the
     * title diverge with busy waits (state 0x40000000 3 frames early); with blocked waits after an
     * osRecvMesg they are on (SBS_SYNC_MSG=0: off; ) */
    static int msg = -1;
    if (msg < 0) { const char *e = getenv("SBS_SYNC_MSG"); msg = !e || e[0] != '0'; }
    return msg && (a == 0x80007270u || a == 0x800075E0u) && pp_ld_u32(0x8002C3E0u) == 0x800344E0u;   /* game thread only */
}
/* is some N64 thread waiting on message queue q? (the host keeps waiters host-side: read the kernel's
 * own thread table through boot_os_dump into a memory stream) */
static int sbs_waits_on(u32 q)
{
    char buf[4096]; memset(buf, 0, sizeof buf);
    FILE *m = fmemopen(buf, sizeof buf - 1, "w");
    if (!m) return 0;
    boot_os_dump(m); fclose(m);
    char pat[40]; snprintf(pat, sizeof pat, "on mq 0x%08X", q);
    return strstr(buf, pat) != NULL;
}
/* wait as a BLOCKED thread until VI field v: drop the running thread to priority 1 (the host kernel's
 * osSetThreadPri port; the OSThread priority word is in the OS_THREAD mask), let hardware time pass
 * yielding (osYieldThread) to the other waiters at that priority, restore the priority */
static void sbs_wait_blocked(uint32_t v)
{
    s32 pri = osGetThreadPri(NULL);
    boot_os_set_host_pri(NULL, 1);   /* host-side only: RDRAM keeps the game's priority (batch 12) */
    while (boot_os_field() < v) { boot_os_spin(); osYieldThread(); }
    /* the emulator completes an SI read within the same VI (cycles); the host delivers SI done at the
     * next hardware step. If the sim thread still waits on the SI queue 0x80035458, deliver it now, so
     * its pad read and race step finish before this game_loop entry as in the emulator */
    /* off by default since the sim-step ordering (it moved race1p's lockstep end from 529 to 507 and
     * stunt1's from 617 to 739): SBS_SI_DRAIN=1 */
    if (getenv("SBS_SI_DRAIN")) for (int i = 0; i < 4 && sbs_waits_on(0x80035458u) && boot_os_field() == v; i++) boot_os_spin();
    boot_os_set_host_pri(NULL, pri);
}
/* the k-th sync call: spin the host clock to the emulator's VI count of the same call */
static void sbs_sync_point(uint32_t addr)
{
    if (!sbs_sync || sbs_sync_lost) return;
    if (addr == 0x80097164u && pp_ld_u32(0x8002C3E0u) == 0x80034690u) {
        /* the loader thread's k-th resource_load: the host loads in no time, the emulator in VI fields.
         * Spin BEFORE the load to the VI of the emulator's k-th "loaded" osSendMesg (its own sequence,
         * independent of the game frames), so the slot turns loaded at the same VI on both sides */
        while (sbs_kload < sbs_nsync && sbs_sync[sbs_kload].target != 0x800AC7E0u) sbs_kload++;
        if (sbs_kload >= sbs_nsync) return;
        uint32_t v = sbs_sync[sbs_kload++].vi;
        if (sbs_frames_f && getenv("SBS_LOADLOG")) fprintf(sbs_frames_f, "LOAD k=%u host=%u emu=%u n=%u slot=%d\n", sbs_kload - 1, boot_os_field(), v, sbs_n, pp_ld_s32(0x801569ACu));
        if (sbs_frames_f && getenv("SBS_LOADLOG") && atoi(getenv("SBS_LOADLOG")) > 1) boot_os_dump(sbs_frames_f);   /* who waits where */
        if (boot_os_field() < v) sbs_wait_blocked(v);   /* the emulator's loader computes in the background */
        if (boot_os_field() > v && sbs_frames_f) fprintf(sbs_frames_f, "LATE load k=%u host=%u emu=%u n=%u\n", sbs_kload - 1, boot_os_field(), v, sbs_n);
        return;
    }
    for (int q = 0; q < SBS_NSTREAM; q++) {
        if (addr != sbs_st_target[q] || pp_ld_u32(0x8002C3E0u) != sbs_st_thread[q]) continue;
        /* the s-th step of stream q: in the emulator it ran at VI vi after the game thread's sequence
         * entry need-1. Wait (as a blocked thread at priority 1) for that VI, then let the game thread
         * reach that point (yield, no time; give up when nothing moves) */
        if (q == 2) {
            /* pad reads: at most one per retrace on both sides, but the boot reads differ (the emulator's
             * sim thread reads during its 24-VI boot, BOOT_TIMING 0x80111964): match by VI field. Skip the
             * emulator's reads of earlier fields; no read in this field there -> not ordered */
            uint32_t f = boot_os_field(), s2 = sbs_stdone[q];
            while (s2 < sbs_stn[q] && sbs_sync[sbs_stidx[q][s2]].vi < f) s2++;
            sbs_stdone[q] = s2;
            if (s2 >= sbs_stn[q] || sbs_sync[sbs_stidx[q][s2]].vi != f) return;
        }
        uint32_t s = sbs_stdone[q]++;
        if (s >= sbs_stn[q]) return;
        uint32_t need = sbs_stidx[q][s], vi = sbs_sync[need].vi;
        static int simlog = -1;
        if (simlog < 0) { const char *g = getenv("SBS_SIMLOG"); simlog = g && g[0] == '1'; }
        if (simlog && sbs_frames_f) fprintf(sbs_frames_f, "STEP q=%d s=%u need=%u done=%u field=%u emu_vi=%u n=%u\n", q, s, need, sbs_kdone, boot_os_field(), vi, sbs_n);
        if (sbs_kdone >= need && boot_os_field() >= vi) return;
        /* only in the race states or when one is requested (pre-go 0x200000, go 0x100000, racing 0x400000): during loads the
         * waits disturbed the load-completion timing (stunt1 load finished 2 frames early) */
        if (q == 0 && getenv("SBS_SIM_RACE_ONLY") && !((pp_ld_u32(0x801174B4u) | pp_ld_u32(0x801174B8u)) & 0x700000u)) return;
        sbs_sim_order_waits++;
        OSThread *t = kernel_thread_current(); s32 pri = osGetThreadPri(t);
        /* wait at priority 1 until the game thread passes the point; it releases this thread at once there
         * (sbs_gate_*, end of the game-side path): the pad read (q 2) holds the pad lock 0x801497D0 */
        /* recorded BEFORE lowering: lowering switches to the game thread at once when it is runnable */
        if (boot_os_field() >= vi) { sbs_gate_thr = t; sbs_gate_need = need; sbs_gate_pri = pri; }   /* the game side releases the pad read at its point */
        boot_os_set_host_pri(NULL, 1);   /* host-side only: RDRAM keeps the game's priority */
        while (boot_os_field() < vi) { boot_os_spin(); osYieldThread(); }
        uint32_t last = sbs_kdone; int still = 0;
        while (sbs_kdone < need && still < 3) {
            osYieldThread();
            if (sbs_kdone == last) still++; else { still = 0; last = sbs_kdone; }
        }
        sbs_gate_thr = NULL;
        if (sbs_kdone < need) sbs_sim_order_gaveup++;
        boot_os_set_host_pri(NULL, pri);
        return;
    }
    if (!sbs_is_sync(addr)) return;
    if (sbs_ksync >= sbs_nsync) return;
    /* the same call sequence on both sides; when a port calls differently (a hand port that does
     * not dispatch a callee through pp_call), find the target within the next 64 emulator entries;
     * game_loop entries must always match */
    uint32_t k = sbs_ksync;
    if (addr == 0x800FD464u) {   /* game_loop re-anchors: skip what is left of the emulator's frame */
        while (k < sbs_nsync && sbs_sync[k].target != addr) k++;
    } else {
        while (k < sbs_nsync && k < sbs_ksync + 4096 && !(sbs_sync[k].target == addr && sbs_sync[k].thr != 0x80034690u) && sbs_sync[k].target != 0x800FD464u) k++;
        if (k < sbs_nsync && sbs_sync[k].target != addr) k = sbs_nsync + 1;   /* not in this frame's window */
    }
    if (k >= sbs_nsync) {
        sbs_sync_misses++;
        if (addr == 0x800FD464u) {
            sbs_sync_lost = 1;
            if (sbs_frames_f) fprintf(sbs_frames_f, "SYNCLOST k=%u host=%08X field=%u n=%u\n", sbs_ksync, addr, boot_os_field(), sbs_n);
        }
        return;
    }
    sbs_sync_skips += k - sbs_ksync;
    SbsSync *e = &sbs_sync[k];
    sbs_ksync = k + 1;
    static int slog = -1;
    if (slog < 0) { const char *g = getenv("SBS_SYNCLOG"); slog = g && g[0] == '1'; }
    if (slog && sbs_frames_f) fprintf(sbs_frames_f, "SP k=%u %08X emu=%u host=%u n=%u\n", k, addr, e->vi, boot_os_field(), sbs_n);
    static uint32_t prev_target;
    uint32_t pt = prev_target; prev_target = addr;
    /* the interval since the previous game-thread sync point was a WAIT (not computation) when that
     * point was a game_loop return-to-scheduler (before an entry) or an osRecvMesg */
    if ((addr == 0x800FD464u || pt == 0x80007270u) && boot_os_field() < e->vi && pp_ld_u32(0x8002C3E0u) == 0x800344E0u) {
        /* before a game_loop entry the emulator's game thread is BLOCKED (waiting for the scheduler),
         * not busy: lower-priority threads (loader 3, ...) run then. Model that by dropping the game
         * thread to priority 1 for the wait (the host kernel's osSetThreadPri port; the OSThread
         * priority word is in the OS_THREAD mask), then restoring it */
        sbs_wait_blocked(e->vi);
    }
    while (boot_os_field() < e->vi) boot_os_spin();   /* busy: the emulator's CPU is still working (the watch stays armed) */
    /* every stream step the emulator ran before this point must have run here too (D4: race_sim_step;
     * batch 12: the sim thread's pad read): yield as a blocked thread, letting in-field
     * hardware events (the SI completion the sim waits for) pass, never a retrace */
    if (sbs_st_behind(k)) {
        OSThread *t = kernel_thread_current(); s32 pri = osGetThreadPri(t);
        boot_os_set_host_pri(NULL, 1);   /* host-side only: RDRAM keeps the game's priority (batch 12) */
        for (int i = 0; i < 8 && sbs_st_behind(k) && boot_os_field() == e->vi; i++) {
            osYieldThread();
            /* only in-field events: a missing step must not start the next field here (batch 12: with the
             * pad-read stream a read the host cannot make yet, e.g. before its osContInit wait ended,
             * pushed whole frames one field late) */
            if (sbs_st_behind(k) && !boot_os_spin_in_field()) break;
        }
        boot_os_set_host_pri(NULL, pri);
    }
    if (boot_os_field() > e->vi && sbs_frames_f) fprintf(sbs_frames_f, "LATE k=%u %08X host=%u emu=%u n=%u\n", sbs_ksync - 1, addr, boot_os_field(), e->vi, sbs_n);
    sbs_kdone = k + 1;   /* the game thread has passed point k (its waits are over) */
    /* a stream thread waiting (priority 1) for this point resumes at once at its own priority: in the
     * emulator it is higher than the game thread and runs as soon as it may, lower threads (the loader)
     * do not get in between (race1p frame 471: the sim thread held the pad lock meanwhile) */
    if (sbs_gate_thr && sbs_kdone >= sbs_gate_need) { OSThread *gt = sbs_gate_thr; sbs_gate_thr = NULL; boot_os_set_host_pri(gt, sbs_gate_pri); }
}

static void sbs_protect(int on)
{
    if (sbs_w_pg_hi > sbs_w_pg_lo) mprotect((void *)sbs_w_pg_lo, sbs_w_pg_hi - sbs_w_pg_lo, on ? PROT_READ : PROT_READ | PROT_WRITE);
}
/* arm64: emulate the faulting store (STR/STRB/STRH/STUR, pre/post-index, register offset, STP; GPR and
 * FP/SIMD registers) with the page briefly writable, so the page stays protected and EVERY store into
 * the watched pages is seen with its value. Returns 1 when emulated (PC advanced). */
#if defined(__aarch64__)
static int sbs_emulate_store(ucontext_t *uc, uintptr_t fault, uint8_t *bytes, uint32_t *len, uintptr_t *addr)
{
    uint32_t in = *(const uint32_t *)uc->uc_mcontext->__ss.__pc;
    __typeof__(uc->uc_mcontext->__ss) *ss = &uc->uc_mcontext->__ss;
    __typeof__(uc->uc_mcontext->__ns) *ns = &uc->uc_mcontext->__ns;
#define GPR(r) ((r) == 31 ? 0 : ss->__x[r])
#define BASE(r) ((r) == 31 ? ss->__sp : ss->__x[r])
    int v = (in >> 26) & 1;
    if ((in & 0x3A000000u) == 0x38000000u && ((in >> 22) & 3) == 0 && ((in >> 24) & 1) == 0 && ((in >> 21) & 1) == 0
        && ((in >> 10) & 3) != 2) {
        /* STR/STUR (unscaled, pre, post), not register-offset */
        uint32_t sz = (in >> 30) & 3, rt = in & 31, rn = (in >> 5) & 31, mode = (in >> 10) & 3;
        int64_t imm = ((int64_t)(in << 11) >> 23);   /* imm9 at bits 20:12 */
        uint32_t n = v && ((in >> 23) & 1) ? 16 : 1u << sz;
        uintptr_t ea = BASE(rn) + (mode == 1 ? 0 : imm);
        if (v) memcpy(bytes, &ns->__v[rt], n); else { uint64_t x = GPR(rt); memcpy(bytes, &x, n); }
        *len = n; *addr = ea;
        if (mode == 1 || mode == 3) { if (rn == 31) ss->__sp = BASE(rn) + imm; else ss->__x[rn] += imm; }
        ss->__pc += 4; return 1;
    }
    if ((in & 0x3B000000u) == 0x39000000u && ((in >> 22) & 3) == 0) {   /* STR (unsigned imm) */
        uint32_t sz = (in >> 30) & 3, rt = in & 31, rn = (in >> 5) & 31;
        uint32_t n = v && ((in >> 23) & 1) ? 16 : 1u << sz;
        uintptr_t ea = BASE(rn) + (uintptr_t)((in >> 10) & 0xFFF) * n;
        if (v) memcpy(bytes, &ns->__v[rt], n); else { uint64_t x = GPR(rt); memcpy(bytes, &x, n); }
        *len = n; *addr = ea; ss->__pc += 4; return 1;
    }
    if ((in & 0x3B200C00u) == 0x38200800u && ((in >> 22) & 3) == 0) {  /* STR (register offset) */
        uint32_t sz = (in >> 30) & 3, rt = in & 31;
        uint32_t n = v && ((in >> 23) & 1) ? 16 : 1u << sz;
        if (v) memcpy(bytes, &ns->__v[rt], n); else { uint64_t x = GPR(rt); memcpy(bytes, &x, n); }
        *len = n; *addr = fault; ss->__pc += 4; return 1;
    }
    if ((in & 0x3A400000u) == 0x28000000u && ((in >> 23) & 3) != 0) {  /* STP / STNP (store pair) */
        uint32_t opc = (in >> 30) & 3, rt = in & 31, rt2 = (in >> 10) & 31, rn = (in >> 5) & 31, idx = (in >> 23) & 3;
        uint32_t n = v ? 4u << opc : (opc ? 8 : 4);
        int64_t imm = ((int64_t)(in << 10) >> 25) * (int64_t)n;   /* imm7 at bits 21:15 */
        uintptr_t ea = BASE(rn) + (idx == 1 ? 0 : imm);
        if (v) { memcpy(bytes, &ns->__v[rt], n); memcpy(bytes + n, &ns->__v[rt2], n); }
        else { uint64_t x = GPR(rt), y = GPR(rt2); memcpy(bytes, &x, n); memcpy(bytes + n, &y, n); }
        *len = 2 * n; *addr = ea;
        if (idx == 1 || idx == 3) { if (rn == 31) ss->__sp = BASE(rn) + imm; else ss->__x[rn] += imm; }
        ss->__pc += 4; return 1;
    }
#undef GPR
#undef BASE
    return 0;
}
#endif
static void sbs_fault(int sig, siginfo_t *si, void *ctx)
{
    uintptr_t a = (uintptr_t)si->si_addr;
    if (!sbs_w_active || a < sbs_w_pg_lo || a >= sbs_w_pg_hi) { signal(sig, SIG_DFL); return; }   /* not ours: re-raise */
    uintptr_t pc = 0;
#if defined(__aarch64__)
    pc = (uintptr_t)((ucontext_t *)ctx)->uc_mcontext->__ss.__pc;
#elif defined(__x86_64__)
    pc = (uintptr_t)((ucontext_t *)ctx)->uc_mcontext->__ss.__rip;
#endif
    Dl_info di; uintptr_t base = 0;
    uint8_t bytes[32]; uint32_t len = 0; uintptr_t ea = a;
    int emu = 0;
#if defined(__aarch64__)
    emu = sbs_emulate_store((ucontext_t *)ctx, a, bytes, &len, &ea);
#endif
    uint32_t ga = (uint32_t)(ea - (uintptr_t)gc_rdram);
    int hit = ga + (len ? len : 8) > sbs_w_lo && ga < sbs_w_hi;
    uint32_t w0 = (ga & ~3u), w1 = (ga + (len ? len : 4) + 3) & ~3u, olds[8]; int nw = 0;
    if (hit) for (uint32_t w = w0; w < w1 && nw < 8; w += 4) olds[nw++] = (uint32_t)gc_rdram[w] << 24 | gc_rdram[w + 1] << 16 | gc_rdram[w + 2] << 8 | gc_rdram[w + 3];
    if (emu) {
        sbs_protect(0);
        memcpy((void *)ea, bytes, len);
        sbs_protect(1);
    }
    if (hit) {
        if (dladdr((void *)pc, &di)) base = (uintptr_t)di.dli_fbase;
        if (getenv("SBS_WATCH_BT")) {   /* host backtrace (offsets; tools/sbs/attribute.py resolves them) */
#ifdef __EMSCRIPTEN__
            void *bt[24]; int nb = 0;   /* Wasm has no host backtrace */
#else
            void *bt[24]; int nb = backtrace(bt, 24);
#endif
            fprintf(sbs_watch_f, "B");
            for (int i = 2; i < nb; i++) fprintf(sbs_watch_f, " %lx", (unsigned long)((uintptr_t)bt[i] - base));
            fprintf(sbs_watch_f, "\n");
        }
        for (int i = 0; i < nw; i++) {
            uint32_t w = w0 + 4 * i, now = (uint32_t)gc_rdram[w] << 24 | gc_rdram[w + 1] << 16 | gc_rdram[w + 2] << 8 | gc_rdram[w + 3];
            if (w + 4 <= sbs_w_lo || w >= sbs_w_hi) continue;
            if (emu)
                fprintf(sbs_watch_f, "W frame=%u field=%u port=%08X %s pc=%lx off=%lx addr=%08X old=%08X\nA addr=%08X now=%08X\n", sbs_n ? sbs_n - 1 : 0, boot_os_field(),
                        0u, "-", (unsigned long)pc,
                        (unsigned long)(pc - base), w | 0x80000000u, olds[i], w | 0x80000000u, now);
            else
                fprintf(sbs_watch_f, "W frame=%u field=%u port=%08X %s pc=%lx off=%lx addr=%08X old=%08X unemulated\n", sbs_n ? sbs_n - 1 : 0, boot_os_field(),
                        0u, "-", (unsigned long)pc,
                        (unsigned long)(pc - base), w | 0x80000000u, olds[i]);
        }
        sbs_w_last_addr = emu ? 0xFFFFFFFFu : w0;
    } else if (!emu) sbs_w_last_addr = 0xFFFFFFFFu;
    if (!emu) { sbs_protect(0); sbs_w_pending = 1; }   /* unknown store form: open the page until the next port entry / retrace */
}
static void sbs_rearm(void)
{
    if (!sbs_w_pending) return;
    sbs_w_pending = 0;
    if (sbs_w_last_addr != 0xFFFFFFFFu)
        fprintf(sbs_watch_f, "A addr=%08X now=%08X\n", sbs_w_last_addr | 0x80000000u, pp_ld_u32(sbs_w_last_addr | 0x80000000u));
    if (sbs_w_active) sbs_protect(1);
}

/* game/boot/boot_spine.c defines it; weak here for a base tree of tools/refactor/gram.py (its run.c includes this file) that has none */
__attribute__((weak)) void (*boot_game_loop_hook)(void) = 0;
/* at every entry to game_loop 0x800FD464 (boot_game_loop_hook, game/boot/boot.h): the game calls its functions directly, so game_loop is the
 * one sync point the runner sees */
static void sbs_frame(void)
{
    sbs_rearm();
    sbs_sync_point(0x800FD464u);
    uint32_t n = sbs_n;
    uint32_t st = pp_ld_u32(0x801174B4u);
    if (sbs_frames_f) {
        fprintf(sbs_frames_f, "%u %u %08X %u", n, boot_os_field(), st, pp_ld_u32(0x80142AFCu));
        for (int i = 0; i < sbs_ntrace; i++) fprintf(sbs_frames_f, " %08X", pp_ld_u32(0x80000000u | sbs_trace_a[i]));
        fputc('\n', sbs_frames_f);
    }
    if (sbs_watch_f) {
        if (n == sbs_w_from) {
            sbs_w_active = 1;
            long pg = sysconf(_SC_PAGESIZE);
            sbs_w_pg_lo = ((uintptr_t)gc_rdram + (sbs_w_lo & 0x7FFFFFu)) & ~(uintptr_t)(pg - 1);
            sbs_w_pg_hi = ((uintptr_t)gc_rdram + ((sbs_w_hi - 1) & 0x7FFFFFu) + pg) & ~(uintptr_t)(pg - 1);
        }
        if (n > sbs_w_to && sbs_w_active) { sbs_protect(0); sbs_w_active = 0; }
        if (sbs_w_active) fprintf(sbs_watch_f, "F %u\n", n);
    }
    if (sbs_hash_f || sbs_in_list(sbs_dump_list, n)) {
        if (sbs_w_active) sbs_protect(0);
        if (sbs_hash_f) {
            SbsRec rec; rec.magic = SBS_MAGIC; rec.n = n; rec.field = boot_os_field(); rec.state = st;
            sbs_hash((const uint32_t *)gc_rdram, 1, sbs_mask, rec.blk, n);
            fwrite(&rec, sizeof rec, 1, sbs_hash_f);
        }
        if (sbs_in_list(sbs_dump_list, n)) {
            char path[1024]; snprintf(path, sizeof path, "%s/d_%u.bin", sbs_dir, n);
            FILE *d = fopen(path, "wb"); if (d) { fwrite(gc_rdram, 1, SBS_RAM, d); fclose(d); }
        }
        if (sbs_w_active) sbs_protect(1);
    }
    sbs_n = n + 1;
    if (sbs_stop >= 0 && (long)n >= sbs_stop) sbs_stop_now = 1;
}

/* argv parse: returns the number of extra args consumed (0 = not an sbs flag) */
static int sbs_arg(int argc, char **argv, int i)
{
    const char *a = argv[i];
    if (!strcmp(a, "--sbs-out") && i + 1 < argc) { sbs_dir = argv[i + 1]; sbs_on = 1; return 1; }
    if (!strcmp(a, "--sbs-input") && i + 1 < argc) { sbs_input_load(argv[i + 1]); sbs_in_on = 1; sbs_on = 1; return 1; }
    if (!strcmp(a, "--sbs-input-vi") && i + 1 < argc) { sbs_input_load(argv[i + 1]); sbs_in_on = 1; sbs_in_vi = 1; sbs_on = 1; return 1; }
    if (!strcmp(a, "--sbs-mask") && i + 1 < argc) { sbs_mask = sbs_mask_load(argv[i + 1], NULL); return 1; }
    if (!strcmp(a, "--sbs-sync") && i + 1 < argc) { sbs_sync_load(argv[i + 1]); sbs_sim_index(); return 1; }
    if (!strcmp(a, "--sbs-trace") && i + 1 < argc) { sbs_trace_parse(argv[i + 1]); return 1; }
    if (!strcmp(a, "--sbs-frames") && i + 1 < argc) { sbs_stop = strtol(argv[i + 1], 0, 0); return 1; }
    if (!strcmp(a, "--sbs-dump") && i + 1 < argc) { sbs_dump_list = argv[i + 1]; return 1; }
    if (!strcmp(a, "--sbs-watch") && i + 4 < argc) {
        sbs_w_lo = (uint32_t)strtoul(argv[i + 1], 0, 16); sbs_w_hi = (uint32_t)strtoul(argv[i + 2], 0, 16);
        sbs_w_from = (uint32_t)strtoul(argv[i + 3], 0, 0); sbs_w_to = (uint32_t)strtoul(argv[i + 4], 0, 0);
        sbs_w_lo &= 0x7FFFFFu; sbs_w_hi = ((sbs_w_hi - 1) & 0x7FFFFFu) + 1;
        sbs_watch_f = (FILE *)1; return 4;
    }
    return 0;
}
/* the emulator's AI timing. mupen64plus (harness/m64core-dbg
 * src/device/rcp/ai/ai_controller.c get_dma_duration) plays a buffer for
 *   AI_LEN * (cpu_counts_per_sec / (4 * samples_per_sec))   counts, integer division, where
 *   samples_per_sec = vi_clock / (1 + AI_DACRATE), cpu_counts_per_sec = vi_delay * 60,
 *   vi_delay = (VI_V_SYNC + 1) * ((vi_clock / 60) / (VI_V_SYNC + 1))   (vi_controller.c), and AI DMA modifier 1.0.
 * For the game's 22047 Hz (dacrate 2207) that is 551 counts per byte instead of 551.84: a buffer of 768
 * bytes plays 0.52173 VI fields there, 0.52245 on the host (which uses vi_clock / (1 + dacrate)
 * exactly). Over the window the AI interrupts drift by most of a field against the retraces, and MusyX
 * builds each frame's subframes up to the AI play position: the voice state, and the sound-ended check
 * the sim thread reads (D7), follow the AI phase. The AI buffer also starts when the AI thread calls
 * osAiSetNextBuffer, which in the emulator is CPU time into a VI field, on the host at the field's COUNT.
 * So in side-by-side runs the host's AI plays the b-th buffer until the emulator's b-th buffer ended:
 * the emulator logs every osAiSetNextBuffer of the AI thread 0x80038040 (the priming call 0x80010B6C and
 * one per AI interrupt 0x80010C1C) with its VI and the COUNT left to the next VI interrupt (sync.txt
 * "8000BE70 vi n thread togo"); end = start + the duration above, mapped onto the host's fields
 * (781250 counts each). Without those entries: only the duration. SBS_AI_EMU=0: off. */
extern u32 audio_if_dacrate;
static u64 sbs_ai_len(u32 len, u64 now, u64 dflt)
{
    u32 clock = (u32)pp_ld_s32(0x8002C368u);              /* osViClock */
    u32 next = pp_ld_u32(0x8002C464u), modep = next ? pp_ld_u32(next + 8) : 0;
    u32 vsync = modep ? pp_ld_u32(modep + 0x10) : 0;      /* OSViMode.comRegs.vSync */
    if (!clock || !audio_if_dacrate || !vsync) return dflt;
    u64 cpl = ((u64)clock / 60u) / (vsync + 1u), delay = (vsync + 1u) * cpl;
    u64 sps = clock / ((u64)audio_if_dacrate + 1u);
    u64 per = (delay * 60u) / (4u * sps);
    u64 emu = (u64)len * per;                              /* emulator counts */
    u64 dur = (emu * 781250u + delay / 2) / delay;         /* in host counts */
    uint32_t b = sbs_ai_b++;
    u64 r = dur;
    if (b < sbs_ai_n) {
        const SbsSync *e = &sbs_sync[sbs_ai_idx[b]];
        u64 togo = e->aux > delay ? delay : e->aux;
        u64 start = BOOT_COUNT0 + (u64)(e->vi + 1u) * 781250u - (togo * 781250u + delay / 2) / delay;
        u64 end = start + dur;
        r = end > now ? end - now : 1;
    }
    static int ailog = -1;
    if (ailog < 0) { const char *g = getenv("SBS_AILOG"); ailog = g && g[0] == '1'; }
    if (ailog && sbs_frames_f) fprintf(sbs_frames_f, "AISTART b=%u field=%u now=%llu dflt=%llu dur=%llu ret=%llu emu_vi=%u togo=%u n=%u\n", b, boot_os_field(), (unsigned long long)now, (unsigned long long)dflt, (unsigned long long)dur, (unsigned long long)r, b < sbs_ai_n ? sbs_sync[sbs_ai_idx[b]].vi : 0, b < sbs_ai_n ? sbs_sync[sbs_ai_idx[b]].aux : 0, sbs_n);
    return r;
}
static void sbs_start(void)
{
    if (!sbs_on) { if (sbs_watch_f) { fprintf(stderr, "run: --sbs-watch needs --sbs-out\n"); exit(2); } return; }
    if (!sbs_dir) { fprintf(stderr, "run: --sbs-out DIR required with --sbs-*\n"); exit(2); }
    char p[1024];
    if (!sbs_mask) sbs_mask = sbs_mask_load(NULL, NULL);
    snprintf(p, sizeof p, "%s/frames.txt", sbs_dir); sbs_frames_f = fopen(p, "w");
    snprintf(p, sizeof p, "%s/hash.bin", sbs_dir); sbs_hash_f = fopen(p, "wb");
    if (!sbs_frames_f || !sbs_hash_f) { fprintf(stderr, "run: cannot write in %s\n", sbs_dir); exit(2); }
    if (sbs_watch_f) {
        snprintf(p, sizeof p, "%s/watch.txt", sbs_dir); sbs_watch_f = fopen(p, "w");
        setvbuf(sbs_watch_f, NULL, _IOLBF, 0);
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = sbs_fault; sa.sa_flags = SA_SIGINFO;
        sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    }
    boot_game_loop_hook = sbs_frame;
    if (sbs_sync) {
        const char *g = getenv("SBS_AI_EMU");
        if (!g || g[0] != '0') {
            boot_os_ai_len_hook = sbs_ai_len;
            sbs_ai_idx = malloc(sizeof(uint32_t) * (sbs_nsync + 1));
            for (uint32_t i = 0; i < sbs_nsync; i++) if (sbs_sync[i].target == 0x8000BE70u && sbs_sync[i].thr == 0x80038040u) sbs_ai_idx[sbs_ai_n++] = i;
            if (sbs_frames_f) fprintf(sbs_frames_f, "AIMODEL emulator buffer starts: %u\n", sbs_ai_n);
        }
    }
}
static int sbs_pad(int ch, u16 *b, s8 *x, s8 *y)
{
    if (!sbs_in_on) return 0;
    uint16_t bb = 0; int8_t xx = 0, yy = 0;
    if (sbs_in_vi) sbs_input_at(boot_os_field(), ch, &bb, &xx, &yy);
    else if (sbs_n) sbs_input_at(sbs_n - 1, ch, &bb, &xx, &yy);   /* the frame being run (before entry 0: nothing) */
    *b = bb; *x = xx; *y = yy;
    return 1;
}
static int sbs_retrace(void)
{
    sbs_rearm();
    return sbs_stop_now;
}
static void sbs_finish(void)
{
    if (sbs_frames_f && sbs_sync) fprintf(sbs_frames_f, "SYNCSTATS points=%u used=%u skipped_emu=%u host_unmatched=%u lost=%u sim_steps=%u/%u audio_frames=%u/%u pad_reads=%u/%u order_waits=%u gaveup=%u\n", sbs_nsync, sbs_ksync, sbs_sync_skips, sbs_sync_misses, sbs_sync_lost, sbs_stdone[0], sbs_stn[0], sbs_stdone[1], sbs_stn[1], sbs_stdone[2], sbs_stn[2], sbs_sim_order_waits, sbs_sim_order_gaveup);
    if (sbs_frames_f) fclose(sbs_frames_f);
    if (sbs_hash_f) fclose(sbs_hash_f);
    if (sbs_watch_f && sbs_watch_f != (FILE *)1) fclose(sbs_watch_f);
}
#endif
